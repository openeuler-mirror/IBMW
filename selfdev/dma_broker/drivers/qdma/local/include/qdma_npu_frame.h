/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

/* Fixed-layout frame logic shared by the driver and hardware-free tests.
 * Caller holds the lease lock; no ownership changes until explicit commit.
 */
#ifndef QDMA_NPU_FRAME_H
#define QDMA_NPU_FRAME_H
#include "qdma_npu_lease.h"
#include "qdma_npu_uapi.h"

static inline int nq_frame_validate(const struct qdma_npu_frame_config* c, nq_u32 stride, nq_u32 slots)
{
    nq_u64 descriptors = 0;
    nq_u32 i;
    if (!stride || slots < 2 || !c->packet_count || c->packet_count > QDMA_NPU_FRAME_MAX_PACKETS ||
        (c->flags != QDMA_NPU_FRAME_IRQ_PER_FRAME && c->flags != QDMA_NPU_FRAME_IRQ_NOTIFY &&
         c->flags != QDMA_NPU_FRAME_COMPLETION && c->flags != (QDMA_NPU_FRAME_LATEST | QDMA_NPU_FRAME_IRQ_NOTIFY)) ||
        c->reserved[0] || c->reserved[1]) {
        return -EINVAL;
    }
    for (i = 0; i < QDMA_NPU_FRAME_MAX_PACKETS; i++) {
        if (i >= c->packet_count) {
            if (c->packet_length[i]) {
                return -EINVAL;
            }
            continue;
        }
        /* Standard QDMA C2H completion length is 16 bits. */
        if (!c->packet_length[i] || c->packet_length[i] > 65535) {
            return -EINVAL;
        }
        descriptors += (c->packet_length[i] - 1) / stride + 1;
    }
    return descriptors < slots ? 0 : -ENOSPC;
}

static inline void nq_frame_dequeue_commit(struct nq_lease* q, nq_u32 packets)
{
    while (packets--) {
        nq_dequeue_commit(q);
    }
}

/* Validate complete READY frames before discarding any. The remaining latest
 * frame stays READY. Application-held records are before dequeued and untouched.
 */
static inline int nq_frame_drop_old(struct nq_lease* q, const struct qdma_npu_frame_config* c, nq_u64 ready_frames,
                                    nq_u64* dropped)
{
    nq_u64 end, at, latest;
    if (!c->packet_count) {
        return -EINVAL;
    }
    end = q->produced / c->packet_count;
    if (ready_frames < end) {
        end = ready_frames;
    }
    if (end <= q->dequeued / c->packet_count) {
        return 0;
    }
    latest = (end - 1) * c->packet_count;
    for (at = q->dequeued; at < end * c->packet_count; at++) {
        struct nq_packet* p = &q->packets[at % q->size];
        if (p->sequence != at + 1 || p->owner != NQ_READY || p->bytes != c->packet_length[at % c->packet_count]) {
            return -EPROTO;
        }
    }
    *dropped += (latest - q->dequeued) / c->packet_count;
    while (q->dequeued < latest) {
        q->packets[q->dequeued++ % q->size].owner = NQ_DROPPED;
    }
    return 0;
}

static inline int nq_frame_available(const struct nq_lease* q, const struct qdma_npu_frame_config* c,
                                     nq_u64 ready_frames)
{
    return c->packet_count && q->dequeued / c->packet_count < ready_frames &&
           q->produced - q->dequeued >= c->packet_count;
}

/* Output must be zeroed by caller; neither failure nor success commits. */
static inline int nq_frame_peek(const struct nq_lease* q, const struct qdma_npu_frame_config* c, nq_u64 ready_frames,
                                struct qdma_npu_frame* out)
{
    nq_u32 i;
    if (!nq_frame_available(q, c, ready_frames)) {
        return -EAGAIN;
    }
    out->sequence = q->dequeued / c->packet_count + 1;
    out->packet_count = c->packet_count;
    for (i = 0; i < c->packet_count; i++) {
        const struct nq_packet* p = &q->packets[(q->dequeued + i) % q->size];
        struct qdma_npu_frame_part* part = &out->packets[i];
        nq_u64 offsets[2];
        nq_u32 lengths[2];
        if (p->owner != NQ_READY || p->bytes != c->packet_length[i] || p->sequence != q->dequeued + i + 1) {
            return -EPROTO;
        }
        nq_spans(q, p, offsets, lengths);
        part->offset[0] = offsets[0];
        part->offset[1] = offsets[1];
        part->length[0] = lengths[0];
        part->length[1] = lengths[1];
        part->first_descriptor = p->first;
        part->descriptor_count = p->count;
        out->total_bytes += p->bytes;
        out->descriptor_count += p->count;
    }
    return 0;
}

/* Validate the whole release before touching credits or ownership. */
static inline int nq_release_batch_check(struct nq_lease* q, nq_u64 last, nq_u32 packets, struct nq_packet* aggregate)
{
    struct nq_packet* first;
    nq_u32 i;
    int ret;
    if (!last) {
        return -ESTALE;
    }
    if (!packets || packets >= q->size || last < packets) {
        return -EINVAL;
    }
    ret = nq_release_check(q, last - packets + 1, &first);
    if (ret) {
        return ret;
    }
    if (last > q->dequeued) {
        return -EINVAL;
    }
    *aggregate = *first;
    aggregate->count = 0;
    for (i = 0; i < packets; i++) {
        struct nq_packet* p = &q->packets[(q->released + i) % q->size];
        if (p->owner != NQ_APPLICATION) {
            return -ESTALE;
        }
        aggregate->count += p->count;
    }
    return 0;
}

/* Only contiguous dropped records at the reclaim cursor can be reposted.
 * A held APPLICATION record is a hard barrier, including across ring wrap.
 */
static inline nq_u32 nq_dropped_prefix(const struct nq_lease* q, struct nq_packet* aggregate)
{
    nq_u32 packets = 0;
    aggregate->count = 0;
    while (q->released + packets < q->dequeued) {
        const struct nq_packet* p = &q->packets[(q->released + packets) % q->size];
        if (p->owner != NQ_DROPPED) {
            break;
        }
        if (!packets) {
            aggregate->first = p->first;
        }
        aggregate->count += p->count;
        packets++;
    }
    return packets;
}
#endif
