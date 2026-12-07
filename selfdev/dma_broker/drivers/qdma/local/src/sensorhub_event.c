/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#include <linux/atomic.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/kref.h>
#include <linux/kthread.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#include "sensorhub_event.h"
#include "sensorhub_clock_uapi.h"

#define SENSORHUB_QDMA_IRQ_TS_FIFO_DEPTH 4096U
#define SENSORHUB_QDMA_IRQ_TS_READ_BATCH 32U

struct sensorhub_qdma_event_ctx {
    struct kref refcount;
    struct pci_dev* pdev;
    struct mutex clock_lock;
    void __iomem* clock_regs;
    u32 clock_seq;
    wait_queue_head_t waitq;
    wait_queue_head_t irqts_waitq;
    atomic64_t irq_count[SENSORHUB_QDMA_PAIR_IRQ_COUNT];
    struct sensorhub_qdma_irq_timestamp_v1 last_irq[SENSORHUB_QDMA_SUCCESS_IRQ_COUNT];
    u64 last_irq_raw[SENSORHUB_QDMA_SUCCESS_IRQ_COUNT];
    atomic64_t invalid_irq_count;
    atomic64_t irqts_dropped;
    atomic_t removed;
    atomic_t irqts_reader_open;
    /* raw3 user vectors run in hard IRQ, including force-threaded kernels. */
    raw_spinlock_t irqts_lock;
    struct sensorhub_qdma_irq_timestamp_v1* irqts_ring;
    unsigned int irqts_head;
    unsigned int irqts_tail;
    unsigned int irqts_count;
    bool event_registered;
    bool irqts_registered;
    char name[32];
    char irqts_name[32];
    struct miscdevice miscdev;
    struct miscdevice irqts_miscdev;
};

struct sensorhub_qdma_event_file {
    struct sensorhub_qdma_event_ctx* ctx;
    u64 last_seen[SENSORHUB_QDMA_PAIR_IRQ_COUNT];
};

static_assert(sizeof(struct sensorhub_qdma_event_snapshot_v2) == 56);
static_assert(sizeof(struct sensorhub_qdma_irq_timestamp_v1) == 40);

u64 sensorhub_qdma_event_count(struct sensorhub_qdma_event_ctx* ctx, u32 vector)
{
    return ctx && vector < SENSORHUB_QDMA_SUCCESS_IRQ_COUNT ? (u64)atomic64_read(&ctx->irq_count[vector]) : 0;
}

int sensorhub_qdma_event_wait(struct sensorhub_qdma_event_ctx* ctx, u32 vector, u64 seen, unsigned int timeout_ms)
{
    if (!ctx || vector >= SENSORHUB_QDMA_SUCCESS_IRQ_COUNT) {
        return -EINVAL;
    }
    /* kthread_stop wakes this task and the condition makes that wake terminal. */
    wait_event_interruptible_timeout(
        ctx->waitq,
        kthread_should_stop() || atomic_read(&ctx->removed) || sensorhub_qdma_event_count(ctx, vector) != seen,
        msecs_to_jiffies(timeout_ms));
    return atomic_read(&ctx->removed) ? -ENODEV : 0;
}

wait_queue_head_t* sensorhub_qdma_event_waitqueue(struct sensorhub_qdma_event_ctx* ctx)
{
    return ctx ? &ctx->waitq : NULL;
}
bool sensorhub_qdma_event_removed(struct sensorhub_qdma_event_ctx* ctx)
{
    return !ctx || atomic_read(&ctx->removed);
}
void sensorhub_qdma_event_latest(struct sensorhub_qdma_event_ctx* ctx, u32 vector,
                                 struct sensorhub_qdma_irq_timestamp_v1* record)
{
    sensorhub_qdma_event_latest_raw(ctx, vector, record, NULL);
}
void sensorhub_qdma_event_latest_raw(struct sensorhub_qdma_event_ctx* ctx, u32 vector,
                                     struct sensorhub_qdma_irq_timestamp_v1* record, u64* raw_ns)
{
    unsigned long flags;
    memset(record, 0, sizeof(*record));
    if (raw_ns) {
        *raw_ns = 0;
    }
    if (!ctx || vector >= SENSORHUB_QDMA_SUCCESS_IRQ_COUNT) {
        return;
    }
    raw_spin_lock_irqsave(&ctx->irqts_lock, flags);
    *record = ctx->last_irq[vector];
    if (raw_ns) {
        *raw_ns = ctx->last_irq_raw[vector];
    }
    raw_spin_unlock_irqrestore(&ctx->irqts_lock, flags);
}

