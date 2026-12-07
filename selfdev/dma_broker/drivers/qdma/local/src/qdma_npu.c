// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

/* Ascend HBM leases. One file owns one newly-created ST C2H queue.
 * No queue cdev is published: ordinary read/netlink cannot consume this queue.
 * Sleepable operations: device mutex. IRQ path: descq lock -> ring lock.
 * A blocking dequeue NEVER holds the device mutex while sleeping.
 */
#include <linux/capability.h>
#include <linux/compat.h>
#include <linux/kref.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/overflow.h>
#include <linux/pci.h>
#include <linux/poll.h>
#include <linux/sched/mm.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/timekeeping.h>
#include "ascend_kernel_hal.h"
#include "qdma_mod.h"
#include "qdma_npu.h"
#include "qdma_npu_uapi.h"
#include "qdma_npu_frame.h"
#include "qdma_npu_layout.h"
#include "sensorhub_event.h"
#include "libqdma/qdma_peer.h"
#include "libqdma/qdma_dma_memory.h"
#include "libqdma/qdma_broker.h"
#ifdef QDMA_BROKER_ENABLED
#include <kernel/dma_broker.h>
#endif
#include "libqdma/qdma_descq.h"
#include "libqdma/qdma_device.h"
#include "libqdma/qdma_context.h"

struct qdma_npu_device {
    struct kref ref;
    struct miscdevice misc;
    struct mutex lock;
    wait_queue_head_t waitq;
    struct list_head sessions;
    struct xlnx_pci_dev* xpdev;
    struct pci_dev* pdev;
    atomic_t fatal;
    bool dead;
    bool quiesced, unsafe;
    char name[48];
};
struct qdma_npu_session {
    struct list_head node;
    struct list_head range_node;
    struct qdma_npu_device* dev;
    struct mm_struct* mm;
    struct qdma_peer_ring ring;
    struct p2p_page_table* pages;
#ifdef QDMA_BROKER_ENABLED
    struct db_pool* registered_pool;
    struct db_dma_view registered_view;
    u32 registered_pool_id;
#endif
    struct qdma_descq* descq;
    struct task_struct* poll_task;
    unsigned long qhndl;
    u64 cookie;
    u64 va, length;
    u32 mapped;
    u32 state;
    bool queue_added;
    bool started;
    bool orphan;
    bool range_claimed;
    struct qdma_npu_frame_config frame;
    struct qdma_npu_payload_layout layout;
    u64 irq_base, ready_frames;
    u64 irq_seen, delivered_frames, last_delivered;
    /* Worker never takes dev->lock. Serializes latest selection against dropping
     * READY records while copy_to_user is in progress. STOP can safely join it.
     */
    struct mutex frame_lock;
};
static atomic64_t next_cookie = ATOMIC64_INIT(0);
static DEFINE_MUTEX(npu_range_lock);
static LIST_HEAD(npu_ranges);
static_assert(sizeof(struct qdma_npu_bind) == 64);
static_assert(sizeof(struct qdma_npu_packet) == 64);
static_assert(sizeof(struct qdma_npu_status) == 72);
static_assert(sizeof(struct qdma_npu_frame_config) == 272);
static_assert(sizeof(struct qdma_npu_frame) == 2112);
static_assert(sizeof(struct qdma_npu_frame_status) == 64);
static_assert(sizeof(struct qdma_npu_payload_layout) == 288);
static_assert(sizeof(struct qdma_npu_pool_layout_bind) == 336);

/* Serialize registration of the same process VA across ALL QDMA PFs. */
static int npu_claim_range(struct qdma_npu_session* s, u64 va, u64 bytes)
{
    struct qdma_npu_session* other;
    int ret = 0;
    mutex_lock(&npu_range_lock);
    list_for_each_entry(other, &npu_ranges, range_node)
    {
        if (other->mm == s->mm && va < other->va + other->length && other->va < va + bytes) {
            ret = -EBUSY;
            goto out;
        }
    }
    s->va = va;
    s->length = bytes;
    s->range_claimed = true;
    list_add_tail(&s->range_node, &npu_ranges);
out:
    mutex_unlock(&npu_range_lock);
    return ret;
}

static void npu_device_release(struct kref* ref)
{
    struct qdma_npu_device* d = container_of(ref, struct qdma_npu_device, ref);
    pci_dev_put(d->pdev);
    kfree(d);
}

/* Installed HAL calls revocation from its sleepable memory-free preprocessing.
 * Do not take device/descq mutexes or
 * call HAL put from this callback.
 * Emergency containment affects the whole PF. Never re-enable it here. The
 * installed HAL's revocation/drain contract still needs target validation.
 */
static void npu_invalidated(void* data)
{
    struct qdma_npu_session* s = data;
    atomic_set(&s->dev->fatal, 1);
    pci_clear_master(s->dev->pdev);
    if (!pci_wait_for_pending_transaction(s->dev->pdev)) {
        WRITE_ONCE(s->dev->unsafe, true);
        pr_crit("qdma_npu: HAL invalidation could not confirm PCI transaction drain\n");
    }
    qdma_peer_fail(&s->ring, -EPIPE);
}

/* DMA mappings must be removed before PCI core tears down the DMA domain. */
static void npu_unmap_dma(struct qdma_npu_session* s)
{
    qdma_dma_unmap(&s->ring, s->mapped);
    s->mapped = 0;
}

/* Called only after queue teardown (or before any queue can DMA). */
static int npu_unmap(struct qdma_npu_session* s)
{
    int ret;
    npu_unmap_dma(s);
#ifdef QDMA_BROKER_ENABLED
    if (s->registered_pool) {
        db_dma_release(s->registered_pool);
        s->registered_pool = NULL;
        s->registered_pool_id = 0;
        memset(&s->registered_view, 0, sizeof(s->registered_view));
    }
#endif
    if (s->pages) {
        ret = hal_kernel_p2p_put_pages(s->pages);
        if (ret) {
            /* The vendor may still own our callback: retain its storage. */
            atomic_set(&s->dev->fatal, 1);
            s->state = QDMA_NPU_ERROR;
            qdma_peer_fail(&s->ring, -EIO);
            return ret < 0 ? ret : -EIO;
        }
        s->pages = NULL;
    }
    kvfree(s->ring.dma);
    kvfree(s->ring.cpu_sg);
    s->ring.cpu_sg = NULL;
    kvfree(s->ring.lease.packets);
    s->ring.dma = NULL;
    s->ring.lease.packets = NULL;
    s->ring.capacity = 0;
    memset(&s->layout, 0, sizeof(s->layout));
    mutex_lock(&npu_range_lock);
    if (s->range_claimed) {
        list_del(&s->range_node);
        s->range_claimed = false;
        s->va = s->length = 0;
    }
    mutex_unlock(&npu_range_lock);
    return 0;
}

static int npu_prepare_ring(struct qdma_npu_session* s, const struct qdma_npu_bind* b)
{
    u64 end;
    int ret;
    if (!b->length || b->length > QDMA_NPU_MAX_BYTES || !b->npu_va || b->stride < 4096 || b->stride > 65536 ||
        !is_power_of_2(b->stride) || (b->npu_va & (PAGE_SIZE - 1)) || (b->length & (b->stride - 1)) ||
        check_add_overflow(b->npu_va, b->length, &end)) {
        return -EINVAL;
    }
    s->ring.stride = b->stride;
    s->ring.dma_device = &s->dev->pdev->dev;
    s->ring.cpu_pages = false;
    s->ring.capacity = b->length / b->stride;
    if (s->layout.kind) {
        ret = QdmaLayoutValidate(&s->layout, b->stride, b->length);
        if (ret) {
            return ret;
        }
        s->ring.capacity = s->layout.chunk_count * s->layout.packet_count;
    }
    if (s->ring.capacity < 2) {
        return -EINVAL;
    }
    s->ring.dma = kvcalloc(s->ring.capacity, sizeof(*s->ring.dma), GFP_KERNEL);
    s->ring.lease.packets = kvcalloc(s->ring.capacity, sizeof(*s->ring.lease.packets), GFP_KERNEL);
    if (!s->ring.dma || !s->ring.lease.packets) {
        return -ENOMEM;
    }
    return 0;
}

