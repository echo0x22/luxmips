package com.luxmips.spd;

import com.badlogic.gdx.audio.Music;
import com.badlogic.gdx.audio.Sound;
import com.badlogic.gdx.files.FileHandle;
import com.luxmips.spd.gen.LuxAudioBase;
import com.luxmips.spd.gen.LuxMusicBase;
import com.luxmips.spd.gen.LuxSoundBase;
import org.teavm.interop.Address;

import java.util.ArrayList;

/** Sound effects and music on the C mixer (ls_audio.c -> `vf-play -`). The build converts SPD's
 *  MP3 effects to WAV (same name, .wav) and its Ogg music to small mono Ogg files that the
 *  integer Vorbis decoder (Tremor) streams while playing. Volumes are SPD's own (its settings);
 *  the loudness of the projector is the system volume (luxvol, in the system panel). */
public final class LuxAudio extends LuxAudioBase {
	private final ArrayList<LuxMusic> music = new ArrayList<>();

	static String path(FileHandle f) {
		String p = f.type() == com.badlogic.gdx.Files.FileType.Internal || f.type() == com.badlogic.gdx.Files.FileType.Classpath
				? "assets/" + f.path() : f.file().getPath();
		return p.endsWith(".mp3") ? p.substring(0, p.length() - 4) + ".wav" : p;
	}

	static int fixed(float v) { return (int) (Math.max(0f, Math.min(v, 4f)) * 65536f); }

	@Override public Sound newSound(FileHandle file) { return new LuxSound(LuxNative.sndLoad(Address.ofData(LuxNative.cstr(path(file))))); }
	@Override public Music newMusic(FileHandle file) {
		LuxMusic m = new LuxMusic(this, LuxNative.musOpen(Address.ofData(LuxNative.cstr(path(file)))));
		music.add(m);
		return m;
	}
	@Override public boolean switchOutputDevice(String deviceIdentifier) { return false; }
	@Override public String[] getAvailableOutputDevices() { return new String[0]; }

	/** every frame on the game thread: completion callbacks of the music players */
	void update() {
		for (int i = 0; i < music.size(); i++) music.get(i).poll();
	}

	void forget(LuxMusic m) { music.remove(m); }

	static final class LuxSound extends LuxSoundBase {
		private final int id;
		LuxSound(int id) { this.id = id; }
		@Override public long play() { return play(1f); }
		@Override public long play(float volume) { return play(volume, 1f, 0f); }
		@Override public long play(float volume, float pitch, float pan) {
			return id < 0 ? -1 : LuxNative.sndPlay(id, fixed(volume), fixed(pitch), (int) (pan * 256), 0);
		}
		@Override public long loop() { return loop(1f); }
		@Override public long loop(float volume) { return loop(volume, 1f, 0f); }
		@Override public long loop(float volume, float pitch, float pan) {
			return id < 0 ? -1 : LuxNative.sndPlay(id, fixed(volume), fixed(pitch), (int) (pan * 256), 1);
		}
		@Override public void stop() { LuxNative.sndStop(id, -1); }
		@Override public void stop(long voice) { LuxNative.sndStop(id, (int) voice); }
		@Override public void pause() { }
		@Override public void resume() { }
		@Override public void setVolume(long voice, float volume) { LuxNative.sndSet((int) voice, 0, fixed(volume)); }
		@Override public void setPitch(long voice, float pitch) { LuxNative.sndSet((int) voice, 1, fixed(pitch)); }
		@Override public void setPan(long voice, float pan, float volume) {
			LuxNative.sndSet((int) voice, 2, (int) (pan * 256));
			LuxNative.sndSet((int) voice, 0, fixed(volume));
		}
		@Override public void setLooping(long voice, boolean looping) { LuxNative.sndSet((int) voice, 3, looping ? 1 : 0); }
		@Override public void dispose() { LuxNative.sndFree(id); }
	}

	static final class LuxMusic extends LuxMusicBase {
		private final LuxAudio audio;
		private int id;
		private float volume = 1f;
		private boolean looping;
		private OnCompletionListener listener;
		LuxMusic(LuxAudio audio, int id) { this.audio = audio; this.id = id; }
		void poll() {
			if (id >= 0 && LuxNative.musGet(id, 2) != 0 && listener != null) listener.onCompletion(this);
		}
		@Override public void play() { if (id >= 0) LuxNative.musCtl(id, 0, 0); }
		@Override public void pause() { if (id >= 0) LuxNative.musCtl(id, 1, 0); }
		@Override public void stop() { if (id >= 0) LuxNative.musCtl(id, 2, 0); }
		@Override public boolean isPlaying() { return id >= 0 && LuxNative.musGet(id, 0) != 0; }
		@Override public void setLooping(boolean l) { looping = l; if (id >= 0) LuxNative.musCtl(id, 4, l ? 1 : 0); }
		@Override public boolean isLooping() { return looping; }
		@Override public void setVolume(float v) { volume = v; if (id >= 0) LuxNative.musCtl(id, 3, fixed(v)); }
		@Override public float getVolume() { return volume; }
		@Override public void setPan(float pan, float v) { setVolume(v); }
		@Override public void setPosition(float position) { if (id >= 0) LuxNative.musCtl(id, 5, (int) (position * 1000)); }
		@Override public float getPosition() { return id >= 0 ? LuxNative.musGet(id, 1) / 1000f : 0f; }
		@Override public void setOnCompletionListener(OnCompletionListener l) { listener = l; }
		@Override public void dispose() {
			if (id >= 0) LuxNative.musClose(id);
			id = -1;
			audio.forget(this);
		}
	}
}