static bool sensorhub_qdma_event_changed(const struct sensorhub_qdma_event_file* event_file)
{
    int i;

    for (i = 0; i < SENSORHUB_QDMA_PAIR_IRQ_COUNT; i++) {
        if ((u64)atomic64_read(&event_file->ctx->irq_count[i]) != event_file->last_seen[i]) {
            return true;
        }
    }

    return false;
}

static void sensorhub_qdma_event_ctx_release(struct kref* refcount)
{
    struct sensorhub_qdma_event_ctx* ctx = container_of(refcount, struct sensorhub_qdma_event_ctx, refcount);

    kvfree(ctx->irqts_ring);
    pci_dev_put(ctx->pdev);
    kfree(ctx);
}

static bool sensorhub_qdma_irqts_available(const struct sensorhub_qdma_event_ctx* ctx)
{
    return READ_ONCE(ctx->irqts_count) != 0;
}

static void sensorhub_qdma_irqts_reset(struct sensorhub_qdma_event_ctx* ctx)
{
    unsigned long flags;

    raw_spin_lock_irqsave(&ctx->irqts_lock, flags);
    ctx->irqts_head = 0;
    ctx->irqts_tail = 0;
    ctx->irqts_count = 0;
    atomic64_set(&ctx->irqts_dropped, 0);
    raw_spin_unlock_irqrestore(&ctx->irqts_lock, flags);
}

static void sensorhub_qdma_irqts_push(struct sensorhub_qdma_event_ctx* ctx,
                                      struct sensorhub_qdma_irq_timestamp_v1* record, u64 raw_ns)
{
    unsigned long flags;

    raw_spin_lock_irqsave(&ctx->irqts_lock, flags);
    if (ctx->irqts_count == SENSORHUB_QDMA_IRQ_TS_FIFO_DEPTH) {
        ctx->irqts_tail = (ctx->irqts_tail + 1) % SENSORHUB_QDMA_IRQ_TS_FIFO_DEPTH;
        ctx->irqts_count--;
        atomic64_inc(&ctx->irqts_dropped);
    }
    record->dropped_events = atomic64_read(&ctx->irqts_dropped);
    ctx->last_irq[record->vector] = *record;
    ctx->last_irq_raw[record->vector] = raw_ns;
    ctx->irqts_ring[ctx->irqts_head] = *record;
    ctx->irqts_head = (ctx->irqts_head + 1) % SENSORHUB_QDMA_IRQ_TS_FIFO_DEPTH;
    ctx->irqts_count++;
    raw_spin_unlock_irqrestore(&ctx->irqts_lock, flags);

    wake_up_interruptible(&ctx->irqts_waitq);
}

static int sensorhub_qdma_event_open(struct inode* inode, struct file* file)
{
    struct miscdevice* miscdev = file->private_data;
    struct sensorhub_qdma_event_ctx* ctx = container_of(miscdev, struct sensorhub_qdma_event_ctx, miscdev);
    struct sensorhub_qdma_event_file* event_file;
    int i;

    if (!kref_get_unless_zero(&ctx->refcount)) {
        return -ENODEV;
    }
    if (atomic_read(&ctx->removed)) {
        kref_put(&ctx->refcount, sensorhub_qdma_event_ctx_release);
        return -ENODEV;
    }

    event_file = kzalloc(sizeof(*event_file), GFP_KERNEL);
    if (!event_file) {
        kref_put(&ctx->refcount, sensorhub_qdma_event_ctx_release);
        return -ENOMEM;
    }

    event_file->ctx = ctx;
    for (i = 0; i < SENSORHUB_QDMA_PAIR_IRQ_COUNT; i++) {
        event_file->last_seen[i] = atomic64_read(&ctx->irq_count[i]);
    }
    file->private_data = event_file;

    return nonseekable_open(inode, file);
}

