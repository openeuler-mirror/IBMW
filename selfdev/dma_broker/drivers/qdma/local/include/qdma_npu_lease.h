/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

/* Shared, allocation-free ownership logic; callers supply synchronization. */
#ifndef QDMA_NPU_LEASE_H
#define QDMA_NPU_LEASE_H
#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/errno.h>
typedef u64 nq_u64;
typedef u32 nq_u32;
#else
#include <stdint.h>
#include <errno.h>
typedef uint64_t nq_u64;
typedef uint32_t nq_u32;
#endif
enum nq_owner { NQ_READY, NQ_APPLICATION, NQ_DROPPED };
struct nq_packet {
    nq_u64 sequence;
    nq_u32 first, count, bytes;
    nq_u32 owner;
};
struct nq_lease {
    struct nq_packet* packets;
    nq_u64 produced, dequeued, released;
    nq_u32 size, stride, next, held;
};
static inline int nq_init(struct nq_lease* q, struct nq_packet* p, nq_u32 size, nq_u32 stride)
{
    if (!p || size < 2 || !stride) {
        return -EINVAL;
    }
    q->packets = p;
    q->size = size;
    q->stride = stride;
    q->produced = q->dequeued = q->released = 0;
    q->next = q->held = 0;
    return 0;
}
static inline int nq_complete(struct nq_lease* q, nq_u32 first, nq_u32 count, nq_u32 bytes)
{
    struct nq_packet* p;
    nq_u32 needed = bytes ? (bytes - 1) / q->stride + 1 : 1;
    if (first != q->next || !count || count != needed || count >= q->size) {
        return -EINVAL;
    }
    if (q->produced == ~(nq_u64)0 || count > q->size - 1 - q->held || q->produced - q->released >= q->size - 1) {
        return -EOVERFLOW;
    }
    p = &q->packets[q->produced % q->size];
    p->sequence = ++q->produced;
    p->first = first;
    p->count = count;
    p->bytes = bytes;
    p->owner = NQ_READY;
    q->held += count;
    q->next = (first + count) % q->size;
    return 0;
}
static inline struct nq_packet* nq_peek(struct nq_lease* q)
{
    return q->dequeued == q->produced ? 0 : &q->packets[q->dequeued % q->size];
}
/* Commit only AFTER a successful copy to userspace. */
static inline void nq_dequeue_commit(struct nq_lease* q)
{
    q->packets[q->dequeued % q->size].owner = NQ_APPLICATION;
    q->dequeued++;
}
static inline int nq_release_check(struct nq_lease* q, nq_u64 sequence, struct nq_packet** p)
{
    if (!sequence || sequence <= q->released) {
        return -ESTALE;
    }
    if (sequence > q->dequeued) {
        return -EINVAL;
    }
    if (sequence != q->released + 1) {
        return -EAGAIN; /* ordered release; keep the lease on failure */
    }
    *p = &q->packets[q->released % q->size];
    if ((*p)->owner != NQ_APPLICATION) {
        return -ESTALE;
    }
    return 0;
}
static inline void nq_release_commit(struct nq_lease* q, const struct nq_packet* p)
{
    q->held -= p->count;
    q->released++;
}
static inline void nq_spans(const struct nq_lease* q, const struct nq_packet* p, nq_u64 offset[2], nq_u32 length[2])
{
    nq_u64 first_capacity = (nq_u64)(q->size - p->first) * q->stride;
    offset[0] = (nq_u64)p->first * q->stride;
    offset[1] = 0;
    length[0] = p->bytes < first_capacity ? p->bytes : (nq_u32)first_capacity;
    length[1] = p->bytes - length[0];
}
#endif
