/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qdma_npu_lease.h"

/* Independent hardware-credit/slot-ownership oracle. Non-power-of-two rings
 * deliberately exercise the CSR ring_sz - 1 layout used by this driver.
 */
enum owner { FREE, HARDWARE, READY, APPLICATION };
static unsigned seed = 0x19750920;
static unsigned random32(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}
static void complete_packet(struct nq_lease* q, unsigned char* owners, unsigned size, unsigned* hw_next,
                            unsigned* credits)
{
    unsigned count = 1 + random32() % (*credits < 5 ? *credits : 5);
    unsigned bytes = count * q->stride - random32() % q->stride;
    unsigned i;

    for (i = 0; i < count; i++) {
        unsigned at = (*hw_next + i) % size;
        assert(owners[at] == HARDWARE);
        owners[at] = READY;
    }
    assert(!nq_complete(q, *hw_next, count, bytes));
    *hw_next = (*hw_next + count) % size;
    *credits -= count;
}

static void take_ready_packet(struct nq_lease* q, unsigned char* owners, unsigned size)
{
    const struct nq_packet* p = nq_peek(q);
    nq_u64 offset[2];
    nq_u32 length[2];
    unsigned i;

    if (!p) {
        return;
    }
    /* A failed userspace copy must leave the exact same token ready. */
    assert(nq_peek(q)->sequence == p->sequence);
    assert(p->sequence == q->dequeued + 1);
    nq_spans(q, p, offset, length);
    assert(length[0] + length[1] == p->bytes);
    assert(offset[0] + length[0] <= (nq_u64)size * q->stride);
    assert(offset[1] == 0 && length[1] <= (nq_u64)size * q->stride);
    for (i = 0; i < p->count; i++) {
        unsigned at = (p->first + i) % size;
        assert(owners[at] == READY);
        owners[at] = APPLICATION;
    }
    nq_dequeue_commit(q);
}

static void release_packet(struct nq_lease* q, unsigned char* owners, unsigned size, unsigned* posted_end,
                           unsigned* credits)
{
    nq_u64 token = q->released + 1;
    struct nq_packet* p;
    unsigned count, i;

    if (q->dequeued > token) {
        assert(nq_release_check(q, token + 1, &p) == -EAGAIN);
    }
    assert(!nq_release_check(q, token, &p));
    count = p->count;
    for (i = 0; i < count; i++) {
        unsigned at = (p->first + i) % size;
        assert(owners[at] == APPLICATION);
        owners[at] = FREE;
    }
    /* Publishing PIDX may expose ONLY free slots, never held data. */
    for (i = 0; i < count; i++) {
        unsigned at = (*posted_end + i) % size;
        assert(owners[at] == FREE);
        owners[at] = HARDWARE;
    }
    *posted_end = (*posted_end + count) % size;
    *credits += count;
    nq_release_commit(q, p);
    assert(nq_release_check(q, token, &p) == -ESTALE);
}

static void simulate_step(struct nq_lease* q, unsigned char* owners, unsigned size, unsigned* hw_next,
                          unsigned* posted_end, unsigned* credits)
{
    unsigned action = random32() % 3;

    switch (action) {
        case 0:
            if (*credits) {
                complete_packet(q, owners, size, hw_next, credits);
            }
            break;
        case 1:
            take_ready_packet(q, owners, size);
            break;
        case 2:
            if (q->dequeued > q->released) {
                release_packet(q, owners, size, posted_end, credits);
            }
            break;
    }
}

static void simulation(unsigned size, unsigned steps)
{
    struct nq_packet* packets = calloc(size, sizeof(*packets));
    unsigned char* owners = calloc(size, 1);
    struct nq_lease q;
    unsigned hw_next = 0, posted_end = size - 1, credits = size - 1;
    unsigned i, step;
    assert(!nq_init(&q, packets, size, 16384));
    for (i = 0; i < size - 1; i++) {
        owners[i] = HARDWARE;
    }
    for (step = 0; step < steps; step++) {
        simulate_step(&q, owners, size, &hw_next, &posted_end, &credits);
        assert(q.held + credits == size - 1);
        assert(q.released <= q.dequeued && q.dequeued <= q.produced);
    }
    free(owners);
    free(packets);
}
static void boundaries(void)
{
    struct nq_lease q;
    struct nq_packet packets[7], *p;
    nq_u64 off[2];
    nq_u32 len[2];
    assert(nq_init(&q, packets, 1, 16) == -EINVAL);
    assert(!nq_init(&q, packets, 7, 16));
    assert(nq_complete(&q, 1, 1, 16) == -EINVAL);
    assert(nq_complete(&q, 0, 2, 1) == -EINVAL);
    assert(!nq_complete(&q, 0, 6, 96));
    assert(nq_complete(&q, 6, 1, 1) == -EOVERFLOW); /* slow consumer */
    assert(nq_release_check(&q, 1, &p) == -EINVAL); /* not yet dequeued */
    nq_dequeue_commit(&q);
    assert(!nq_release_check(&q, 1, &p));
    nq_release_commit(&q, p);
    assert(!nq_complete(&q, 6, 2, 17));
    p = nq_peek(&q);
    nq_spans(&q, p, off, len);
    assert(off[0] == 96 && len[0] == 16 && off[1] == 0 && len[1] == 1);
    nq_dequeue_commit(&q);
    assert(!nq_release_check(&q, 2, &p));
    nq_release_commit(&q, p);
    assert(!nq_complete(&q, 1, 1, 0)); /* zero byte packet consumes one slot */
    assert(!nq_init(&q, packets, 7, 16));
    q.produced = q.dequeued = q.released = UINT64_MAX;
    assert(nq_complete(&q, 0, 1, 1) == -EOVERFLOW);
}
int main(void)
{
    boundaries();
    simulation(3, 100000);
    simulation(7, 200000);
    simulation(31, 500000);
    simulation(16383, 2000000);
    puts("PASS: 2,800,000 ownership/credit transitions; wrap, exhaustion, stale/order and overflow boundaries");
    return 0;
}