static int npu_get_pages(struct qdma_npu_session* s, const struct qdma_npu_bind* b, u64* page_size, u64* page_count)
{
    int ret;

#ifdef QDMA_BROKER_ENABLED
    if (s->registered_pool) {
        *page_size = s->registered_view.page_size;
        *page_count = s->registered_view.page_count;
        s->ring.cpu_pages = s->registered_view.memory_type == DB_DMA_CPU;
        return 0;
    }
#endif
    ret = hal_kernel_p2p_get_pages(b->npu_va, b->length, npu_invalidated, s, &s->pages);
    if (ret) {
        return ret < 0 ? ret : -EIO;
    }
    if (!s->pages || !s->pages->pages_info) {
        return -EINVAL;
    }
    *page_size = s->pages->page_size;
    *page_count = s->pages->page_num;
    return 0;
}

static int npu_prepare_page_mapping(struct qdma_npu_session* s, const struct qdma_npu_bind* b, u64 page_size,
                                    u64 page_count)
{
    if (!page_count || !is_power_of_2(page_size) ||
        (!s->ring.cpu_pages && (page_size < b->stride || page_size % b->stride)) || (b->npu_va & (page_size - 1)) ||
        (b->length & (page_size - 1)) || b->length / page_size > page_count) {
        return -EINVAL;
    }
#ifdef QDMA_BROKER_ENABLED
    if (s->ring.cpu_pages) {
        if (page_size != PAGE_SIZE) {
            return -EINVAL;
        }
        s->ring.cpu_sg = kvcalloc(s->ring.capacity, sizeof(*s->ring.cpu_sg), GFP_KERNEL);
        if (!s->ring.cpu_sg) {
            return -ENOMEM;
        }
    }
#endif
    return 0;
}

#ifdef QDMA_BROKER_ENABLED
static int npu_map_cpu_slot(struct qdma_npu_session* s, u32 i, u32 stride, u64 pg, u64 in_page, u64 page_count)
{
    u32 pages = DIV_ROUND_UP(in_page + stride, PAGE_SIZE);
    int ret;

    if (pg + pages > page_count) {
        return -EINVAL;
    }
    ret = qdma_dma_map_cpu_span(&s->ring, i, (struct page**)&s->registered_view.cpu_pages[pg], pages, in_page);
    if (ret) {
        return ret;
    }
    s->mapped++;
    if (s->ring.dma[i] & (s->layout.kind ? 127 : stride - 1)) {
        dev_err(&s->dev->pdev->dev, "Broker DDR slot %u: DMA address not aligned to %u\n", i, stride);
        return -EOPNOTSUPP;
    }
    return 0;
}

static int npu_check_hbm_span(struct qdma_npu_session* s, u32 i, u64 pg, u64 last, u64 pa, u64 page_size,
                              u64 page_count)
{
    u64 j;

    if (last >= page_count) {
        return -EINVAL;
    }
    for (j = pg + 1; j <= last; ++j) {
        u64 next = s->registered_view.physical_pages[j];

        if (next != pa + (j - pg) * page_size) {
            dev_err(&s->dev->pdev->dev, "NCHW chunk %u packet %u crosses disjoint HBM pages\n",
                    i / s->layout.packet_count, i % s->layout.packet_count);
            return -EOPNOTSUPP;
        }
    }
    return 0;
}
#endif

static int npu_map_slot(struct qdma_npu_session* s, u32 i, u32 stride, u64 offset, u64 in_page, u64 page_size,
                        u64 page_count)
{
    u64 pg = div_u64(offset, page_size);
    u64 pa, phys, phys_end;
    int ret;

#ifdef QDMA_BROKER_ENABLED
    if (s->ring.cpu_pages) {
        return npu_map_cpu_slot(s, i, stride, pg, in_page, page_count);
    }
    pa = s->registered_pool ? s->registered_view.physical_pages[pg] : s->pages->pages_info[pg].pa;
    if (s->layout.kind) {
        ret = npu_check_hbm_span(s, i, pg, div_u64(offset + stride - 1, page_size), pa, page_size, page_count);
        if (ret) {
            return ret;
        }
    }
#else
    pa = s->pages->pages_info[pg].pa;
#endif
    if (check_add_overflow(pa, in_page, &phys) || !phys || check_add_overflow(phys, (u64)stride, &phys_end) ||
        (phys & (s->layout.kind ? 127 : stride - 1))) {
        return -EINVAL;
    }
    ret = qdma_dma_map(&s->ring, i, NULL, pa, in_page);
    if (ret) {
        return ret;
    }
    s->mapped++; /* DMA address zero is valid; count successful mappings. */
    return (s->ring.dma[i] & (s->layout.kind ? 127 : stride - 1)) ? -EINVAL : 0;
}

static int npu_pin(struct qdma_npu_session* s, struct qdma_npu_bind* b)
{
    u64 page_size, page_count;
    u32 i, cross_page_spans = 0;
    int ret;

    ret = npu_prepare_ring(s, b);
    if (ret) {
        return ret;
    }
    ret = npu_get_pages(s, b, &page_size, &page_count);
    if (ret) {
        return ret;
    }
    ret = npu_prepare_page_mapping(s, b, page_size, page_count);
    if (ret) {
        return ret;
    }
    for (i = 0; i < s->ring.capacity; i++) {
        u64 offset = s->layout.kind ? QdmaLayoutOffset(&s->layout, i) : (u64)i * b->stride;
        u64 in_page = offset % page_size;

        if (in_page + b->stride > page_size) {
            cross_page_spans++;
        }
        ret = npu_map_slot(s, i, b->stride, offset, in_page, page_size, page_count);
        if (ret) {
            return ret;
        }
    }
    if (s->layout.kind) {
        dev_info(&s->dev->pdev->dev, "NCHW_MAP qid=%u memory=%s page_size=%llu spans=%u cross_page_spans=%u\n", b->qid,
                 s->ring.cpu_pages ? "DDR" : "HBM", page_size, s->mapped, cross_page_spans);
    }
    return atomic_read(&s->dev->fatal) ? -EPIPE : 0;
}

static int npu_check_bind(struct qdma_npu_session* s, const struct qdma_npu_bind* b, char* msg, size_t msg_size)
{
    struct qdma_dev_conf dev_conf;
    struct xlnx_pci_dev* x = s->dev->xpdev;
    int ret;
    if (s->state != QDMA_NPU_EMPTY) {
        return -EBUSY;
    }
    if (b->version != QDMA_NPU_ABI || b->cookie || memchr_inv(b->reserved, 0, sizeof(b->reserved)) || b->qid > 4 ||
        b->ring_index > 15 || b->buffer_index > 15 || b->completion_index > 15) {
        return -EINVAL;
    }
    /* raw3 r0.10 Profile 5 advertises a 16 KiB C2H descriptor contract
     * (capability 0xF18). Generic QDMA/HAL
     * stride validation alone also
     * accepts 4/8 KiB, but those configurations cannot be used with this
     * image
     * transmitter. Reject before reserving a queue or pinning HBM.
     */
    ret = qdma_device_get_config(x->dev_hndl, &dev_conf, NULL, 0);
    if (ret) {
        return ret;
    }
    if (dev_conf.sensorhub_raw3 && b->qid < 3 && b->stride != 16384) {
        return -EOPNOTSUPP;
    }
    ret = xpdev_queue_validate_range(x, b->qid, 1, msg, msg_size);
    if (ret) {
        return ret;
    }
    if (!b->length || b->length > QDMA_NPU_MAX_BYTES || b->npu_va > U64_MAX - b->length) {
        return -EINVAL;
    }
    return 0;
}

