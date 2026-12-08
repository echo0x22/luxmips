/* SPDX-License-Identifier: GPL-2.0-only */
/* Receiver-local video counters, sampled from the renderer's input thread. */
#include <fcntl.h>

static int video_run_dir = -1;
static int64_t next_video_sample;

static void video_stats_init(void)
{
    const char *run = getenv("LUXMIRROR_RUN");
    video_run_dir = open(run && *run ? run : "/run", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (video_run_dir >= 0)
        unlinkat(video_run_dir, "luxairmirror.video", 0);
}

static void video_stats_sample(struct lxrx *rx, int active)
{
    if (video_run_dir < 0) return;
    int64_t now = lxrx_now_us();
    if (active && now < next_video_sample) return;
    next_video_sample = active ? now + 1000000 : 0;
    struct lxrx_stats s;
    lxrx_stats(rx, &s);
    const char *tmp = "luxairmirror.video.tmp";
    int fd = openat(video_run_dir, tmp, O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW, 0600);
    if (fd < 0) return;
    int n = dprintf(fd, "active=%d\nwidth=%d\nheight=%d\nsubmitted=%u\nshown=%u\ndropped=%u\n"
                    "errors=%u\nsampled_us=%" PRId64 "\nlast_shown_us=%" PRId64 "\n",
                    active, s.width, s.height, s.v_in, s.v_shown, s.v_dropped, s.v_errors, now, s.last_shown_t);
    if (close(fd) == 0 && n >= 0)
        renameat(video_run_dir, tmp, video_run_dir, "luxairmirror.video");
}
