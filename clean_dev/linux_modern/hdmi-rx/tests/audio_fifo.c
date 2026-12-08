#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../hdmirx_core.h"
#include "../hdmirx_present.h"

#define BIT(n) (1u << (n))
#define msecs_to_jiffies(ms) (ms)
#define time_after_eq(a, b) ((long)((a) - (b)) >= 0)
#define time_before(a, b) ((long)((a) - (b)) < 0)
#define READ_ONCE(v) (v)
#define spin_lock(v) assert(++*(v) == 1)
#define spin_unlock(v) assert(--*(v) == 0)
#define mutex_lock(v) spin_lock(v)
#define mutex_unlock(v) spin_unlock(v)
#define wake_up_all(v) (++*(v))

static unsigned long jiffies = 500;
static bool trialpcm = true, stopped, qualified = true, late, no_worker, bad_restore;
static unsigned writes, delays, reads;
static u32 regs[1024];

struct hdmirx {
    int audio_lock, lock, fifo_wait, fifo_result;
    bool session, fifo_pending, fifo_fault_only;
    unsigned long fifo_deadline, fifo_next;
    u32 fifo_pulses, fifo_epoch, fifo_status[2], fifo_irq[2];
    struct hrx_audio audio;
    void *ctrl;
};

static bool kthread_should_stop(void) { return stopped; }

static u32 readl(const void *p)
{
    assert(p == &regs[DW_AUD_FIFO_CTRL/4] || p == &regs[DW_AUD_FIFO_STS/4] ||
           p == &regs[DW_AUD_FIFO_ISTS/4]);
    reads++;
    return *(const u32 *)p;
}

static void writel(u32 v, void *p)
{
    assert(p == &regs[DW_AUD_FIFO_CTRL/4]);
    assert(v == (writes % 2 ? 0x10000u : 0x10001u));
    *(u32 *)p = v;
    if (++writes % 2 == 0) {
        regs[DW_AUD_FIFO_STS/4] = 0; /* recorded post-pulse value */
        if (bad_restore)
            *(u32 *)p = 0;
    }
}

static void udelay(unsigned us)
{
    assert(us == 20 && writes % 2);
    delays++;
}

#include "service.inc"

#define wait_event_timeout(queue, condition, ms) do {      \
    assert((ms) == 350 && d->lock && !d->audio_lock);     \
    if (late || no_worker) jiffies = d->fifo_deadline;    \
    if (!no_worker) service_audio_fifo(d, qualified);    \
    assert((condition) || no_worker);                    \
} while (0)

#include "request.inc"

static int copy_from_user(void *to, const void *from, size_t n)
{
    if (!from) return 1;
    memcpy(to, from, n);
    return 0;
}

#define __user
static int dispatch(struct hdmirx *g, unsigned cmd, const u32 *arg)
{
    switch (cmd) {
#include "ioctls.inc"
    default: return -ENOTTY;
    }
}

int main(void)
{
    struct hdmirx d = { .session = true, .audio.pcm48 = 1, .ctrl = regs };
    _Static_assert(HRX_AUDIO_RETRY != HRX_AUDIO_RESYNC, "distinct ioctls");
    _Static_assert(_IOC_NR(HRX_AUDIO_RETRY) == 0x7c && _IOC_SIZE(HRX_AUDIO_RETRY) == 4,
                   "userspace ABI");

    regs[DW_AUD_FIFO_CTRL/4] = 0x10000;
    regs[DW_AUD_FIFO_ISTS/4] = 0x1f; /* sticky even with zero FIFO status */
    assert(dispatch(&d, HRX_AUDIO_RETRY, NULL) == -EFAULT);
    trialpcm = false;
    assert(request_audio_fifo(&d, 0, true) == -EOPNOTSUPP);
    trialpcm = true;
    d.session = false;
    assert(request_audio_fifo(&d, 0, true) == -ENOLINK);
    d.session = true;
    d.audio.pcm48 = 0;
    assert(request_audio_fifo(&d, 0, true) == -ENOLINK);
    d.audio.pcm48 = 1;
    assert(request_audio_fifo(&d, 1, true) == -ESTALE);
    assert(!reads && !writes);
    qualified = false;
    assert(request_audio_fifo(&d, 0, true) == -ENOLINK);
    jiffies += 2000;
    qualified = true;
    stopped = true;
    assert(request_audio_fifo(&d, 0, true) == -ENOLINK);
    jiffies += 2000;
    stopped = false;
    late = true;
    assert(request_audio_fifo(&d, 0, true) == -ETIMEDOUT);
    jiffies += 2000;
    late = false;
    no_worker = true;
    assert(request_audio_fifo(&d, 0, true) == -ETIMEDOUT);
    assert(!d.fifo_pending);
    service_audio_fifo(&d, true);
    assert(!reads && !writes);
    jiffies += 2000;
    no_worker = false;
    regs[DW_AUD_FIFO_CTRL/4] |= 1;
    assert(request_audio_fifo(&d, 0, true) == -EBUSY && !writes);
    regs[DW_AUD_FIFO_CTRL/4] &= ~1u;
    jiffies += 2000;

    /* The original unconditional command remains usable at startup. */
    assert(!dispatch(&d, HRX_AUDIO_RESYNC, &(u32){0}));
    assert(d.fifo_pulses == 1 && d.fifo_epoch == 0 && writes == 2);
    assert(request_audio_fifo(&d, 0, true) == -EALREADY);
    assert(request_audio_fifo(&d, 2, true) == -ESTALE);
    assert(request_audio_fifo(&d, 1, true) == -EAGAIN);

    /* Try every combination of threshold and overflow/underflow. The
     * worker must use the live status even when the cached status differs. */
    for (u32 status = 0; status < 32; status++) {
        unsigned before = d.fifo_pulses;
        u32 epoch = d.fifo_epoch + 1;
        jiffies += 2000;
        regs[DW_AUD_FIFO_STS/4] = status;
        d.audio.fifo_status = ~status;
        if ((status & 4) && (status & 24)) {
            assert(!dispatch(&d, HRX_AUDIO_RETRY, &epoch));
            assert(d.fifo_pulses == before + 1 && d.fifo_epoch == epoch);
            assert(d.fifo_status[0] == status && !d.fifo_status[1]);
            assert(d.fifo_irq[0] == 31 && d.fifo_irq[1] == 31);
        } else {
            assert(dispatch(&d, HRX_AUDIO_RETRY, &epoch) == -EAGAIN);
            assert(d.fifo_pulses == before && d.fifo_epoch == epoch - 1);
        }
        assert(writes == d.fifo_pulses * 2 && delays == d.fifo_pulses);
        assert(!d.fifo_pending && !d.audio_lock && !d.lock);
    }

    jiffies += 2000;
    regs[DW_AUD_FIFO_STS/4] = 0x0d;
    bad_restore = true;
    assert(request_audio_fifo(&d, d.fifo_epoch + 1, true) == -EIO);
    assert(request_audio_fifo(&d, d.fifo_epoch, true) == -EALREADY);
    puts("audio FIFO: legacy / guarded pulses, 32 live status combinations, epoch, timeout and cooldown passed");
    return 0;
}