static int npu_reserve_queue(struct qdma_npu_session* s, const struct qdma_npu_bind* b, char* msg, size_t msg_size)
{
    struct qdma_queue_conf conf = {0};

    /* Reserve before pinning. Existing host/NPU queues return an error. */
    conf.qidx = b->qid;
    conf.st = 1;
    conf.q_type = Q_C2H;
    conf.irq_en = conf.cmpl_en_intr = conf.cmpl_stat_en = 1;
    conf.pfetch_en = 1;
    conf.fetch_credit = 1;
    conf.cmpl_trig_mode = TRIG_MODE_ANY;
    conf.cmpl_desc_sz = 1; /* 16-byte completion, no UDD-only packets */
    conf.desc_rng_sz_idx = b->ring_index;
    conf.cmpl_rng_sz_idx = b->completion_index;
    conf.c2h_buf_sz_idx = b->buffer_index;
    return qdma_queue_add(s->dev->xpdev->dev_hndl, &conf, &s->qhndl, msg, msg_size);
}

static void RollbackNpuBinding(struct qdma_npu_session* s, unsigned long devHandle, char* msg, size_t msgSize)
{
    npu_unmap(s);
    if (!qdma_queue_remove(devHandle, s->qhndl, msg, msgSize)) {
        s->queue_added = false;
        s->descq = NULL;
    } else {
        s->state = QDMA_NPU_ERROR; /* close retries reservation cleanup */
    }
}

static int npu_bind(struct qdma_npu_session* s, struct qdma_npu_bind* b)
{
    struct xlnx_pci_dev* x = s->dev->xpdev;
    char msg[128];
    int ret;

    ret = npu_check_bind(s, b, msg, sizeof(msg));
    if (ret) {
        return ret;
    }
    ret = npu_reserve_queue(s, b, msg, sizeof(msg));
    if (ret) {
        return ret;
    }
    s->queue_added = true;
    s->descq = qdma_device_get_descq_by_id((void*)x->dev_hndl, s->qhndl, NULL, 0, 1);
    if (!s->descq) {
        ret = -ENODEV;
        goto fail;
    }
    s->ring.error = 0;
    s->ring.dropped_frames = s->ring.pending_drop_packets = 0;
    s->ring.stopped = false;
    ret = npu_claim_range(s, b->npu_va, b->length);
    if (ret) {
        goto fail;
    }
    ret = npu_pin(s, b);
    if (ret) {
        goto fail;
    }
    s->cookie = atomic64_inc_return(&next_cookie);
    if (!s->cookie) {
        ret = -EOVERFLOW;
        goto fail;
    }
    s->descq->peer = &s->ring;
    s->va = b->npu_va;
    s->length = b->length;
    s->state = QDMA_NPU_BOUND;
    b->cookie = s->cookie;
    return 0;
fail:
    RollbackNpuBinding(s, x->dev_hndl, msg, sizeof(msg));
    return ret;
}

/* Stop is terminal for this binding: no restart can reset outstanding tokens.
 * Context invalidation must succeed before normal teardown can release HBM.
 */
static int npu_stop(struct qdma_npu_session* s)
{
    unsigned long flags;
    char msg[128];
    int ret = 0;
    /* Worker never takes the device mutex. Join before queue/context teardown. */
    if (s->poll_task) {
        kthread_stop(s->poll_task);
        s->poll_task = NULL;
    }
    if (!s->queue_added) {
        return 0;
    }
    if (!s->started && s->descq && s->descq->desc) {
        atomic_set(&s->dev->fatal, 1);
        s->dev->unsafe = true;
        qdma_peer_fail(&s->ring, -EUCLEAN);
        return -EUCLEAN; /* failed start with unconfirmed HW invalidation */
    }
    if (s->started) {
        ret = qdma_queue_stop(s->dev->xpdev->dev_hndl, s->qhndl, msg, sizeof(msg));
        if (ret) {
            atomic_set(&s->dev->fatal, 1);
            s->dev->unsafe = true;
            qdma_peer_fail(&s->ring, ret);
            return ret;
        }
        s->started = false;
    }
    spin_lock_irqsave(&s->ring.lock, flags);
    s->ring.stopped = true;
    spin_unlock_irqrestore(&s->ring.lock, flags);
    s->state = QDMA_NPU_STOPPED;
    wake_up_interruptible(&s->ring.waitq);
    wake_up_interruptible(&s->dev->waitq);
    return 0;
}

static void ResetDetachedNpuState(struct qdma_npu_session* s)
{
    memset(&s->ring.lease, 0, sizeof(s->ring.lease));
    s->cookie = 0;
    s->va = s->length = 0;
    s->state = QDMA_NPU_EMPTY;
    memset(&s->frame, 0, sizeof(s->frame));
    s->irq_base = s->ready_frames = 0;
    s->irq_seen = s->delivered_frames = s->last_delivered = 0;
    s->ring.dropped_frames = s->ring.pending_drop_packets = 0;
    wake_up_interruptible(&s->ring.waitq);
    wake_up_interruptible(&s->dev->waitq);
}

static int npu_detach(struct qdma_npu_session* s, bool force)
{
    char msg[128];
    unsigned long flags;
    u64 application_packets;
    int ret;
    if (!s->queue_added && !s->pages && !s->ring.dma) {
        return 0;
    }
    if (s->dev->dead && (!s->dev->quiesced || s->dev->unsafe)) {
        return -EBUSY;
    }
    /* READY packets may be discarded, but never an application-held lease. */
    spin_lock_irqsave(&s->ring.lock, flags);
    application_packets = s->ring.lease.dequeued - s->ring.lease.released - s->ring.pending_drop_packets;
    spin_unlock_irqrestore(&s->ring.lock, flags);
    if (!force && application_packets) {
        return -EBUSY;
    }
    ret = npu_stop(s);
    if (ret) {
        return ret; /* retain mappings: no unsafe best-effort free */
    }
#ifdef QDMA_BROKER_ENABLED
    qdma_broker_detach(&s->ring);
#endif
    if (s->queue_added) {
        if (!s->descq) {
            return -ENODEV;
        }
        s->descq->peer = NULL; /* clear before QID becomes reusable */
        ret = qdma_queue_remove(s->dev->xpdev->dev_hndl, s->qhndl, msg, sizeof(msg));
        if (ret) {
            s->descq->peer = &s->ring;
            return ret;
        }
        s->queue_added = false;
        s->descq = NULL;
    }
    ret = npu_unmap(s);
    if (ret) {
        return ret;
    }
    ResetDetachedNpuState(s);
    return 0;
}

static bool npu_ready(struct qdma_npu_session* s)
{
    u32 n = READ_ONCE(s->frame.packet_count);
    u64 produced = READ_ONCE(s->ring.lease.produced);
    u64 dequeued = READ_ONCE(s->ring.lease.dequeued);
    bool ready = n ? (produced - dequeued >= n && dequeued / n < READ_ONCE(s->ready_frames)) : produced != dequeued;
    return ready || READ_ONCE(s->ring.error) || READ_ONCE(s->ring.stopped) || READ_ONCE(s->dev->dead) ||
           atomic_read(&s->dev->fatal);
}

static long WaitForNpuData(struct qdma_npu_session* s, u64 cookie, long remaining)
{
    long result =
        wait_event_interruptible_timeout(s->dev->waitq, npu_ready(s) || READ_ONCE(s->cookie) != cookie, remaining);
    return result ? result : -ETIMEDOUT;
}

