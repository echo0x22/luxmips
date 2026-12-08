/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti sound: Luanti's ISoundManager as a small integer mixer (8 voices, 48 kHz stereo S16)
 * feeding `vf-play -` over a pipe, like luxcube and luxdoom. vf-play owns the ALSA device and the
 * companion chip; loudness is the system volume (luxvol), so no -v, and the mix itself is kept
 * quiet (LuxMIPS game sound is quiet by default).
 *
 * Luanti's sounds are Ogg Vorbis, whose decoder is float-heavy: `make dist` decodes Minetest
 * Game's sounds on the laptop to raw mono S16 22050 Hz files (share/pcm/<name>.pcm, <name> as in
 * the media: "default_dig_crumbly.1"). Luanti still hands us the .ogg media; we keep only the
 * name and map the .pcm file when the sound first plays (file-backed pages: the kernel can drop
 * them under memory pressure instead of swapping). Sounds without a .pcm stay silent.
 *
 * Positional sounds: gain falls off with distance (Luanti's reference 1 node, as OpenAL's inverse
 * distance clamped model) and they are panned left/right by the listener's orientation. Pitch =
 * resampling step. Fades and loops are supported; nothing plays while a Luanti menu pauses the
 * game or the system panel is open (la_quiet / pauseAll).
 *
 * LUXANTI_SOUND=0 turns sound off. LUXANTI_AUDIO_OUT=<file> writes the mix to a raw S16LE 48 kHz
 * stereo file at real-time pace (laptop tests). */
#include "client/sound.h"
#include "sound_spec.h"
#include "settings.h"
#include "luxanti.h"
#include "../luxgame.h"	/* luxgame_vf_play; after the Luanti headers: it includes linux/input.h */

#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <map>
#include <memory>
#include <vector>

#define RATE	48000
#define SRC_RATE 22050
#define NVOICE	8
#define CHUNK	256		/* frames per write: 5.3 ms */
#define MASTER	160		/* overall gain /256: quiet by default */