static int sensorhub_qdma_event_release(struct inode* inode, struct file* file)
{
    struct sensorhub_qdma_event_file* event_file = file->private_data;

    (void)inode;
    if (event_file) {
        kref_put(&event_file->ctx->refcount, sensorhub_qdma_event_ctx_release);
        kfree(event_file);
    }

    return 0;
}

static ssize_t sensorhub_qdma_event_read(struct file* file, char __user* buf, size_t count, loff_t* ppos)
{
    struct sensorhub_qdma_event_file* event_file = file->private_data;
    struct sensorhub_qdma_event_ctx* ctx = event_file->ctx;
    struct sensorhub_qdma_event_snapshot_v2 snapshot = {
        .version = SENSORHUB_QDMA_EVENT_ABI_VERSION,
    };
    int ret;
    int i;

    (void)ppos;
    if (count < sizeof(snapshot)) {
        return -EINVAL;
    }

    for (;;) {
        if (atomic_read(&ctx->removed)) {
            return -ENODEV;
        }
        if (sensorhub_qdma_event_changed(event_file)) {
            break;
        }
        if (file->f_flags & O_NONBLOCK) {
            return -EAGAIN;
        }

        ret = wait_event_interruptible(ctx->waitq,
                                       atomic_read(&ctx->removed) || sensorhub_qdma_event_changed(event_file));
        if (ret) {
            return ret;
        }
    }

    if (atomic_read(&ctx->removed)) {
        return -ENODEV;
    }

    for (i = 0; i < SENSORHUB_QDMA_PAIR_IRQ_COUNT; i++) {
        snapshot.irq_count[i] = atomic64_read(&ctx->irq_count[i]);
        if (snapshot.irq_count[i] != event_file->last_seen[i]) {
            snapshot.changed_mask |= BIT(i);
        }
    }

    if (copy_to_user(buf, &snapshot, sizeof(snapshot))) {
        return -EFAULT;
    }

    for (i = 0; i < SENSORHUB_QDMA_PAIR_IRQ_COUNT; i++) {
        event_file->last_seen[i] = snapshot.irq_count[i];
    }

    return sizeof(snapshot);
}

static __poll_t sensorhub_qdma_event_poll(struct file* file, struct poll_table_struct* wait)
{
    struct sensorhub_qdma_event_file* event_file = file->private_data;
    struct sensorhub_qdma_event_ctx* ctx = event_file->ctx;
    __poll_t mask = 0;

    poll_wait(file, &ctx->waitq, wait);
    if (atomic_read(&ctx->removed)) {
        mask |= EPOLLHUP | EPOLLERR;
    } else if (sensorhub_qdma_event_changed(event_file)) {
        mask |= EPOLLIN | EPOLLRDNORM;
    }

    return mask;
}

static int ExchangeSensorhubClockLocked(struct sensorhub_qdma_event_ctx* ctx, struct sensorhub_clock_exchange_v2* s)
{
    u32 lo, hi;

    if (atomic_read(&ctx->removed) || !ctx->clock_regs || pci_channel_offline(ctx->pdev)) {
        return -ENODEV;
    }
    if (readl(ctx->clock_regs + 0x8e4) != 0x43580101U) {
        return -EOPNOTSUPP;
    }
    if (++ctx->clock_seq == 0) {
        ++ctx->clock_seq;
    }
    s->seq = ctx->clock_seq;
    s->host_tx_ns = ktime_get_raw_ns();
    mb();
    writel(s->seq, ctx->clock_regs + 0x8e8);
    if (readl(ctx->clock_regs + 0x8e8) != s->seq) {
        return -EIO;
    }
    lo = readl(ctx->clock_regs + 0x8ec);
    mb();
    s->host_rx_ns = ktime_get_raw_ns();
    if (lo != s->seq) {
        return -EIO;
    }
    lo = readl(ctx->clock_regs + 0x8f0);
    hi = readl(ctx->clock_regs + 0x8f4);
    s->fpga_rx_ns = ((u64)hi << 32) | lo;
    lo = readl(ctx->clock_regs + 0x8f8);
    hi = readl(ctx->clock_regs + 0x8fc);
    s->fpga_tx_ns = ((u64)hi << 32) | lo;
    if (readl(ctx->clock_regs + 0x8e8) != s->seq || s->host_rx_ns < s->host_tx_ns || s->fpga_tx_ns < s->fpga_rx_ns ||
        s->fpga_tx_ns == U64_MAX) {
        return -EIO;
    }
    s->flags = 1;
    return 0;
}