static int npu_check_dequeue(struct qdma_npu_session* s, u64 cookie, bool frame)
{
    if (!frame && s->frame.packet_count) {
        return -EOPNOTSUPP;
    }
    if (s->dev->dead) {
        return -ENODEV;
    }
    if (atomic_read(&s->dev->fatal)) {
        return -EPIPE;
    }
    if (frame && !s->frame.packet_count) {
        return -EOPNOTSUPP;
    }
    if (s->state != QDMA_NPU_RUNNING && s->state != QDMA_NPU_STOPPED) {
        return -ESHUTDOWN;
    }
    if (cookie && cookie != s->cookie) {
        return -ESTALE;
    }
    return 0;
}

static int npu_deliver_packet(struct qdma_npu_session* s, void __user* arg, const struct nq_packet* pkt, u64 cookie)
{
    struct qdma_npu_packet out;
    unsigned long flags;
    u64 offsets[2];
    u32 lengths[2];
    int ret;

    memset(&out, 0, sizeof(out));
    out.cookie = cookie;
    out.sequence = pkt->sequence;
    out.first_descriptor = pkt->first;
    out.descriptor_count = pkt->count;
    nq_spans(&s->ring.lease, pkt, offsets, lengths);
    out.offset[0] = offsets[0];
    out.offset[1] = offsets[1];
    out.length[0] = lengths[0];
    out.length[1] = lengths[1];
    /* Device mutex prevents another dequeue/release during copy. */
    if (copy_to_user(arg, &out, sizeof(out))) {
        return -EFAULT;
    }
    spin_lock_irqsave(&s->ring.lock, flags);
    ret = s->ring.error;
    if (!ret && atomic_read(&s->dev->fatal)) {
        ret = -EPIPE;
    }
    if (!ret) {
        nq_dequeue_commit(&s->ring.lease);
    }
    spin_unlock_irqrestore(&s->ring.lock, flags);
    return ret;
}

static int npu_peek_packet(struct qdma_npu_session* s, struct nq_packet* pkt, bool* present)
{
    struct nq_packet* p;
    unsigned long flags;
    int ret;

    spin_lock_irqsave(&s->ring.lock, flags);
    ret = s->ring.error;
    p = ret ? NULL : nq_peek(&s->ring.lease);
    if (p) {
        *pkt = *p;
    }
    spin_unlock_irqrestore(&s->ring.lock, flags);
    *present = p != NULL;
    return ret;
}

static long npu_dequeue(struct qdma_npu_session* s, void __user* arg)
{
    struct qdma_npu_packet out;
    struct nq_packet pkt;
    u64 cookie = 0;
    long remaining, ret;
    bool present;

    if (copy_from_user(&out, arg, sizeof(out))) {
        return -EFAULT;
    }
    if (out.timeout_ms > 60000 || memchr_inv(out.reserved, 0, sizeof(out.reserved))) {
        return -EINVAL;
    }
    remaining = msecs_to_jiffies(out.timeout_ms);
    for (;;) {
        mutex_lock(&s->dev->lock);
        ret = npu_check_dequeue(s, cookie, false);
        if (ret) {
            goto unlock;
        }
        cookie = s->cookie;
        ret = npu_peek_packet(s, &pkt, &present);
        if (ret) {
            goto unlock;
        }
        if (present) {
            ret = npu_deliver_packet(s, arg, &pkt, cookie);
            goto unlock;
        }
        if (s->ring.stopped) {
            ret = -ESHUTDOWN;
            goto unlock;
        }
        if (!remaining) {
            ret = -EAGAIN;
            goto unlock;
        }
        mutex_unlock(&s->dev->lock);
        remaining = WaitForNpuData(s, cookie, remaining);
        if (remaining < 0) {
            return remaining;
        }
    }
unlock:
    mutex_unlock(&s->dev->lock);
    return ret;
}

/* Caller holds frame_lock; optionally dev->lock. IRQ wakes the worker, while
 * dequeue also refreshes the completion snapshot so a delayed worker cannot
 * hand out an old READY frame. No image payload is copied or moved.
 */
static int npu_latest_refresh(struct qdma_npu_session* s)
{
    unsigned long flags;
    u64 now, ready;
    int ret;
    if (s->state == QDMA_NPU_RUNNING) {
        now = sensorhub_qdma_event_count(s->dev->xpdev->sensorhub_event, s->descq->conf.qidx);
        if (now < s->irq_base) {
            return -EOVERFLOW;
        }
        if (now == s->irq_base) {
            return 0; /* no notification since START */
        }
        /* Budget zero drains the producer-index snapshot, not an unbounded loop. */
        ret = qdma_descq_service_cmpl_update(s->descq, 0, true);
        if (ret && ret != -ENODATA) {
            return ret;
        }
        spin_lock_irqsave(&s->ring.lock, flags);
        s->ready_frames = s->ring.lease.produced / s->frame.packet_count;
        s->irq_seen = now;
        spin_unlock_irqrestore(&s->ring.lock, flags);
    }
    ready = s->ready_frames;
    ret = qdma_peer_keep_latest(s->descq, &s->frame, ready);
    wake_up_interruptible(&s->dev->waitq);
    return ret;
}

static int npu_deliver_frame(struct qdma_npu_session* s, void __user* arg, struct qdma_npu_frame* out, u64 cookie)
{
    unsigned long flags;
    int ret;

    out->cookie = cookie;
    out->flags = s->frame.flags;
    out->irq_sequence = (s->frame.flags & QDMA_NPU_FRAME_LATEST) ? s->irq_seen : s->irq_base + out->sequence;
    if (copy_to_user(arg, out, sizeof(*out))) {
        return -EFAULT;
    }
    spin_lock_irqsave(&s->ring.lock, flags);
    ret = s->ring.error;
    if (!ret && atomic_read(&s->dev->fatal)) {
        ret = -EPIPE;
    }
    if (!ret) {
        nq_frame_dequeue_commit(&s->ring.lease, s->frame.packet_count);
        s->delivered_frames++;
        s->last_delivered = out->sequence;
    }
    spin_unlock_irqrestore(&s->ring.lock, flags);
    return ret;
}

static int npu_try_frame(struct qdma_npu_session* s, void __user* arg, struct qdma_npu_frame* out, u64 cookie,
                         bool* waitable)
{
    unsigned long flags;
    int ret;

    *waitable = false;
    if (s->frame.flags & QDMA_NPU_FRAME_LATEST) {
        ret = npu_latest_refresh(s);
        if (ret) {
            qdma_peer_fail(&s->ring, ret);
            return ret;
        }
    }
    memset(out, 0, sizeof(*out));
    spin_lock_irqsave(&s->ring.lock, flags);
    ret = s->ring.error ? s->ring.error : nq_frame_peek(&s->ring.lease, &s->frame, s->ready_frames, out);
    spin_unlock_irqrestore(&s->ring.lock, flags);
    if (ret == -EPROTO) {
        qdma_peer_fail(&s->ring, ret); /* no sliding-window resync */
    }
    if (!ret) {
        return npu_deliver_frame(s, arg, out, cookie);
    }
    *waitable = ret == -EAGAIN;
    return ret;
}

static long npu_frame_dequeue(struct qdma_npu_session* s, void __user* arg)
{
    struct qdma_npu_frame* out;
    u64 cookie = 0;
    long remaining, ret;
    bool waitable;

    out = memdup_user(arg, sizeof(*out));
    if (IS_ERR(out)) {
        return PTR_ERR(out);
    }
    if (out->timeout_ms > 60000 || out->flags || memchr_inv(out->reserved, 0, sizeof(out->reserved))) {
        ret = -EINVAL;
        goto done;
    }
    remaining = msecs_to_jiffies(out->timeout_ms);
    for (;;) {
        mutex_lock(&s->dev->lock);
        mutex_lock(&s->frame_lock);
        ret = npu_check_dequeue(s, cookie, true);
        if (ret) {
            goto unlock;
        }
        cookie = s->cookie;
        ret = npu_try_frame(s, arg, out, cookie, &waitable);
        if (!waitable) {
            goto unlock;
        }
        if (s->ring.stopped) {
            ret = -ESHUTDOWN;
            goto unlock;
        }
        if (!remaining) {
            goto unlock;
        }
        mutex_unlock(&s->frame_lock);
        mutex_unlock(&s->dev->lock);
        remaining = WaitForNpuData(s, cookie, remaining);
        if (remaining < 0) {
            ret = remaining;
            goto done;
        }
    }
unlock:
    mutex_unlock(&s->frame_lock);
    mutex_unlock(&s->dev->lock);
done:
    kfree(out);
    return ret;
}