namespace {

struct Pcm {
	const int16_t *data = nullptr;
	uint32_t frames = 0;
	bool tried = false;
};

struct Voice {
	const int16_t *data;
	uint32_t frames, pos, step;	/* pos/step: 16.16 source frames */
	int gl, gr;			/* gain left/right, 0..256 */
	int loop, active;
	sound_handle_t id;
};

Voice voices[NVOICE];
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;	/* voices[], finished: game thread vs mixer thread */
pthread_t mixer;
int out_fd = -1, running, to_file, paused;
pid_t player;
std::vector<sound_handle_t> finished;	/* voices that ended in the mixer (reported in step()) */

void *mix_loop(void *)
{
	int16_t buf[CHUNK * 2];
	struct timespec next;

	la_real_clock_gettime(CLOCK_MONOTONIC, &next);	/* not the game's (pausable) clock */
	while (running) {
		pthread_mutex_lock(&lock);
		for (int f = 0; f < CHUNK; f++) {
			int l = 0, r = 0;

			for (int v = 0; v < NVOICE && !la_quiet && !paused; v++) {
				Voice *vo = &voices[v];
				int s;

				if (!vo->active)
					continue;
				s = vo->data[vo->pos >> 16];
				l += s * vo->gl >> 8;
				r += s * vo->gr >> 8;
				vo->pos += vo->step;
				if ((vo->pos >> 16) >= vo->frames) {
					if (vo->loop) {
						vo->pos -= vo->frames << 16;
					} else {
						vo->active = 0;
						if (vo->id > 0)
							finished.push_back(vo->id);
					}
				}
			}
			l = l * MASTER >> 8;
			r = r * MASTER >> 8;
			buf[2 * f] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
			buf[2 * f + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
		}
		pthread_mutex_unlock(&lock);
		if (write(out_fd, buf, sizeof(buf)) != (ssize_t)sizeof(buf))
			break;			/* vf-play went away: stay silent */
		if (to_file) {
			next.tv_nsec += (long)((long long)CHUNK * 1000000000LL / RATE);
			if (next.tv_nsec >= 1000000000L) {
				next.tv_nsec -= 1000000000L;
				next.tv_sec++;
			}
			clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
		}
	}
	return NULL;
}

int start_player(void)
{
	const char *file = getenv("LUXANTI_AUDIO_OUT");

	if (file && *file) {
		out_fd = open(file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		to_file = 1;
		return out_fd < 0 ? -1 : 0;
	}
	if (la_standin)
		return -1;
	out_fd = luxgame_vf_play(NULL, &player);
	return out_fd < 0 ? -1 : 0;
}

class LuxSoundManager final : public ISoundManager
{
public:
	LuxSoundManager(const std::string &dir) : m_dir(dir) {}
	~LuxSoundManager() override
	{
		if (running) {
			running = 0;
			pthread_join(mixer, NULL);
			close(out_fd);		/* vf-play sees EOF and ends */
			out_fd = -1;
			if (player > 0)
				waitpid(player, NULL, 0);
			player = 0;
		}
		for (auto &p : m_pcm)
			if (p.second.data)
				munmap((void *)p.second.data, p.second.frames * 2);
	}

	void step(f32 dtime) override
	{
		std::vector<sound_handle_t> done;

		pthread_mutex_lock(&lock);
		done.swap(finished);
		/* fades: gain per second towards a target, stop at 0 */
		for (auto it = m_fades.begin(); it != m_fades.end();) {
			Fade &f = it->second;
			Voice *vo = find(it->first);

			f.gain += f.step * dtime;
			if (!vo || (f.step < 0 ? f.gain <= f.target : f.gain >= f.target)) {
				if (vo && f.target <= 0.0f) {
					vo->active = 0;
					done.push_back(it->first);
				}
				if (vo)
					setGain(vo, f.target, f.pan);
				it = m_fades.erase(it);
				continue;
			}
			setGain(vo, f.gain, f.pan);
			++it;
		}
		pthread_mutex_unlock(&lock);
		for (sound_handle_t id : done) {
			m_pan.erase(id);
			reportRemovedSound(id);
		}
	}
	void pauseAll() override { paused = 1; }
	void resumeAll() override { paused = 0; }

	void updateListener(const v3f &pos, const v3f &vel, const v3f &at, const v3f &up) override
	{
		m_pos = pos;
		m_right = up.crossProduct(at);
		m_right.normalize();
	}
	void setListenerGain(f32 gain) override { m_gain = gain; }

	bool loadSoundFile(const std::string &name, const std::string &filepath) override { return addName(name); }
	bool loadSoundData(const std::string &name, std::string &&filedata) override
	{
		std::string().swap(filedata);	/* the Ogg data is not kept */
		return addName(name);
	}
	void addSoundToGroup(const std::string &sound_name, const std::string &group_name) override
	{
		m_groups[group_name].push_back(stripOgg(sound_name));
	}

	void playSound(sound_handle_t id, const SoundSpec &spec) override { play(id, spec, false, v3f()); }
	void playSoundAt(sound_handle_t id, const SoundSpec &spec, const v3f &pos, const v3f &vel) override
	{
		play(id, spec, true, pos);
	}
	void stopSound(sound_handle_t sound) override
	{
		pthread_mutex_lock(&lock);
		if (Voice *vo = find(sound))
			vo->active = 0;
		m_fades.erase(sound);
		pthread_mutex_unlock(&lock);
		reportRemovedSound(sound);
	}
	void fadeSound(sound_handle_t sound, f32 step, f32 target_gain) override
	{
		pthread_mutex_lock(&lock);
		if (Voice *vo = find(sound)) {
			Fade f;

			f.gain = (f32)(vo->gl > vo->gr ? vo->gl : vo->gr) / 256.0f;
			f.step = target_gain < f.gain ? -std::fabs(step) : std::fabs(step);
			f.target = target_gain;
			f.pan = m_pan[sound];
			m_fades[sound] = f;
		}
		pthread_mutex_unlock(&lock);
	}
	void updateSoundPosVel(sound_handle_t sound, const v3f &pos, const v3f &vel) override {}
	void printPlayingSounds() override {}

private:
	struct Fade { f32 gain, step, target; int pan; };

	static std::string stripOgg(const std::string &n)
	{
		return n.size() > 4 && n.compare(n.size() - 4, 4, ".ogg") == 0 ? n.substr(0, n.size() - 4) : n;
	}
	bool addName(const std::string &name)
	{
		m_pcm.emplace(stripOgg(name), Pcm());
		return true;
	}
	Pcm *pcm(const std::string &name)
	{
		auto it = m_pcm.find(name);

		if (it == m_pcm.end())
			it = m_pcm.emplace(name, Pcm()).first;
		Pcm &p = it->second;
		if (!p.tried) {
			std::string path = m_dir + "/" + name + ".pcm";
			int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
			struct stat st;

			p.tried = true;
			if (fd >= 0 && !fstat(fd, &st) && st.st_size >= 2) {
				void *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);

				if (m != MAP_FAILED) {
					p.data = (const int16_t *)m;
					p.frames = (uint32_t)(st.st_size / 2);
				}
			}
			if (fd >= 0)
				close(fd);
		}
		return p.data ? &p : nullptr;
	}
	Voice *find(sound_handle_t id)
	{
		if (id <= 0)
			return nullptr;
		for (auto &v : voices)
			if (v.active && v.id == id)
				return &v;
		return nullptr;
	}
	static void setGain(Voice *vo, f32 gain, int pan)
	{
		int g = (int)(gain * 256.0f);

		g = g < 0 ? 0 : g > 512 ? 512 : g;
		vo->gl = g * (256 - pan) >> 8;
		vo->gr = g * (256 + pan) >> 8;
		vo->gl = vo->gl > 512 ? 512 : vo->gl;
		vo->gr = vo->gr > 512 ? 512 : vo->gr;
	}
	bool ensureRunning()
	{
		const char *on = getenv("LUXANTI_SOUND");

		if (running)
			return true;
		if (m_failed || (on && !strcmp(on, "0")) || !g_settings->getBool("enable_sound"))
			return false;
		m_failed = true;		/* failed once: do not fork again for every sound */
		if (start_player())
			return false;
		signal(SIGPIPE, SIG_IGN);
		running = 1;
		if (pthread_create(&mixer, NULL, mix_loop, NULL)) {
			running = 0;
			close(out_fd);
			return false;
		}
		m_failed = false;
		fprintf(stderr, LA_NAME ": sound effects through %s\n", to_file ? getenv("LUXANTI_AUDIO_OUT") : "vf-play -");
		return true;
	}
	void play(sound_handle_t id, const SoundSpec &spec, bool positional, const v3f &pos)
	{
		auto g = m_groups.find(spec.name);
		Pcm *p = nullptr;
		f32 gain = spec.gain * m_gain;
		int pan = 0;

		if (g != m_groups.end() && !g->second.empty())
			p = pcm(g->second[(size_t)rand() % g->second.size()]);
		if (!p || la_quiet || !ensureRunning() || gain <= 0.0f) {
			if (id > 0)
				reportRemovedSound(id);
			return;
		}
		if (positional) {
			v3f d = pos - m_pos;
			f32 dist = d.getLength();

			/* inverse distance (reference 1 node), as Luanti's OpenAL setup */
			if (dist > 1.0f)
				gain /= dist;
			if (dist > 0.01f)
				pan = (int)(d.dotProduct(m_right) / dist * -160.0f);	/* /256, partial */
		}
		pthread_mutex_lock(&lock);
		{
			Voice *vo = nullptr;

			for (auto &v : voices)
				if (!v.active) {
					vo = &v;
					break;
				}
			if (!vo) {			/* all busy: replace the one closest to its end */
				vo = &voices[0];
				for (auto &v : voices)
					if (!v.loop && v.frames - (v.pos >> 16) < vo->frames - (vo->pos >> 16))
						vo = &v;
				if (vo->id > 0)
					finished.push_back(vo->id);
			}
			vo->data = p->data;
			vo->frames = p->frames;
			vo->pos = (uint32_t)(spec.start_time > 0 ? spec.start_time * SRC_RATE : 0) << 16;
			if ((vo->pos >> 16) >= vo->frames)
				vo->pos = 0;
			vo->step = (uint32_t)((f32)SRC_RATE * (spec.pitch > 0.01f ? spec.pitch : 1.0f) * 65536.0f / RATE);
			vo->loop = spec.loop;
			vo->id = id;
			if (spec.fade > 0.0f) {
				Fade f = { 0.0f, spec.fade, gain, pan };

				setGain(vo, 0.0f, pan);
				m_fades[id] = f;
			} else {
				setGain(vo, gain, pan);
			}
			vo->active = 1;
			m_pan[id] = pan;
		}
		pthread_mutex_unlock(&lock);
	}

	std::string m_dir;
	std::map<std::string, Pcm> m_pcm;
	std::map<std::string, std::vector<std::string>> m_groups;
	std::map<sound_handle_t, Fade> m_fades;
	std::map<sound_handle_t, int> m_pan;
	v3f m_pos, m_right = v3f(1, 0, 0);
	f32 m_gain = 1.0f;
	bool m_failed = false;
};

}	/* namespace */

std::unique_ptr<ISoundManager> luxanti_create_sound_manager(const std::string &share)
{
	return std::make_unique<LuxSoundManager>(share + "/pcm");
}