static long sensorhub_clock_ioctl(struct file* file, unsigned int cmd, unsigned long arg)
{
    struct sensorhub_qdma_event_ctx* ctx = ((struct sensorhub_qdma_event_file*)file->private_data)->ctx;
    struct sensorhub_clock_exchange_v2 s = {.version = 3, .clock_id = 4};
    int ret;

    BUILD_BUG_ON(sizeof(s) != 48);
    if (cmd != SENSORHUB_CLOCK_EXCHANGE_RAW) {
        return -ENOTTY;
    }
    if (mutex_lock_interruptible(&ctx->clock_lock)) {
        return -ERESTARTSYS;
    }
    ret = ExchangeSensorhubClockLocked(ctx, &s);
    mutex_unlock(&ctx->clock_lock);
    if (ret) {
        return ret;
    }
    return copy_to_user((void __user*)arg, &s, sizeof(s)) ? -EFAULT : 0;
}

static const struct file_operations sensorhub_qdma_event_fops = {
    .owner = THIS_MODULE,
    .open = sensorhub_qdma_event_open,
    .release = sensorhub_qdma_event_release,
    .read = sensorhub_qdma_event_read,
    .poll = sensorhub_qdma_event_poll,
    .unlocked_ioctl = sensorhub_clock_ioctl,
    .llseek = no_llseek,
};

static int sensorhub_qdma_irqts_open(struct inode* inode, struct file* file)
{
    struct miscdevice* miscdev = file->private_data;
    struct sensorhub_qdma_event_ctx* ctx = container_of(miscdev, struct sensorhub_qdma_event_ctx, irqts_miscdev);
    int ret;

    if (atomic_cmpxchg(&ctx->irqts_reader_open, 0, 1) != 0) {
        return -EBUSY;
    }
    if (!kref_get_unless_zero(&ctx->refcount)) {
        atomic_set(&ctx->irqts_reader_open, 0);
        return -ENODEV;
    }
    if (atomic_read(&ctx->removed)) {
        kref_put(&ctx->refcount, sensorhub_qdma_event_ctx_release);
        atomic_set(&ctx->irqts_reader_open, 0);
        return -ENODEV;
    }

    /* Match event-device semantics: a new reader observes future IRQs. */
    sensorhub_qdma_irqts_reset(ctx);
    file->private_data = ctx;
    ret = nonseekable_open(inode, file);
    if (ret) {
        kref_put(&ctx->refcount, sensorhub_qdma_event_ctx_release);
        atomic_set(&ctx->irqts_reader_open, 0);
    }

    return ret;
}

static int sensorhub_qdma_irqts_release(struct inode* inode, struct file* file)
{
    struct sensorhub_qdma_event_ctx* ctx = file->private_data;

    (void)inode;
    if (ctx) {
        atomic_set(&ctx->irqts_reader_open, 0);
        kref_put(&ctx->refcount, sensorhub_qdma_event_ctx_release);
    }

    return 0;
}

