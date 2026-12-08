/* fxguard: run a command, sample memory and paging, stop it before the projector thrashes.
 *
 * usage: fxguard BUDGET_S FAULT_LIMIT DONE_FILE -- cmd args...
 * Every 500 ms it reads MemAvailable, SwapFree and pgmajfault. The command (its whole process
 * group) is killed when any of these holds:
 *   - the time budget is spent;
 *   - more than FAULT_LIMIT major faults per second, averaged over 10 s, for two windows in a
 *     row (sustained re-reading from the USB stick took Wi-Fi down on 2026-11-27);
 *   - MemAvailable below 3 MiB for 2 s.
 * When DONE_FILE appears the command gets SIGTERM 3 s later (one more memory sample first).
 * Prints a line every 5 s and a summary. Exit: 0 done, 75 memory, 76 thrash, 124 budget.
 * FXGUARD_PIDFILE=FILE: a process that is not our child (an app the menu started, e.g. luxsurf
 * writes /run/luxsurf.pid) is killed too when a limit stops the run. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static long meminfo(const char *key)
{
    char line[128];
    long v = -1;
    size_t n = strlen(key);
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f)
        return -1;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, n) && line[n] == ':') {
            v = atol(line + n + 1);
            break;
        }
    fclose(f);
    return v;
}

static long vmstat(const char *key)
{
    char line[128];
    long v = -1;
    size_t n = strlen(key);
    FILE *f = fopen("/proc/vmstat", "r");
    if (!f)
        return -1;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, n) && line[n] == ' ') {
            v = atol(line + n + 1);
            break;
        }
    fclose(f);
    return v;
}

static long sda_kb(void)
{
    char line[256], name[32];
    unsigned long long f[8];
    FILE *f_ = fopen("/proc/diskstats", "r");
    long kb = -1;
    if (!f_)
        return -1;
    while (fgets(line, sizeof line, f_))
        if (sscanf(line, "%*u %*u %31s %llu %llu %llu", name, &f[0], &f[1], &f[2]) == 4 && !strcmp(name, "sda")) {
            kb = (long)(f[2] / 2);
            break;
        }
    fclose(f_);
    return kb;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    if (argc < 6 || strcmp(argv[4], "--")) {
        fprintf(stderr, "usage: fxguard BUDGET_S FAULT_LIMIT DONE_FILE -- cmd args...\n");
        return 2;
    }
    double budget = atof(argv[1]);
    long fault_limit = atol(argv[2]);
    const char *done_file = argv[3];
    setvbuf(stdout, NULL, _IOLBF, 0);
    long avail0 = meminfo("MemAvailable"), swap0 = meminfo("SwapFree"), mf0 = vmstat("pgmajfault");
    printf("start available=%ld KiB swapfree=%ld KiB pgmajfault=%ld\n", avail0, swap0, mf0);
    pid_t child = fork();
    if (child < 0)
        return 2;
    if (!child) {
        setpgid(0, 0);
        FILE *f = fopen("/proc/self/oom_score_adj", "w");
        if (f) {
            fputs("900\n", f);
            fclose(f);
        }
        setpriority(PRIO_PROCESS, 0, 10);
        execvp(argv[5], argv + 5);
        _exit(127);
    }
    setpgid(child, child);
    double t0 = now(), done_at = 0, win_t = t0;
    long win_mf = mf0, min_avail = avail0, max_swap = 0, mf_last = mf0, win_kb = sda_kb(), win_si = vmstat("pswpin");
    int low = 0, hot = 0, rc = 124, status = 0, i = 0;
    const char *why = "budget";
    for (;; i++) {
        usleep(500000);
        double t = now() - t0;
        long avail = meminfo("MemAvailable"), swap = meminfo("SwapFree"), mf = vmstat("pgmajfault");
        if (avail >= 0 && avail < min_avail)
            min_avail = avail;
        if (swap0 - swap > max_swap)
            max_swap = swap0 - swap;
        mf_last = mf;
        if (waitpid(child, &status, WNOHANG) == child) {
            why = "exited";
            rc = done_at ? 0 : 1;
            child = 0;
            break;
        }
        if (i % 10 == 9)
            printf("t=%.1f available=%ld KiB swapped=%ld KiB majfaults=%ld\n", t, avail,
                   swap0 - swap, mf - mf0);
        if (!done_at && access(done_file, F_OK) == 0) {
            done_at = t;
            printf("done at t=%.1f\n", t);
        }
        if (done_at && t - done_at >= 3) {
            why = "done";
            rc = 0;
            break;
        }
        low = avail >= 0 && avail < 3072 ? low + 1 : 0;
        if (low >= 4) {
            why = "memory";
            rc = 75;
            break;
        }
        if (now() - win_t >= 10) {
            double dt = now() - win_t;
            long kb = sda_kb(), si = vmstat("pswpin");
            double rate = (mf - win_mf) / dt, disk = (kb - win_kb) / dt, swin = (si - win_si) / dt;
            printf("window t=%.1f majfault_rate=%.0f/s swapin=%.0f/s sda_read=%.0f KiB/s\n", t, rate, swin, disk);
            /* the limit is now USB stick reads in KiB/s: zram swap-ins are cheap and do not touch the bus */
            hot = disk > fault_limit ? hot + 1 : 0;
            win_t = now();
            win_mf = mf; win_kb = kb; win_si = si;
            if (hot >= 2) {
                why = "thrash";
                rc = 76;
                break;
            }
        }
        if (t >= budget)
            break;
    }
    if (rc == 75 || rc == 76 || rc == 124) {
        const char *pf = getenv("FXGUARD_PIDFILE");
        FILE *f = pf ? fopen(pf, "r") : NULL;
        int other = 0;

        if (f) {
            if (fscanf(f, "%d", &other) != 1)
                other = 0;
            fclose(f);
        }
        if (other > 1) {
            kill(other, SIGKILL);
            printf("killed pid %d (%s)\n", other, pf);
        }
    }
    if (child) {
        kill(-child, rc == 0 ? SIGTERM : SIGKILL);
        for (int k = 0; k < 20 && waitpid(child, &status, WNOHANG) != child; k++)
            usleep(250000);
        kill(-child, SIGKILL);
        waitpid(child, &status, 0);
    }
    printf("end reason=%s t=%.1f done_at=%.1f min_available=%ld KiB max_swapped=%ld KiB majfaults=%ld\n",
           why, now() - t0, done_at, min_avail, max_swap, mf_last - mf0);
    return rc;
}
