/*
 * lux-memprobe — evidence-gathering physical-RAM prober for VF320 / HC16xx.
 *
 * The board has 128 MiB DDR3 but Linux is capped (mem=71M at the time of
 * writing) because the top of RAM belongs to the AVP RTOS + media zones, and one HW DMA
 * engine periodically stomps a small window. To reclaim RAM SAFELY we must
 * PROVE which windows above the Linux cap are dead (stable/zero) vs live
 * (changing while HW runs) — never guess. This tool does exactly that,
 * READ-ONLY by default.
 *
 * Method: mmap /dev/mem at each page-aligned window in [start,end), sample a
 * few words per window, hash them, wait, re-hash, and classify:
 *   ZERO    — all sampled words 0x00000000 (prime reclaim candidate)
 *   FF      — all 0xffffffff (unmapped/no-DDR-there)
 *   STABLE  — non-zero but identical across passes (static data, likely dead)
 *   CHANGING— differs across passes (LIVE — HW/AVP owns it, DO NOT reclaim)
 * With HDMI signal present vs absent, run twice and diff CHANGING sets to find
 * the HDMI-RX capture buffers specifically.
 *
 * /dev/mem read()/write() are clamped to high_memory on this kernel, so we
 * MUST mmap to reach beyond mem=.
 *
 * Build: mipsel-linux-gcc -O2 -mips32r2 -static -o lux-memprobe lux-memprobe.c
 * Usage: lux-memprobe [start_hex] [end_hex] [settle_ms] [--write-test]
 *   default window 0x04700000..0x08000000 (fb + former-AVP + top of DDR)
 *   --write-test: after read classification, walking-1s write+verify ONLY on
 *                 windows classified ZERO (still risky — off by default)
 * Output: TSV "phys_start size class pass1_hash pass2_hash note"
 *
 * --stress mode (the DECISIVE evidence for RAM reclaim; replaces classification):
 *   lux-memprobe START END --stress [--delay-ms N] [--force]
 *   Full-coverage physical memtester over [START,END): every word written +
 *   verified with (1) phys-address tags — also catches address MIRRORING,
 *   (2) 0xAAAAAAAA / 0x55555555, (3) an address-hash pattern, (4) addr-tags
 *   again with a delayed re-verify (default 15000 ms) — catches PERIODIC HW
 *   writers the sampling prober would miss, then (5) zero-fill so later read
 *   probes classify the region ZERO. The /dev/mem mapping above high_memory
 *   is uncached on MIPS, so every access is a real DRAM access.
 *   SAFETY: refuses a range overlapping /proc/iomem "System RAM" (Linux's own
 *   pages) or the live fb scanout 0x04700000..0x04afffff unless --force.
 *   Exit 0 = all passes clean; 2 = mismatches (region NOT safe to reclaim).
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <time.h>

#define WIN   0x10000u          /* 64 KiB classification granularity */
#define PGSZ  0x1000u

static uint32_t hash_window(volatile uint32_t *p, size_t words)
{
	/* sample stride: 16 words (64B, one cacheline) to cover the window cheaply */
	uint32_t h = 2166136261u;
	int allzero = 1, allff = 1;
	for (size_t i = 0; i < words; i += 16) {
		uint32_t v = p[i];
		if (v != 0x00000000u) allzero = 0;
		if (v != 0xffffffffu) allff = 0;
		h ^= v; h *= 16777619u;
	}
	if (allzero) return 0;          /* sentinel: caller maps 0 -> ZERO */
	if (allff)   return 0xffffffffu;
	return h ? h : 1;               /* avoid colliding with the 0 sentinel */
}

/* ---------------- --stress: full-coverage physical memtester ---------------- */

#define FB_START 0x04700000ull	/* live DE scanout buffer — never stress */
#define FB_END   0x04b00000ull
#define CHUNK    0x400000u	/* map/verify in 4 MiB chunks */

static uint32_t stress_pat(uint64_t phys, int pass)
{
	switch (pass) {
	case 0: case 4: return (uint32_t)phys;			/* addr tag */
	case 1: return 0xaaaaaaaau;
	case 2: return 0x55555555u;
	default: return ((uint32_t)phys * 2654435761u) ^ 0xdeadbeefu; /* hashmix */
	}
}

/* overlap check against /proc/iomem "System RAM" — stressing Linux's own
 * pages would corrupt the running kernel, refuse loudly. */
static int overlaps_system_ram(uint64_t start, uint64_t end)
{
	FILE *f = fopen("/proc/iomem", "r");
	char line[256];
	int hit = 0;
	if (!f) return 0;	/* can't check — caller decides via --force */
	while (fgets(line, sizeof line, f)) {
		unsigned long long a, b;
		if (!strstr(line, "System RAM")) continue;
		if (sscanf(line, " %llx-%llx", &a, &b) != 2) continue;
		if (start <= b && end > a) {
			fprintf(stderr, "# REFUSE: %#llx..%#llx overlaps System RAM %#llx-%llx\n",
				(unsigned long long)start, (unsigned long long)end, a, b);
			hit = 1;
		}
	}
	fclose(f);
	return hit;
}

