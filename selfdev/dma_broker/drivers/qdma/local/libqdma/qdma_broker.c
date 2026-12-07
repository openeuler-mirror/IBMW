// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#include <linux/slab.h>
#include <linux/dma-mapping.h>
#include <linux/module.h>
#include <linux/timekeeping.h>
#include "qdma_npu_uapi.h"
#include "qdma_peer.h"
#include "qdma_descq.h"
#include "qdma_st_c2h.h"
#include "qdma_device.h"
#include "qdma_context.h"
#include "qdma_broker.h"
#include "qdma_dma_memory.h"
#include "qdma_npu_layout.h"

static bool broker_trace;
module_param_named(broker_trace, broker_trace, bool, 0600);
MODULE_PARM_DESC(broker_trace, "Log Broker frame wake timestamps for bounded diagnostics");

struct qdma_broker_record {
    struct DbToken token;
    bool owned;
    u64 first_completion_raw_ns, last_pixel_raw_ns, status_raw_ns;
};
/* Descriptor progress only. Chunk state/refcounts belong to dma_broker. */
struct qdma_broker {
    struct db_pool* pool;
    struct DbPoolConfig config;
    struct qdma_npu_frame_config frame;
    struct qdma_npu_payload_layout layout;
    struct qdma_broker_record records[DB_MAX_CHUNKS];
    u64 posted_frames, completed_packets, published_frames;
    u32 initial_credits;
};
int qdma_broker_attach(struct qdma_peer_ring* p, u32 id, u64 va, u64 bytes, const struct qdma_npu_frame_config* frame,
                       const struct qdma_npu_payload_layout* layout)
{
    struct qdma_broker* b;
    u32 i;
    int ret;
    if (p->broker || !frame->packet_count) {
        return -EINVAL;
    }
    for (i = 0; i < frame->packet_count; i++) {
        if (!frame->packet_length[i] || frame->packet_length[i] > p->stride) {
            return -EOPNOTSUPP; /* first backend uses one descriptor per packet */
        }
    }
    b = kzalloc(sizeof(*b), GFP_KERNEL);
    if (!b) {
        return -ENOMEM;
    }
    b->pool = db_publisher_attach(id, va, bytes, &b->config);
    if (IS_ERR(b->pool)) {
        ret = PTR_ERR(b->pool);
        kfree(b);
        return ret;
    }
    if (b->config.chunkCount < 3 ||
        (layout->kind ? (b->config.chunkBytes != layout->chunk_bytes || b->config.chunkCount != layout->chunk_count ||
                         QdmaLayoutValidate(layout, p->stride, bytes) || QdmaLayoutValidateFrame(layout, frame))
                      : b->config.chunkBytes != frame->packet_count * p->stride)) {
        db_publisher_detach(b->pool);
        kfree(b);
        return -EINVAL;
    }
    b->frame = *frame;
    b->layout = *layout;
    p->broker = b;
    return 0;
}
/* Cancel DMA holds only after queue context invalidation succeeds. */
void qdma_broker_detach(struct qdma_peer_ring* p)
{
    struct qdma_broker* b = p->broker;
    u32 i;
    if (!b) {
        return;
    }
    for (i = 0; i < DB_MAX_CHUNKS; i++) {
        if (b->records[i].owned) {
            WARN_ON(db_chunk_cancel(b->pool, &b->records[i].token));
        }
    }
    db_publisher_detach(b->pool);
    p->broker = NULL;
    kfree(b);
}
/* Live calls hold descq lock; initial calls occur before hardware START. */
static int post_frame(struct qdma_descq* q)
{
    struct qdma_broker* b = q->peer->broker;
    struct qdma_broker_record* r = &b->records[b->posted_frames % DB_MAX_CHUNKS];
    struct qdma_flq* flq = (struct qdma_flq*)q->flq;
    struct qdma_c2h_desc* descriptors = flq->desc;
    u32 n = b->frame.packet_count, i;
    u64 first = b->posted_frames * n;
    int ret;
    if (WARN_ON(r->owned)) {
        return -EUCLEAN;
    }
    ret = db_chunk_loan(b->pool, &r->token);
    if (ret) {
        return ret;
    }
    r->owned = true;
    r->first_completion_raw_ns = r->last_pixel_raw_ns = r->status_raw_ns = 0;
    for (i = 0; i < n; i++) {
        u32 slot = (first + i) % flq->size;
        dma_addr_t dma = qdma_dma_get_span(q->peer, r->token.chunkId * n + i);
        qdma_dma_sync_device(q->peer, r->token.chunkId * n + i);
        flq->sdesc[slot].dma_addr = dma;
        flq->sdesc[slot].len = q->peer->stride;
        descriptors[slot].dst_addr = dma;
    }
    b->posted_frames++;
    return 0;
}
int qdma_broker_prepare(struct qdma_descq* q)
{
    struct qdma_broker* b = q->peer ? q->peer->broker : NULL;
    struct qdma_flq* flq = (struct qdma_flq*)q->flq;
    int ret;
    if (!b) {
        return 0;
    }
    if (flq->size <= 2 * b->frame.packet_count) {
        return -EINVAL;
    }
    ret = post_frame(q);
    if (!ret) {
        ret = post_frame(q);
    }
    if (ret) {
        return ret;
    }
    b->initial_credits = 2 * b->frame.packet_count;
    q->avail = b->initial_credits;
    dma_wmb();
    return 0;
}
u32 qdma_broker_initial_credits(struct qdma_peer_ring* p)
{
    return p && p->broker ? p->broker->initial_credits : 0;
}
wait_queue_head_t* qdma_broker_available_waitqueue(struct qdma_peer_ring* p)
{
    return db_pool_available_waitqueue(p->broker->pool);
}
u64 qdma_broker_available_sequence(struct qdma_peer_ring* p)
{
    return db_pool_available_sequence(p->broker->pool);
}
bool qdma_broker_partial_frame(struct qdma_peer_ring* p)
{
    return p->broker->completed_packets % p->broker->frame.packet_count != 0;
}