#ifdef QDMA_BROKER_ENABLED
/* Prepare both waitqueues BEFORE checking counters: IRQ/free notifications
 * between servicing completions and sleeping must never be lost.
 */
static const char* npu_broker_wait(struct qdma_npu_session* s, u64 irq, u64 available, unsigned int timeout_ms)
{
    struct sensorhub_qdma_event_ctx* events = s->dev->xpdev->sensorhub_event;
    wait_queue_head_t* irqq = sensorhub_qdma_event_waitqueue(events);
    wait_queue_head_t* poolq = qdma_broker_available_waitqueue(&s->ring);
    DEFINE_WAIT(irq_wait);
    DEFINE_WAIT(pool_wait);
    long remaining = msecs_to_jiffies(timeout_ms);
    const char* reason;
    for (;;) {
        prepare_to_wait(irqq, &irq_wait, TASK_INTERRUPTIBLE);
        prepare_to_wait(poolq, &pool_wait, TASK_INTERRUPTIBLE);
        if (kthread_should_stop() || sensorhub_qdma_event_removed(events) || atomic_read(&s->dev->fatal) ||
            READ_ONCE(s->ring.error)) {
            reason = "stop";
            break;
        }
        if (sensorhub_qdma_event_count(events, s->descq->conf.qidx) != irq) {
            reason = "irq";
            break;
        }
        if (qdma_broker_available_sequence(&s->ring) != available) {
            reason = "pool";
            break;
        }
        if (!remaining) {
            reason = timeout_ms < 100 ? "retry" : "watchdog";
            break;
        }
        remaining = schedule_timeout(remaining);
    }
    finish_wait(poolq, &pool_wait);
    finish_wait(irqq, &irq_wait);
    return reason;
}
#endif

#ifdef QDMA_BROKER_ENABLED
struct npu_broker_poll {
    const char* reason;
    u64 loops, irq_wakes, pool_wakes, retries, watchdogs;
};

static bool npu_wait_broker_completion(struct qdma_npu_session* s, struct npu_broker_poll* poll,
                                       unsigned long* retry_until, u64 irq, u64 available)
{
    /* The last completion may become visible after the IRQ. */
    if (!qdma_broker_partial_frame(&s->ring) && s->ring.lease.produced / s->frame.packet_count > s->ready_frames) {
        s->ready_frames = s->ring.lease.produced / s->frame.packet_count;
        *retry_until = 0;
    }
    poll->reason = npu_broker_wait(s, irq, available, time_before(jiffies, *retry_until) ? 1 : 100);
    if (!strcmp(poll->reason, "stop")) {
        return false;
    }
    if (!strcmp(poll->reason, "irq")) {
        poll->irq_wakes++;
    } else if (!strcmp(poll->reason, "pool")) {
        poll->pool_wakes++;
    } else if (!strcmp(poll->reason, "retry")) {
        poll->retries++;
    } else {
        poll->watchdogs++;
    }
    return true;
}

static int npu_poll_broker(struct qdma_npu_session* s, struct sensorhub_qdma_event_ctx* events, u32 qid,
                           struct npu_broker_poll* poll, unsigned long* retry_until, bool* keep_polling)
{
    struct sensorhub_qdma_irq_timestamp_v1 latest;
    struct qdma_broker_wake wake;
    u64 irq = sensorhub_qdma_event_count(events, qid);
    u64 available = qdma_broker_available_sequence(&s->ring);
    bool irq_mode = s->frame.flags & QDMA_NPU_FRAME_IRQ_NOTIFY;
    int ret;

    wake.worker_tai_ns = ktime_get_clocktai_ns();
    wake.worker_raw_ns = ktime_get_raw_ns();
    sensorhub_qdma_event_latest_raw(events, qid, &latest, &wake.irq_raw_ns);
    wake.irq_sequence = latest.irq_sequence;
    wake.irq_tai_ns = latest.irq_tai_ns;
    wake.reason = irq_mode ? poll->reason : "poll";
    if (irq != s->irq_seen) {
        *retry_until = jiffies + msecs_to_jiffies(5);
    }
    s->irq_seen = irq;
    poll->loops++;
    ret = qdma_descq_service_cmpl_update(s->descq, 0, true);
    if (ret && ret != -ENODATA) {
        return ret;
    }
    ret = qdma_broker_service(s->descq, &wake);
    if (ret) {
        return ret;
    }
    if (!irq_mode) {
        usleep_range(500, 1000);
    } else {
        *keep_polling = npu_wait_broker_completion(s, poll, retry_until, irq, available);
    }
    return 0;
}
#endif

static int npu_poll_latest(struct qdma_npu_session* s, struct sensorhub_qdma_event_ctx* events, u32 qid,
                           unsigned long* retry_until)
{
    u64 seen, before;
    unsigned int timeout_ms;
    int ret;

    mutex_lock(&s->frame_lock);
    before = s->irq_seen;
    ret = npu_latest_refresh(s);
    seen = s->irq_seen;
    mutex_unlock(&s->frame_lock);
    if (ret) {
        return ret;
    }
    if (seen != before) {
        *retry_until = jiffies + msecs_to_jiffies(5);
    }
    /* The watchdog covers missed wakeups or delayed completion visibility. */
    timeout_ms = time_before(jiffies, *retry_until) ? 1 : 100;
    return sensorhub_qdma_event_wait(events, qid, seen, timeout_ms);
}

static int npu_poll_legacy(struct qdma_npu_session* s, struct sensorhub_qdma_event_ctx* events, u32 qid)
{
    int ret;

    if (s->frame.packet_count) {
        u64 now = sensorhub_qdma_event_count(events, qid);
        unsigned long flags;
        bool pending;

        if (now < s->irq_base) {
            return -EOVERFLOW;
        }
        spin_lock_irqsave(&s->ring.lock, flags);
        s->ready_frames = now - s->irq_base;
        s->irq_seen = now;
        pending = s->ready_frames > s->ring.lease.produced / s->frame.packet_count;
        spin_unlock_irqrestore(&s->ring.lock, flags);
        wake_up_interruptible(&s->dev->waitq);
        if (!pending) {
            return sensorhub_qdma_event_wait(events, qid, now, 100);
        }
    }
    ret = qdma_descq_service_cmpl_update(s->descq, 256, true);
    if (ret && ret != -ENODATA) {
        return ret;
    }
    usleep_range(50, 100);
    return 0;
}