static double now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static const char *pass_name[6] =
	{ "addrtag", "0xAAAAAAAA", "0x55555555", "hashmix", "addrtag+delay", "zerofill" };

static int run_stress(int fd, uint64_t start, uint64_t end, int delay_ms)
{
	uint64_t total_err = 0;
	fprintf(stderr, "# stress %#llx..%#llx (%llu MiB), delay=%dms\n",
		(unsigned long long)start, (unsigned long long)end,
		(unsigned long long)((end - start) >> 20), delay_ms);
	printf("pass\tphase\tbytes\terrors\tsecs\tMB/s\n");

	for (int pass = 0; pass < 6; pass++) {
		uint64_t err = 0, shown = 0;
		double t0 = now_s();
		/* write phase: whole range before any verify (catches mirroring) */
		for (uint64_t off = start; off < end; off += CHUNK) {
			size_t len = (end - off) < CHUNK ? (size_t)(end - off) : CHUNK;
			volatile uint32_t *m = mmap(0, len, PROT_READ | PROT_WRITE,
						    MAP_SHARED, fd, (off_t)off);
			if (m == MAP_FAILED) { err += len / 4; continue; }
			if (pass == 5)
				for (size_t i = 0; i < len / 4; i++) m[i] = 0;
			else
				for (size_t i = 0; i < len / 4; i++)
					m[i] = stress_pat(off + i * 4, pass);
			munmap((void *)m, len);
		}
		double t1 = now_s();
		if (pass == 4 && delay_ms > 0) {
			struct timespec ts = { delay_ms / 1000,
					       (long)(delay_ms % 1000) * 1000000L };
			nanosleep(&ts, 0);
		}
		/* verify phase */
		for (uint64_t off = start; off < end; off += CHUNK) {
			size_t len = (end - off) < CHUNK ? (size_t)(end - off) : CHUNK;
			volatile uint32_t *m = mmap(0, len, PROT_READ,
						    MAP_SHARED, fd, (off_t)off);
			if (m == MAP_FAILED) { err += len / 4; continue; }
			for (size_t i = 0; i < len / 4; i++) {
				uint32_t want = pass == 5 ? 0 : stress_pat(off + i * 4, pass);
				uint32_t got  = m[i];
				if (got != want) {
					err++;
					if (shown++ < 16)
						fprintf(stderr,
							"# MISMATCH pass=%s phys=%#010llx want=%08x got=%08x\n",
							pass_name[pass],
							(unsigned long long)(off + i * 4),
							want, got);
				}
			}
			munmap((void *)m, len);
		}
		double t2 = now_s();
		double mb = (double)(end - start) / 1048576.0;
		printf("%s\twrite\t%llu\t-\t%.1f\t%.1f\n", pass_name[pass],
		       (unsigned long long)(end - start), t1 - t0, mb / (t1 - t0));
		printf("%s\tverify\t%llu\t%llu\t%.1f\t%.1f\n", pass_name[pass],
		       (unsigned long long)(end - start), (unsigned long long)err,
		       t2 - t1 - (pass == 4 ? delay_ms / 1000.0 : 0),
		       mb / (t2 - t1 - (pass == 4 ? delay_ms / 1000.0 : 0)));
		fflush(stdout);
		total_err += err;
	}
	fprintf(stderr, "# stress summary: %s (%llu word errors)\n",
		total_err ? "FAIL — region NOT reclaim-safe" : "PASS — no HW writer, no mirror, all bits hold",
		(unsigned long long)total_err);
	return total_err ? 2 : 0;
}