/* IRQ is notification only. Every hardware packet completion must match. */
int qdma_broker_complete(struct qdma_descq* q, u32 first, u32 count, u32 bytes)
{
    struct qdma_broker* b = q->peer->broker;
    u32 n = b->frame.packet_count;
    u32 packet = b->completed_packets % n;
    struct qdma_broker_record* r = &b->records[(b->completed_packets / n) % DB_MAX_CHUNKS];
    if (count != 1 || first != b->completed_packets % q->peer->lease.size ||
        b->completed_packets >= b->posted_frames * n || bytes != b->frame.packet_length[b->completed_packets % n]) {
        return -EPROTO;
    }
    /* Completion timestamps are Host observations, not physical packet arrival. */
    if (broker_trace) {
        u64 now = ktime_get_raw_ns();
        if (!packet) {
            r->first_completion_raw_ns = now;
        }
        if (n > 1 && packet == n - 2) {
            r->last_pixel_raw_ns = now;
        }
        if (packet == n - 1) {
            r->status_raw_ns = now;
        }
    }
    b->completed_packets++;
    q->peer->lease.produced = b->completed_packets; /* diagnostic, not a lease */
    return 0;
}
static void fill_broker_frame(struct qdma_descq* q, struct DbFrame* frame, const struct qdma_broker_record* r)
{
    struct qdma_broker* b = q->peer->broker;
    u32 n = b->frame.packet_count, i;

    frame->token = r->token;
    frame->sequence = b->published_frames + 1;
    frame->offset = (u64)r->token.chunkId * b->config.chunkBytes;
    frame->packetCount = n;
    frame->packetStride = q->peer->stride;
    frame->validBytes = 0;
    for (i = 0; i < n; i++) {
        frame->packetLength[i] = b->frame.packet_length[i];
        frame->validBytes += frame->packetLength[i];
        qdma_dma_sync_cpu(q->peer, r->token.chunkId * n + i);
    }
    if (b->layout.kind) {
        /* These fields describe Subscriber payload spans, not wire packets. */
        memset(frame->packetLength, 0, sizeof(frame->packetLength));
        frame->packetCount = 1;
        frame->packetStride = b->config.chunkBytes;
        frame->packetLength[0] = b->layout.payload_bytes;
        frame->validBytes = b->layout.payload_bytes;
    }
}