static ssize_t sensorhub_qdma_irqts_read(struct file* file, char __user* buf, size_t count, loff_t* ppos)
{
    struct sensorhub_qdma_event_ctx* ctx = file->private_data;
    struct sensorhub_qdma_irq_timestamp_v1 records[SENSORHUB_QDMA_IRQ_TS_READ_BATCH];
    unsigned long flags;
    unsigned int max_records;
    unsigned int record_count = 0;
    int ret;

    (void)ppos;
    if (count < sizeof(records[0])) {
        return -EINVAL;
    }

    for (;;) {
        if (atomic_read(&ctx->removed)) {
            return -ENODEV;
        }
        if (sensorhub_qdma_irqts_available(ctx)) {
            break;
        }
        if (file->f_flags & O_NONBLOCK) {
            return -EAGAIN;
        }

        ret = wait_event_interruptible(ctx->irqts_waitq,
                                       atomic_read(&ctx->removed) || sensorhub_qdma_irqts_available(ctx));
        if (ret) {
            return ret;
        }
    }

    if (atomic_read(&ctx->removed)) {
        return -ENODEV;
    }

    max_records = min_t(unsigned int, count / sizeof(records[0]), SENSORHUB_QDMA_IRQ_TS_READ_BATCH);
    raw_spin_lock_irqsave(&ctx->irqts_lock, flags);
    while (record_count < max_records && ctx->irqts_count) {
        records[record_count++] = ctx->irqts_ring[ctx->irqts_tail];
        ctx->irqts_tail = (ctx->irqts_tail + 1) % SENSORHUB_QDMA_IRQ_TS_FIFO_DEPTH;
        ctx->irqts_count--;
    }
    raw_spin_unlock_irqrestore(&ctx->irqts_lock, flags);

    if (copy_to_user(buf, records, record_count * sizeof(records[0]))) {
        atomic64_add(record_count, &ctx->irqts_dropped);
        return -EFAULT;
    }

    return record_count * sizeof(records[0]);
}

static __poll_t sensorhub_qdma_irqts_poll(struct file* file, struct poll_table_struct* wait)
{
    struct sensorhub_qdma_event_ctx* ctx = file->private_data;
    __poll_t mask = 0;

    poll_wait(file, &ctx->irqts_waitq, wait);
    if (atomic_read(&ctx->removed)) {
        mask |= EPOLLHUP | EPOLLERR;
    } else if (sensorhub_qdma_irqts_available(ctx)) {
        mask |= EPOLLIN | EPOLLRDNORM;
    }

    return mask;
}

static const struct file_operations sensorhub_qdma_irqts_fops = {
    .owner = THIS_MODULE,
    .open = sensorhub_qdma_irqts_open,
    .release = sensorhub_qdma_irqts_release,
    .read = sensorhub_qdma_irqts_read,
    .poll = sensorhub_qdma_irqts_poll,
    .llseek = no_llseek,
};

struct sensorhub_qdma_event_ctx* sensorhub_qdma_event_create(struct pci_dev* pdev)
{
    struct sensorhub_qdma_event_ctx* ctx;
    int i;

    ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
    if (!ctx) {
        return NULL;
    }
    ctx->irqts_ring = kvcalloc(SENSORHUB_QDMA_IRQ_TS_FIFO_DEPTH, sizeof(*ctx->irqts_ring), GFP_KERNEL);
    if (!ctx->irqts_ring) {
        kfree(ctx);
        return NULL;
    }

    kref_init(&ctx->refcount);
    ctx->pdev = pci_dev_get(pdev);
    mutex_init(&ctx->clock_lock);
    init_waitqueue_head(&ctx->waitq);
    init_waitqueue_head(&ctx->irqts_waitq);
    raw_spin_lock_init(&ctx->irqts_lock);
    for (i = 0; i < SENSORHUB_QDMA_PAIR_IRQ_COUNT; i++) {
        atomic64_set(&ctx->irq_count[i], 0);
    }
    atomic64_set(&ctx->invalid_irq_count, 0);
    atomic64_set(&ctx->irqts_dropped, 0);
    atomic_set(&ctx->removed, 0);
    atomic_set(&ctx->irqts_reader_open, 0);

    snprintf(ctx->name, sizeof(ctx->name), "sensorhub_qdma_event%u", PCI_FUNC(pdev->devfn));
    ctx->miscdev.minor = MISC_DYNAMIC_MINOR;
    ctx->miscdev.name = ctx->name;
    ctx->miscdev.fops = &sensorhub_qdma_event_fops;
    ctx->miscdev.parent = &pdev->dev;
    snprintf(ctx->irqts_name, sizeof(ctx->irqts_name), "sensorhub_qdma_irqts%u", PCI_FUNC(pdev->devfn));
    ctx->irqts_miscdev.minor = MISC_DYNAMIC_MINOR;
    ctx->irqts_miscdev.name = ctx->irqts_name;
    ctx->irqts_miscdev.fops = &sensorhub_qdma_irqts_fops;
    ctx->irqts_miscdev.parent = &pdev->dev;