static int npu_poll_completions(void* arg)
{
    struct qdma_npu_session* s = arg;
    struct sensorhub_qdma_event_ctx* events = s->dev->xpdev->sensorhub_event;
    u32 qid = s->descq->conf.qidx;
    unsigned long retry_until = 0;
    bool keep_polling = true;
#ifdef QDMA_BROKER_ENABLED
    struct npu_broker_poll poll = {.reason = "start"};
#endif

    while (keep_polling && !kthread_should_stop()) {
        int ret;

        if (atomic_read(&s->dev->fatal) || READ_ONCE(s->ring.error)) {
            break;
        }
#ifdef QDMA_BROKER_ENABLED
        if (s->ring.broker) {
            ret = npu_poll_broker(s, events, qid, &poll, &retry_until, &keep_polling);
        } else
#endif
            if (s->frame.flags & QDMA_NPU_FRAME_LATEST) {
            ret = npu_poll_latest(s, events, qid, &retry_until);
        } else {
            ret = npu_poll_legacy(s, events, qid);
        }
        if (ret) {
            qdma_peer_fail(&s->ring, ret);
            break;
        }
    }
#ifdef QDMA_BROKER_ENABLED
    if (s->ring.broker) {
        pr_info(
            "QDMA_BROKER_WAKE_STATS q=%u mode=%s loops=%llu irq=%llu pool=%llu retry=%llu watchdog=%llu frames=%llu\n",
            qid, (s->frame.flags & QDMA_NPU_FRAME_IRQ_NOTIFY) ? "irq_notify" : "completion", poll.loops, poll.irq_wakes,
            poll.pool_wakes, poll.retries, poll.watchdogs, s->ring.lease.produced / s->frame.packet_count);
    }
#endif
    return 0;
}

#ifdef QDMA_BROKER_ENABLED
static int npu_read_pool_config(void __user* up, bool layout, struct qdma_npu_pool_bind* config,
                                struct qdma_npu_pool_layout_bind* modern)
{
    int ret;

    if (layout) {
        if (copy_from_user(modern, up, sizeof(*modern))) {
            return -EFAULT;
        }
        *config = modern->pool;
        ret = QdmaLayoutValidate(&modern->layout, config->stride, QDMA_NPU_MAX_BYTES);
        if (ret) {
            return ret;
        }
    } else if (copy_from_user(config, up, sizeof(*config))) {
        return -EFAULT;
    }
    if (config->version != QDMA_NPU_ABI || config->reserved || config->cookie || config->bytes) {
        return -EINVAL;
    }
    return 0;
}

static void InitializePoolBinding(const struct qdma_npu_session* s, const struct qdma_npu_pool_bind* config,
                                  struct qdma_npu_bind* b)
{
    memset(b, 0, sizeof(*b));
    b->version = config->version;
    b->qid = config->qid;
    b->npu_va = s->registered_view.owner_va;
    b->length = s->registered_view.bytes;
    b->stride = config->stride;
    b->ring_index = config->ring_index;
    b->buffer_index = config->buffer_index;
    b->completion_index = config->completion_index;
}

static int npu_bind_pool(struct qdma_npu_session* s, void __user* up, bool layout)
{
    struct qdma_npu_pool_bind config;
    struct qdma_npu_pool_layout_bind modern;
    struct db_pool* pool;
    struct qdma_npu_bind b;
    int ret;

    if (!capable(CAP_SYS_RAWIO)) {
        return -EPERM;
    }
    if (s->state != QDMA_NPU_EMPTY || s->registered_pool) {
        return -EBUSY;
    }
    ret = npu_read_pool_config(up, layout, &config, &modern);
    if (ret) {
        return ret;
    }
    pool = db_dma_acquire(config.pool_id, &s->registered_view, npu_invalidated, s);
    if (IS_ERR(pool)) {
        return PTR_ERR(pool);
    }
    s->registered_pool = pool;
    s->registered_pool_id = config.pool_id;
    if (layout) {
        s->layout = modern.layout;
    }
    InitializePoolBinding(s, &config, &b);
    ret = npu_bind(s, &b);
    if (ret) {
        if (s->state == QDMA_NPU_EMPTY) {
            npu_unmap(s);
        }
        return ret;
    }
    config.cookie = b.cookie;
    config.bytes = b.length;
    if (layout) {
        modern.pool = config;
    }
    if (layout ? copy_to_user(up, &modern, sizeof(modern)) : copy_to_user(up, &config, sizeof(config))) {
        npu_detach(s, true);
        return -EFAULT;
    }
    return 0;
}

static int npu_configure_broker(struct qdma_npu_session* s, void __user* up)
{
    struct qdma_npu_broker_config config;

    if (s->state != QDMA_NPU_BOUND || !s->frame.packet_count) {
        return -EINVAL;
    }
    if (copy_from_user(&config, up, sizeof(config))) {
        return -EFAULT;
    }
    if (config.reserved) {
        return -EINVAL;
    }
    if (s->registered_pool && config.pool_id != s->registered_pool_id) {
        return -EPERM;
    }
    return qdma_broker_attach(&s->ring, config.pool_id, s->va, s->length, &s->frame, &s->layout);
}
#endif

static int npu_query_frame(struct qdma_npu_session* s, void __user* up)
{
    struct qdma_npu_frame_status fs = {0};
    unsigned long flags;

    spin_lock_irqsave(&s->ring.lock, flags);
    fs.flags = s->frame.flags;
    fs.packet_count = s->frame.packet_count;
    if (fs.packet_count) {
        fs.completed_frames = s->ring.lease.produced / fs.packet_count;
    }
    fs.delivered_frames = s->delivered_frames;
    fs.last_delivered = s->last_delivered;
    fs.dropped_frames = s->ring.dropped_frames;
    fs.irq_count = s->irq_seen - s->irq_base;
    fs.pending_drop_packets = s->ring.pending_drop_packets;
    fs.held_packets = s->ring.lease.dequeued - s->ring.lease.released - fs.pending_drop_packets;
    spin_unlock_irqrestore(&s->ring.lock, flags);
    return copy_to_user(up, &fs, sizeof(fs)) ? -EFAULT : 0;
}

static bool npu_has_frame_events(struct qdma_npu_session* s)
{
    return s->descq->xdev->conf.sensorhub_raw3 && s->descq->conf.qidx < 3 && s->dev->xpdev->sensorhub_event;
}

static bool npu_supports_frame_mode(struct qdma_npu_session* s, u32 flags)
{
#ifdef QDMA_BROKER_ENABLED
    if (s->registered_pool) {
        return flags == QDMA_NPU_FRAME_COMPLETION || npu_has_frame_events(s);
    }
#endif
    if (flags == QDMA_NPU_FRAME_IRQ_NOTIFY || !npu_has_frame_events(s)) {
        return false;
    }
    return flags != QDMA_NPU_FRAME_COMPLETION || s->ring.broker;
}

static int npu_configure_frame(struct qdma_npu_session* s, void __user* up)
{
    struct qdma_npu_frame_config config;
    int ret;

    if (s->state != QDMA_NPU_BOUND) {
        return -EBUSY;
    }
    if (copy_from_user(&config, up, sizeof(config))) {
        return -EFAULT;
    }
    /* Standalone IRQ_NOTIFY needs the Broker pool, not legacy IRQ counting. */
    if (!npu_supports_frame_mode(s, config.flags)) {
        return -EOPNOTSUPP;
    }
    ret = nq_frame_validate(&config, s->ring.stride, s->ring.capacity);
    if (!ret) {
        s->frame = config;
    }
    return ret;
}

static int npu_bind_user(struct qdma_npu_session* s, void __user* up)
{
    struct qdma_npu_bind b;
    int ret;

    if (!capable(CAP_SYS_RAWIO)) {
        return -EPERM;
    }
    if (copy_from_user(&b, up, sizeof(b))) {
        return -EFAULT;
    }
    ret = npu_bind(s, &b);
    if (!ret && copy_to_user(up, &b, sizeof(b))) {
        npu_detach(s, true); /* no DMA was started */
        ret = -EFAULT;
    }
    return ret;
}