static int publish_broker_frame(struct qdma_descq* q, struct DbFrame* frame, const struct qdma_broker_wake* wake)
{
    struct qdma_broker* b = q->peer->broker;
    struct qdma_broker_record* r = &b->records[b->published_frames % DB_MAX_CHUNKS];
    u64 confirmed_raw_ns = 0, publish_begin_raw_ns = 0, queue_raw_ns = 0, publish_end_raw_ns = 0;
    int ret;

    if (broker_trace) {
        confirmed_raw_ns = ktime_get_raw_ns();
    }
    fill_broker_frame(q, frame, r);
    if (broker_trace) {
        publish_begin_raw_ns = ktime_get_raw_ns();
    }
    ret = db_chunk_publish_timed(b->pool, frame, broker_trace ? &queue_raw_ns : NULL);
    if (broker_trace) {
        publish_end_raw_ns = ktime_get_raw_ns();
    }
    if (ret) {
        return ret;
    }
    if (broker_trace && wake) {
        printk(KERN_DEBUG
               "QDMA_BROKER_FRAME q=%u sequence=%llu chunk=%u generation=%llu irq_sequence=%llu irq_tai_ns=%llu "
               "worker_tai_ns=%llu reason=%s irq_raw_ns=%llu worker_raw_ns=%llu first_completion_raw_ns=%llu "
               "last_pixel_raw_ns=%llu status_raw_ns=%llu confirmed_raw_ns=%llu publish_begin_raw_ns=%llu "
               "queue_raw_ns=%llu publish_end_raw_ns=%llu\n",
               q->conf.qidx, frame->sequence, frame->token.chunkId, frame->token.generation, wake->irq_sequence,
               wake->irq_tai_ns, wake->worker_tai_ns, wake->reason, wake->irq_raw_ns, wake->worker_raw_ns,
               r->first_completion_raw_ns, r->last_pixel_raw_ns, r->status_raw_ns, confirmed_raw_ns,
               publish_begin_raw_ns, queue_raw_ns, publish_end_raw_ns);
    }
    r->owned = false;
    b->published_frames++;
    return 0;
}

static int repost_broker_frames(struct qdma_descq* q, const struct qdma_broker_wake* wake)
{
    struct qdma_broker* b = q->peer->broker;
    u32 n = b->frame.packet_count, credits = 0;
    int ret = 0;

    while (b->posted_frames - b->completed_packets / n < 2) {
        ret = post_frame(q);
        if (ret == -EAGAIN) {
            ret = 0;
            break;
        }
        if (ret) {
            return ret;
        }
        credits += n;
    }
    if (credits) {
        u32 next = (b->posted_frames * n) % q->peer->lease.size;
        q->pidx_info.pidx = next ? next - 1 : q->peer->lease.size - 1;
        dma_wmb();
        ret = queue_pidx_update(q->xdev, q->conf.qidx, q->conf.q_type, &q->pidx_info);
        if (!ret && broker_trace && wake && !strcmp(wake->reason, "pool")) {
            printk(KERN_DEBUG
                   "QDMA_BROKER_POOL_REPOST q=%u descriptors=%u posted_frames=%llu completed_frames=%llu tai_ns=%llu\n",
                   q->conf.qidx, credits, b->posted_frames, b->completed_packets / n, ktime_get_clocktai_ns());
        }
        if (!ret) {
            q->avail += credits;
        }
        /* Uncertain doorbell: retain all loans until safe STOP. */
    }
    return ret;
}

int qdma_broker_service(struct qdma_descq* q, const struct qdma_broker_wake* wake)
{
    struct qdma_broker* b = q->peer->broker;
    struct DbFrame frame = {0};
    u32 n = b->frame.packet_count;
    int ret;

    lock_descq(q);
    while (b->published_frames < b->completed_packets / n) {
        ret = publish_broker_frame(q, &frame, wake);
        if (ret) {
            goto out;
        }
    }
    ret = repost_broker_frames(q, wake);
out:
    unlock_descq(q);
    return ret;
}
