/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#include "qdma_descq.h"
#include "qdma_st_c2h.h"
#include "qdma_peer.h"
#include "qdma_broker.h"
#include "qdma_device.h"
#include "qdma_access_common.h"
#include "qdma_npu_frame.h"

void qdma_peer_fail(struct qdma_peer_ring* p, int error)
{
    unsigned long flags;
    if (!p) {
        return;
    }
    spin_lock_irqsave(&p->lock, flags);
    if (!p->error) {
        p->error = error;
    }
    spin_unlock_irqrestore(&p->lock, flags);
    wake_up_interruptible(&p->waitq);
    if (p->notify) {
        wake_up_interruptible(p->notify);
    }
}

/* Called under descq lock: lock order is ALWAYS descq -> peer. */
int qdma_peer_complete(struct qdma_descq* q, u32 first, u32 count, u32 bytes)
{
    struct qdma_peer_ring* p = q->peer;
    unsigned long flags;
    int ret;
    spin_lock_irqsave(&p->lock, flags);
    ret = p->error    ? p->error
          : p->broker ? qdma_broker_complete(q, first, count, bytes)
                      : nq_complete(&p->lease, first, count, bytes);
    if (ret && !p->error) {
        p->error = ret;
    }
    spin_unlock_irqrestore(&p->lock, flags);
    if (ret) {
        q->err = 1;
    }
    wake_up_interruptible(&p->waitq);
    if (p->notify) {
        wake_up_interruptible(p->notify);
    }
    return ret;
}

int qdma_peer_release(struct qdma_descq* q, u64 sequence)
{
    return qdma_peer_release_batch(q, sequence, 1);
}

/* descq lock -> peer lock are held. One doorbell for an entire transaction. */
static int peer_repost(struct qdma_descq* q, const struct nq_packet* pkt)
{
    struct qdma_peer_ring* p = q->peer;
    struct qdma_flq* flq = (struct qdma_flq*)q->flq;
    u32 i, next;
    int ret;
    if (p->stopped) {
        return 0;
    }
    if (q->q_state != Q_STATE_ONLINE || q->q_stop_wait) {
        return -ESHUTDOWN;
    }
    for (i = 0; i < pkt->count; i++) {
        flq->sdesc[(pkt->first + i) % p->lease.size].len = p->stride;
    }
    next = (pkt->first + pkt->count) % p->lease.size;
    q->pidx_info.pidx = next ? next - 1 : p->lease.size - 1;
    dma_wmb();
    ret = queue_pidx_update(q->xdev, q->conf.qidx, q->conf.q_type, &q->pidx_info);
    if (ret) {
        p->error = -EIO; /* uncertain doorbell: retain the WHOLE transaction */
        q->err = 1;
        return -EIO;
    }
    q->avail += pkt->count;
    return 0;
}

int qdma_peer_release_batch(struct qdma_descq* q, u64 sequence, u32 packets)
{
    struct qdma_peer_ring* p = q->peer;
    struct nq_packet aggregate, dropped;
    struct nq_lease after;
    unsigned long flags;
    u32 skipped = 0;
    int ret;
    lock_descq(q);
    spin_lock_irqsave(&p->lock, flags);
    if (p->error && !p->stopped) {
        ret = p->error;
        goto out;
    }
    ret = nq_release_batch_check(&p->lease, sequence, packets, &aggregate);
    if (ret) {
        goto out;
    }
    /* Include following discarded READY records, stopping before any held frame.
     * A doorbell error must not partially release the application frame.
     */
    after = p->lease;
    after.released += packets;
    skipped = nq_dropped_prefix(&after, &dropped);
    aggregate.count += dropped.count;
    ret = peer_repost(q, &aggregate);
    if (ret) {
        goto out;
    }
    p->lease.held -= aggregate.count;
    p->lease.released += packets + skipped;
    p->pending_drop_packets -= skipped;
out:
    spin_unlock_irqrestore(&p->lock, flags);
    unlock_descq(q);
    if (ret && READ_ONCE(p->error)) {
        qdma_peer_fail(p, ret);
    }
    return ret;
}

int qdma_peer_keep_latest(struct qdma_descq* q, const struct qdma_npu_frame_config* config, u64 ready_frames)
{
    struct qdma_peer_ring* p = q->peer;
    struct nq_packet aggregate;
    unsigned long flags;
    u64 before;
    u32 dropped;
    int ret;
    lock_descq(q);
    spin_lock_irqsave(&p->lock, flags);
    if (p->error) {
        ret = p->error;
        goto out;
    }
    before = p->lease.dequeued;
    ret = nq_frame_drop_old(&p->lease, config, ready_frames, &p->dropped_frames);
    if (ret) {
        p->error = ret;
        q->err = 1;
        goto out;
    }
    p->pending_drop_packets += p->lease.dequeued - before;
    dropped = nq_dropped_prefix(&p->lease, &aggregate);
    if (!dropped) {
        goto out;
    }
    ret = peer_repost(q, &aggregate);
    if (ret) {
        goto out;
    }
    p->lease.held -= aggregate.count;
    p->lease.released += dropped;
    p->pending_drop_packets -= dropped;
out:
    spin_unlock_irqrestore(&p->lock, flags);
    unlock_descq(q);
    if (ret && READ_ONCE(p->error)) {
        qdma_peer_fail(p, ret);
    }
    return ret;
}