static int npu_start(struct qdma_npu_session* s)
{
    struct qdma_npu_device* d = s->dev;
    char msg[128];
    int ret;

    if (s->state != QDMA_NPU_BOUND) {
        return -EINVAL;
    }
#ifdef QDMA_BROKER_ENABLED
    if (s->registered_pool && !s->ring.broker) {
        return -EINVAL;
    }
#endif
    if (s->frame.packet_count && s->descq->conf.qidx < 3) {
        s->irq_base = sensorhub_qdma_event_count(d->xpdev->sensorhub_event, s->descq->conf.qidx);
        s->ready_frames = 0;
        s->irq_seen = s->irq_base;
    }
    ret = qdma_queue_start(d->xpdev->dev_hndl, s->qhndl, msg, sizeof(msg));
    if (ret) {
        qdma_peer_fail(&s->ring, ret);
        s->state = QDMA_NPU_ERROR;
        if (s->descq->desc) {
            atomic_set(&d->fatal, 1);
            d->unsafe = true;
            wake_up_interruptible(&d->waitq);
        }
        return ret;
    }
    s->started = true;
    s->state = QDMA_NPU_RUNNING;
    if (s->frame.packet_count) {
        ret = nq_frame_validate(&s->frame, s->ring.stride, s->ring.lease.size);
        if (ret) {
            npu_stop(s);
            return ret;
        }
    }
    if (s->ring.broker || (s->descq->xdev->conf.sensorhub_raw3 && s->descq->conf.qidx < 3)) {
        s->poll_task = kthread_run(npu_poll_completions, s, "qdma_npu_%u", s->descq->conf.qidx);
        if (IS_ERR(s->poll_task)) {
            ret = PTR_ERR(s->poll_task);
            s->poll_task = NULL;
            npu_stop(s);
        }
    }
    return ret;
}

static int npu_release_removed(struct qdma_npu_session* s, u64 sequence, u32 packets)
{
    struct nq_packet pkt;
    unsigned long flags;
    int ret;

    spin_lock_irqsave(&s->ring.lock, flags);
    ret = nq_release_batch_check(&s->ring.lease, sequence, packets, &pkt);
    if (!ret) {
        struct nq_packet dropped;
        u32 skipped;
        s->ring.lease.held -= pkt.count;
        s->ring.lease.released += packets;
        skipped = nq_dropped_prefix(&s->ring.lease, &dropped);
        s->ring.lease.held -= dropped.count;
        s->ring.lease.released += skipped;
        s->ring.pending_drop_packets -= skipped;
    }
    spin_unlock_irqrestore(&s->ring.lock, flags);
    return ret;
}

static int npu_release_user(struct qdma_npu_session* s, void __user* up, bool frame)
{
    struct qdma_npu_device* d = s->dev;
    struct qdma_npu_token t;
    u32 packets = 1;

    if (frame != !!s->frame.packet_count) {
        return -EOPNOTSUPP;
    }
    if (copy_from_user(&t, up, sizeof(t))) {
        return -EFAULT;
    }
    if (!t.cookie || t.cookie != s->cookie) {
        return -ESTALE;
    }
    if (s->frame.packet_count) {
        packets = s->frame.packet_count;
        if (!t.sequence) {
            return -ESTALE;
        }
        if (check_mul_overflow(t.sequence, (u64)packets, &t.sequence)) {
            return -EINVAL;
        }
    }
    if (atomic_read(&d->fatal) && !d->dead && s->started) {
        return -EPIPE;
    }
    if (d->dead) {
        return npu_release_removed(s, t.sequence, packets);
    }
    if (s->descq) {
        return qdma_peer_release_batch(s->descq, t.sequence, packets);
    }
    return -ESTALE;
}

static int npu_query(struct qdma_npu_session* s, void __user* up)
{
    struct qdma_npu_device* d = s->dev;
    struct qdma_npu_status status = {.version = QDMA_NPU_ABI};
    unsigned long flags;

    spin_lock_irqsave(&s->ring.lock, flags);
    status.state = d->dead ? QDMA_NPU_REMOVED : (s->ring.error || atomic_read(&d->fatal) ? QDMA_NPU_ERROR : s->state);
    status.error = s->ring.error;
    if (!status.error && atomic_read(&d->fatal)) {
        status.error = -EPIPE;
    }
    status.ring_slots = s->ring.lease.size;
    status.stride = s->ring.stride;
    status.held_descriptors = s->ring.lease.held;
    status.cookie = s->cookie;
    status.completed = s->ring.lease.produced;
    status.dequeued = s->ring.lease.dequeued;
    status.released = s->ring.lease.released;
    spin_unlock_irqrestore(&s->ring.lock, flags);
    return copy_to_user(up, &status, sizeof(status)) ? -EFAULT : 0;
}

static int npu_check_control_state(struct qdma_npu_session* s, unsigned int cmd)
{
    if (s->dev->dead && cmd != QDMA_NPU_QUERY && cmd != QDMA_NPU_FRAME_QUERY && cmd != QDMA_NPU_UNBIND &&
        cmd != QDMA_NPU_RELEASE && cmd != QDMA_NPU_FRAME_RELEASE) {
        return -ENODEV;
    }
    if (atomic_read(&s->dev->fatal) && (cmd == QDMA_NPU_BIND || cmd == QDMA_NPU_BIND_POOL ||
                                        cmd == QDMA_NPU_BIND_POOL_LAYOUT || cmd == QDMA_NPU_START)) {
        return -EPIPE;
    }
    return 0;
}

static int npu_dispatch_ioctl(struct qdma_npu_session* s, unsigned int cmd, void __user* up)
{
    switch (cmd) {
#ifdef QDMA_BROKER_ENABLED
        case QDMA_NPU_BIND_POOL:
        case QDMA_NPU_BIND_POOL_LAYOUT:
            return npu_bind_pool(s, up, cmd == QDMA_NPU_BIND_POOL_LAYOUT);
        case QDMA_NPU_BROKER_CONFIG:
            return npu_configure_broker(s, up);
#endif
        case QDMA_NPU_FRAME_QUERY:
            return npu_query_frame(s, up);
        case QDMA_NPU_FRAME_CONFIG:
            return npu_configure_frame(s, up);
        case QDMA_NPU_BIND:
            return npu_bind_user(s, up);
        case QDMA_NPU_START:
            return npu_start(s);
        case QDMA_NPU_FRAME_RELEASE:
        case QDMA_NPU_RELEASE:
            return npu_release_user(s, up, cmd == QDMA_NPU_FRAME_RELEASE);
        case QDMA_NPU_STOP:
            return npu_stop(s);
        case QDMA_NPU_UNBIND:
            return npu_detach(s, false);
        case QDMA_NPU_QUERY:
            return npu_query(s, up);
        default:
            return -ENOTTY;
    }
}

static long npu_ioctl(struct file* file, unsigned int cmd, unsigned long arg)
{
    struct qdma_npu_session* s = file->private_data;
    struct qdma_npu_device* d = s->dev;
    void __user* up = (void __user*)arg;
    long ret;

    if (current->mm != s->mm) {
        return -EXDEV; /* do not import or operate another process's CANN VA */
    }
    if (s->ring.broker && (cmd == QDMA_NPU_DEQUEUE || cmd == QDMA_NPU_FRAME_DEQUEUE || cmd == QDMA_NPU_RELEASE ||
                           cmd == QDMA_NPU_FRAME_RELEASE || cmd == QDMA_NPU_FRAME_CONFIG)) {
        return -EOPNOTSUPP;
    }
    if (cmd == QDMA_NPU_DEQUEUE) {
        return npu_dequeue(s, up);
    }
    if (cmd == QDMA_NPU_FRAME_DEQUEUE) {
        return npu_frame_dequeue(s, up);
    }
    mutex_lock(&d->lock);
    ret = npu_check_control_state(s, cmd);
    if (!ret) {
        ret = npu_dispatch_ioctl(s, cmd, up);
    }
    mutex_unlock(&d->lock);
    return ret;
}