    return ctx;
}

int sensorhub_qdma_event_register(struct sensorhub_qdma_event_ctx* ctx, int clock_bar)
{
    int ret;

    if (!ctx || atomic_read(&ctx->removed)) {
        return -ENODEV;
    }
    if (clock_bar >= 0 && clock_bar < PCI_STD_NUM_BARS && (pci_resource_flags(ctx->pdev, clock_bar) & IORESOURCE_MEM) &&
        pci_resource_len(ctx->pdev, clock_bar) >= 0x900) {
        ctx->clock_regs = pci_iomap(ctx->pdev, clock_bar, 0x900);
        if (!ctx->clock_regs) {
            return -ENOMEM;
        }
    }

    ret = misc_register(&ctx->miscdev);
    if (ret) {
        return ret;
    }
    ctx->event_registered = true;

    ret = misc_register(&ctx->irqts_miscdev);
    if (ret) {
        misc_deregister(&ctx->miscdev);
        ctx->event_registered = false;
        return ret;
    }
    ctx->irqts_registered = true;

    return 0;
}

void sensorhub_qdma_event_mark_removed(struct sensorhub_qdma_event_ctx* ctx)
{
    if (!ctx) {
        return;
    }

    mutex_lock(&ctx->clock_lock);
    atomic_set(&ctx->removed, 1);
    if (ctx->clock_regs) {
        pci_iounmap(ctx->pdev, ctx->clock_regs);
        ctx->clock_regs = NULL;
    }
    mutex_unlock(&ctx->clock_lock);
    wake_up_interruptible(&ctx->waitq);
    wake_up_interruptible(&ctx->irqts_waitq);
}

void sensorhub_qdma_event_release_owner(struct sensorhub_qdma_event_ctx* ctx)
{
    if (!ctx) {
        return;
    }

    sensorhub_qdma_event_mark_removed(ctx);
    if (ctx->irqts_registered) {
        misc_deregister(&ctx->irqts_miscdev);
        ctx->irqts_registered = false;
    }
    if (ctx->event_registered) {
        misc_deregister(&ctx->miscdev);
        ctx->event_registered = false;
    }
    kref_put(&ctx->refcount, sensorhub_qdma_event_ctx_release);
}

void sensorhub_qdma_event_user_irq(unsigned long dev_hndl, int irq_index, unsigned long uld)
{
    struct sensorhub_qdma_event_ctx* ctx = (struct sensorhub_qdma_event_ctx*)uld;
    struct sensorhub_qdma_irq_timestamp_v1 record = {
        .version = SENSORHUB_QDMA_IRQ_TS_ABI_VERSION,
        .flags = SENSORHUB_QDMA_IRQ_TS_F_MONOTONIC_SAMPLED | SENSORHUB_QDMA_IRQ_TS_F_TAI_SAMPLED,
    };
    u64 irq_raw_ns = ktime_get_raw_ns();

    (void)dev_hndl;
    if (!ctx) {
        return;
    }
    if (atomic_read(&ctx->removed)) {
        return;
    }
    if (irq_index < 0 || irq_index >= SENSORHUB_QDMA_PAIR_IRQ_COUNT) {
        atomic64_inc(&ctx->invalid_irq_count);
        return;
    }

    if (irq_index < SENSORHUB_QDMA_SUCCESS_IRQ_COUNT) {
        record.vector = irq_index;
        record.irq_monotonic_ns = ktime_get_mono_fast_ns();
        record.irq_tai_ns = ktime_get_clocktai_ns();
        record.irq_sequence = atomic64_inc_return(&ctx->irq_count[irq_index]);
        sensorhub_qdma_irqts_push(ctx, &record, irq_raw_ns);
    } else {
        atomic64_inc(&ctx->irq_count[irq_index]);
    }
    wake_up_interruptible(&ctx->waitq);
}