int main(int argc, char **argv)
{
	uint64_t start = argc > 1 ? strtoull(argv[1], 0, 16) : 0x04700000ull;
	uint64_t end   = argc > 2 ? strtoull(argv[2], 0, 16) : 0x08000000ull;
	int settle_ms  = argc > 3 && argv[3][0] != '-' ? atoi(argv[3]) : 8000;
	int write_test = 0, stress = 0, force = 0, delay_ms = 15000;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--write-test")) write_test = 1;
		if (!strcmp(argv[i], "--stress"))     stress = 1;
		if (!strcmp(argv[i], "--force"))      force = 1;
		if (!strcmp(argv[i], "--delay-ms") && i + 1 < argc) delay_ms = atoi(argv[++i]);
	}

	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { perror("open /dev/mem"); return 1; }

	if (stress) {
		if (start & (PGSZ - 1) || end & (PGSZ - 1) || end <= start) {
			fprintf(stderr, "# stress: bad range (page-align start/end)\n");
			return 1;
		}
		int unsafe = overlaps_system_ram(start, end);
		if (start < FB_END && end > FB_START) {
			fprintf(stderr, "# REFUSE: range overlaps live fb scanout %#llx..%#llx\n",
				FB_START, FB_END);
			unsafe = 1;
		}
		if (unsafe && !force) {
			fprintf(stderr, "# stress aborted (use --force to override)\n");
			return 1;
		}
		return run_stress(fd, start, end, delay_ms);
	}

	size_t n = (end - start) / WIN;
	uint32_t *h1 = calloc(n, 4), *h2 = calloc(n, 4);
	if (!h1 || !h2) { fprintf(stderr, "oom\n"); return 1; }

	fprintf(stderr, "# lux-memprobe %#llx..%#llx settle=%dms windows=%zu\n",
		(unsigned long long)start, (unsigned long long)end, settle_ms, n);

	/* pass 1 */
	for (size_t i = 0; i < n; i++) {
		off_t phys = start + (uint64_t)i * WIN;
		volatile uint32_t *m = mmap(0, WIN, PROT_READ, MAP_SHARED, fd, phys);
		if (m == MAP_FAILED) { h1[i] = 0xdeadbeef; continue; }
		h1[i] = hash_window(m, WIN / 4);
		munmap((void *)m, WIN);
	}

	/* settle while HW (AVP/display/HDMI) keeps running */
	struct timespec ts = { settle_ms / 1000, (long)(settle_ms % 1000) * 1000000L };
	nanosleep(&ts, 0);

	/* pass 2 */
	for (size_t i = 0; i < n; i++) {
		off_t phys = start + (uint64_t)i * WIN;
		volatile uint32_t *m = mmap(0, WIN, PROT_READ, MAP_SHARED, fd, phys);
		if (m == MAP_FAILED) { h2[i] = 0xdeadbeef; continue; }
		h2[i] = hash_window(m, WIN / 4);
		munmap((void *)m, WIN);
	}

	printf("phys_start\tsize\tclass\tp1\tp2\tnote\n");
	size_t zero=0, stable=0, changing=0, ff=0, err=0;
	uint64_t run_start = 0; const char *run_class = 0;
	for (size_t i = 0; i <= n; i++) {
		const char *cls;
		if (i == n) cls = "END";
		else if (h1[i] == 0xdeadbeef || h2[i] == 0xdeadbeef) { cls = "MAPERR"; err++; }
		else if (h1[i] == 0xffffffffu && h2[i] == 0xffffffffu) { cls = "FF"; ff++; }
		else if (h1[i] == 0 && h2[i] == 0) { cls = "ZERO"; zero++; }
		else if (h1[i] != h2[i]) { cls = "CHANGING"; changing++; }
		else { cls = "STABLE"; stable++; }
		/* run-length coalesce for readability */
		if (run_class && strcmp(cls, run_class)) {
			uint64_t rs = start + run_start * WIN;
			uint64_t sz = (i - run_start) * WIN;
			printf("%#010llx\t%#llx\t%s\t-\t-\t%llu KiB\n",
			       (unsigned long long)rs, (unsigned long long)sz,
			       run_class, (unsigned long long)(sz >> 10));
			run_start = i;
		}
		if (!run_class || strcmp(cls, run_class)) run_class = cls;
		if (i == n) break;
		if (run_class != cls) run_start = i;
	}
	fprintf(stderr, "# summary: ZERO=%zu STABLE=%zu CHANGING=%zu FF=%zu MAPERR=%zu (x%uKiB windows)\n",
		zero, stable, changing, ff, err, WIN >> 10);
	fprintf(stderr, "# reclaim candidates = contiguous ZERO/STABLE runs NOT adjacent to CHANGING; verify with --write-test + HDMI-active re-run before trusting.\n");

	if (write_test) {
		fprintf(stderr, "# write-test: walking pattern on ZERO windows only (RISKY)\n");
		for (size_t i = 0; i < n; i++) {
			if (!(h1[i] == 0 && h2[i] == 0)) continue;
			off_t phys = start + (uint64_t)i * WIN;
			volatile uint32_t *m = mmap(0, WIN, PROT_READ|PROT_WRITE, MAP_SHARED, fd, phys);
			if (m == MAP_FAILED) continue;
			int ok = 1;
			for (uint32_t bit = 0; bit < 32; bit++) {
				uint32_t pat = 1u << bit;
				m[0] = pat; m[WIN/8] = pat; m[WIN/4 - 1] = pat;
				if (m[0] != pat || m[WIN/8] != pat || m[WIN/4 - 1] != pat) { ok = 0; break; }
			}
			m[0] = 0; m[WIN/8] = 0; m[WIN/4 - 1] = 0;
			munmap((void *)m, WIN);
			printf("%#010llx\t%#x\tWRITE_%s\t-\t-\t-\n",
			       (unsigned long long)phys, WIN, ok ? "OK" : "FAIL");
		}
	}
	close(fd);
	return 0;
}