static __poll_t npu_poll(struct file* file, poll_table* wait)
{
    struct qdma_npu_session* s = file->private_data;
    __poll_t mask = 0;
    unsigned long flags;
    poll_wait(file, &s->dev->waitq, wait);
    mutex_lock(&s->dev->lock);
    spin_lock_irqsave(&s->ring.lock, flags);
    if (s->dev->dead) {
        mask = EPOLLHUP | EPOLLERR;
    } else if (s->ring.error || atomic_read(&s->dev->fatal)) {
        mask = EPOLLERR;
    } else {
        if (s->frame.packet_count ? nq_frame_available(&s->ring.lease, &s->frame, s->ready_frames)
                                  : s->ring.lease.produced != s->ring.lease.dequeued) {
            mask |= EPOLLIN | EPOLLRDNORM;
        }
        if (s->ring.stopped) {
            mask |= EPOLLHUP;
        }
    }
    spin_unlock_irqrestore(&s->ring.lock, flags);
    mutex_unlock(&s->dev->lock);
    return mask;
}

static int npu_open(struct inode* inode, struct file* file)
{
    struct miscdevice* misc = file->private_data;
    struct qdma_npu_device* d = container_of(misc, struct qdma_npu_device, misc);
    struct qdma_npu_session* s;
    if (!current->mm) {
        return -EINVAL;
    }
    s = kzalloc(sizeof(*s), GFP_KERNEL);
    if (!s) {
        return -ENOMEM;
    }
    mutex_lock(&d->lock);
    if (d->dead) {
        mutex_unlock(&d->lock);
        kfree(s);
        return -ENODEV;
    }
    kref_get(&d->ref);
    s->dev = d;
    mutex_init(&s->frame_lock);
    s->mm = current->mm;
    mmgrab(s->mm);
    spin_lock_init(&s->ring.lock);
    init_waitqueue_head(&s->ring.waitq);
    s->ring.notify = &d->waitq;
    list_add_tail(&s->node, &d->sessions);
    file->private_data = s;
    mutex_unlock(&d->lock);
    return 0;
}

static int npu_close(struct inode* inode, struct file* file)
{
    struct qdma_npu_session* s = file->private_data;
    struct qdma_npu_device* d = s->dev;
    int ret;
    mutex_lock(&d->lock);
    ret = npu_detach(s, true);
    if (ret) {
        /* Quarantine until device removal. Callback storage must remain valid. */
        atomic_set(&d->fatal, 1);
        pci_clear_master(d->pdev);
        qdma_peer_fail(&s->ring, ret);
        s->orphan = true;
        __module_get(THIS_MODULE); /* keep HAL callback code alive */
        pr_err("qdma_npu: stop failed (%d), quarantining HBM until removal\n", ret);
        mutex_unlock(&d->lock);
        return 0;
    }
    list_del(&s->node);
    mutex_unlock(&d->lock);
    mmdrop(s->mm);
    kfree(s);
    kref_put(&d->ref, npu_device_release);
    return 0;
}

#ifdef CONFIG_COMPAT
static long npu_compat_ioctl(struct file* file, unsigned int cmd, unsigned long arg)
{
    return npu_ioctl(file, cmd, (unsigned long)compat_ptr(arg));
}
#endif

static const struct file_operations npu_fops = {
    .owner = THIS_MODULE,
    .open = npu_open,
    .release = npu_close,
    .unlocked_ioctl = npu_ioctl,
#ifdef CONFIG_COMPAT
    .compat_ioctl = npu_compat_ioctl,
#endif
    .poll = npu_poll,
    .llseek = no_llseek,
};

int qdma_npu_register(struct xlnx_pci_dev* x)
{
    struct qdma_npu_device* d;
    int ret;
    d = kzalloc(sizeof(*d), GFP_KERNEL);
    if (!d) {
        return -ENOMEM;
    }
    kref_init(&d->ref);
    mutex_init(&d->lock);
    init_waitqueue_head(&d->waitq);
    INIT_LIST_HEAD(&d->sessions);
    atomic_set(&d->fatal, 0);
    d->xpdev = x;
    d->pdev = pci_dev_get(x->pdev);
    snprintf(d->name, sizeof(d->name), "qdma-npu-%s", pci_name(x->pdev));
    d->misc.minor = MISC_DYNAMIC_MINOR;
    d->misc.name = d->name;
    d->misc.fops = &npu_fops;
    d->misc.parent = &x->pdev->dev;
    d->misc.mode = 0600;
    ret = misc_register(&d->misc);
    if (ret) {
        kref_put(&d->ref, npu_device_release);
        return ret;
    }
    x->npu = d;
    return 0;
}

/* Reset/remove make all old sessions terminal. Mappings remain pinned until
 * the owning fd closes; no callback or fd ever points into freed xpdev data.
 */
void qdma_npu_offline(struct xlnx_pci_dev* x)
{
    struct qdma_npu_device* d = x ? x->npu : NULL;
    struct qdma_npu_session* s;
    if (!d) {
        return;
    }
    mutex_lock(&d->lock);
    if (d->dead) {
        mutex_unlock(&d->lock);
        return;
    }
    d->dead = true;
    list_for_each_entry(s, &d->sessions, node)
    {
        qdma_peer_fail(&s->ring, -ENODEV);
        if (npu_stop(s)) {
            d->unsafe = true;
            atomic_set(&d->fatal, 1);
            pci_clear_master(d->pdev);
        }
        s->state = QDMA_NPU_REMOVED;
        wake_up_interruptible(&s->ring.waitq);
    }
    mutex_unlock(&d->lock);
}

/* Called AFTER libqdma has destroyed the device's queues. */
void qdma_npu_finish_offline(struct xlnx_pci_dev* x)
{
    struct qdma_npu_device* d = x ? x->npu : NULL;
    struct qdma_npu_session *s, *tmp;
    if (!d) {
        return;
    }
    mutex_lock(&d->lock);
    d->quiesced = true;
    list_for_each_entry_safe(s, tmp, &d->sessions, node)
    {
        s->descq = NULL;
        s->queue_added = s->started = false;
        s->ring.stopped = true;
        if (!d->unsafe) {
            npu_unmap_dma(s);
        }
        if (s->orphan && !d->unsafe) {
            if (npu_unmap(s)) {
                continue;
            }
            list_del(&s->node);
            mmdrop(s->mm);
            kfree(s);
            kref_put(&d->ref, npu_device_release);
            module_put(THIS_MODULE);
        }
    }
    d->xpdev = NULL;
    mutex_unlock(&d->lock);
}

void qdma_npu_remove(struct xlnx_pci_dev* x)
{
    struct qdma_npu_device* d = x->npu;
    if (!d) {
        return;
    }
    misc_deregister(&d->misc);
    qdma_npu_offline(x);
    x->npu = NULL;
    kref_put(&d->ref, npu_device_release);
}

int qdma_npu_config_lock(struct xlnx_pci_dev* x)
{
    struct qdma_npu_device* d = x->npu;
    struct qdma_npu_session* s;
    if (!d) {
        return 0;
    }
    mutex_lock(&d->lock);
    list_for_each_entry(s, &d->sessions, node)
    {
        if (s->queue_added) {
            mutex_unlock(&d->lock);
            return -EBUSY;
        }
    }
    return 0;
}

void qdma_npu_config_unlock(struct xlnx_pci_dev* x)
{
    if (x->npu) {
        mutex_unlock(&x->npu->lock);
    }
}

int qdma_npu_faulted(struct xlnx_pci_dev* x)
{
    return x && x->npu && atomic_read(&x->npu->fatal);
}

int qdma_npu_probe_check(struct pci_dev* pdev)
{
    struct qdma_npu_session* s;
    int ret = 0;
    mutex_lock(&npu_range_lock);
    list_for_each_entry(s, &npu_ranges, range_node)
    {
        if (!strcmp(pci_name(s->dev->pdev), pci_name(pdev))) {
            ret = -EBUSY; /* old callbacks must not disable a newly-bound PF */
            break;
        }
    }
    mutex_unlock(&npu_range_lock);
    return ret;
}
