/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#ifndef ESTALE
#define ESTALE 116
#endif
#endif
#include "qdma_npu_frame.h"

enum slot_owner { FREE, DMA, READY, APP, DROP };
static unsigned seed = 0x20260929;
static unsigned rnd(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}
static struct qdma_npu_frame_config config = {
    .packet_count = 3, .flags = QDMA_NPU_FRAME_IRQ_NOTIFY | QDMA_NPU_FRAME_LATEST, .packet_length = {1000, 6000, 777}};
static void repost(struct nq_lease* q, unsigned char* owners, unsigned* posted, unsigned* credits,
                   const struct nq_packet* a, unsigned packets)
{
    unsigned i;
    for (i = 0; i < a->count; i++) {
        unsigned idx = (a->first + i) % q->size;
        assert(owners[idx] == APP || owners[idx] == DROP);
        owners[idx] = FREE;
    }
    for (i = 0; i < a->count; i++) {
        unsigned idx = (*posted + i) % q->size;
        assert(owners[idx] == FREE); /* PIDX never exposes held NPU data */
        owners[idx] = DMA;
    }
    *posted = (*posted + a->count) % q->size;
    *credits += a->count;
    q->held -= a->count;
    q->released += packets;
}
static void latest(struct nq_lease* q, unsigned char* owners, unsigned* posted, unsigned* credits, nq_u64* dropped)
{
    nq_u64 before = q->dequeued, at;
    struct nq_packet a;
    unsigned i, n;
    assert(!nq_frame_drop_old(q, &config, q->produced / 3, dropped));
    for (at = before; at < q->dequeued; at++) {
        struct nq_packet* p = &q->packets[at % q->size];
        assert(p->owner == NQ_DROPPED);
        for (i = 0; i < p->count; i++) {
            unsigned idx = (p->first + i) % q->size;
            assert(owners[idx] == READY);
            owners[idx] = DROP;
        }
    }
    n = nq_dropped_prefix(q, &a);
    if (n) {
        repost(q, owners, posted, credits, &a, n);
    }
}
struct latest_simulation {
    struct nq_lease q;
    unsigned char* owners;
    nq_u64* generation;
    nq_u64* tokens;
    unsigned size, credits, posted;
    nq_u64 dropped, delivered, head, tail;
};

static void complete_packet(struct latest_simulation* sim)
{
    struct nq_lease* q = &sim->q;
    unsigned bytes = config.packet_length[q->produced % 3];
    unsigned count = (bytes - 1) / q->stride + 1;
    unsigned i;

    if (sim->credits < count) {
        return;
    }
    for (i = 0; i < count; i++) {
        unsigned idx = (q->next + i) % sim->size;
        assert(sim->owners[idx] == DMA);
        sim->owners[idx] = READY;
        sim->generation[idx] = q->produced + 1;
    }
    assert(!nq_complete(q, q->next, count, bytes));
    sim->credits -= count;
}

static int take_latest_frame(struct latest_simulation* sim)
{
    struct nq_lease* q = &sim->q;
    struct qdma_npu_frame f = {0};
    nq_u64 at;
    unsigned i;

    assert(!nq_frame_peek(q, &config, q->produced / 3, &f));
    assert(f.sequence == q->produced / 3); /* latest complete, not partial */
    if (rnd() % 5 == 0) {
        return 0; /* copy fault: no APP ownership */
    }
    for (at = q->dequeued; at < q->dequeued + 3; at++) {
        struct nq_packet* p = &q->packets[at % sim->size];
        for (i = 0; i < p->count; i++) {
            unsigned idx = (p->first + i) % sim->size;
            assert(sim->owners[idx] == READY);
            sim->owners[idx] = APP;
        }
    }
    nq_frame_dequeue_commit(q, 3);
    sim->tokens[sim->tail++ % sim->size] = f.sequence;
    sim->delivered++;
    return 1;
}

static int release_oldest_frame(struct latest_simulation* sim)
{
    struct nq_lease* q = &sim->q;
    struct nq_packet a, tombstones;
    struct nq_lease after;
    unsigned skipped;

    assert(!nq_release_batch_check(q, sim->tokens[sim->head % sim->size] * 3, 3, &a));
    if (sim->head + 1 < sim->tail) {
        assert(nq_release_batch_check(q, sim->tokens[(sim->head + 1) % sim->size] * 3, 3, &tombstones) == -EAGAIN);
    }
    after = *q;
    after.released += 3;
    skipped = nq_dropped_prefix(&after, &tombstones);
    a.count += tombstones.count;
    if (rnd() % 97 == 0) {
        return 0; /* failed doorbell: transaction uncommitted */
    }
    repost(q, sim->owners, &sim->posted, &sim->credits, &a, 3 + skipped);
    sim->head++;
    return 1;
}

static void check_ownership(const struct latest_simulation* sim)
{
    const struct nq_lease* q = &sim->q;
    nq_u64 at;
    unsigned held = 0;

    assert(q->held + sim->credits == sim->size - 1);
    assert(q->released <= q->dequeued && q->dequeued <= q->produced);
    assert(q->dequeued == 3 * (sim->delivered + sim->dropped));
    /* Check every NPU-owned buffer still has its original DMA generation. */
    for (at = q->released; at < q->produced; at++) {
        const struct nq_packet* p = &q->packets[at % sim->size];
        unsigned i;

        assert(p->sequence == at + 1);
        held += p->count;
        if (p->owner != NQ_APPLICATION) {
            continue;
        }
        for (i = 0; i < p->count; i++) {
            unsigned idx = (p->first + i) % sim->size;
            assert(sim->owners[idx] == APP && sim->generation[idx] == p->sequence);
        }
    }
    assert(held == q->held);
}

static int simulate_step(struct latest_simulation* sim)
{
    unsigned action = rnd() % 5;

    if (!action) {
        complete_packet(sim);
    } else if (action == 1 || action == 2) {
        latest(&sim->q, sim->owners, &sim->posted, &sim->credits, &sim->dropped);
        if (action == 2 && nq_frame_available(&sim->q, &config, sim->q.produced / 3)) {
            return take_latest_frame(sim);
        }
    } else if (action == 3 && sim->head < sim->tail) {
        return release_oldest_frame(sim);
    }
    return 1;
}

static void simulation(unsigned size, unsigned steps)
{
    struct nq_packet* records = calloc(size, sizeof(*records));
    struct latest_simulation sim = {.size = size, .credits = size - 1, .posted = size - 1};
    unsigned step, i;

    sim.owners = calloc(size, 1);
    sim.generation = calloc(size, sizeof(*sim.generation));
    sim.tokens = calloc(size, sizeof(*sim.tokens));
    assert(records && sim.owners && sim.generation && sim.tokens);
    assert(!nq_init(&sim.q, records, size, 4096));
    assert(!nq_frame_validate(&config, sim.q.stride, size));
    for (i = 0; i < size - 1; i++) {
        sim.owners[i] = DMA;
    }
    for (step = 0; step < steps; step++) {
        if (simulate_step(&sim)) {
            check_ownership(&sim);
        }
    }
    assert(sim.dropped && sim.delivered);
    free(sim.tokens);
    free(sim.generation);
    free(sim.owners);
    free(records);
}
static void invalid_layout_is_not_dropped(void)
{
    struct nq_packet p[17];
    struct nq_lease q;
    nq_u64 dropped = 0;
    unsigned i;
    assert(!nq_init(&q, p, 17, 4096));
    for (i = 0; i < 6; i++) {
        unsigned bytes = config.packet_length[i % 3];
        if (i == 1) {
            bytes--;
        }
        assert(!nq_complete(&q, q.next, (bytes - 1) / 4096 + 1, bytes));
    }
    assert(nq_frame_drop_old(&q, &config, 2, &dropped) == -EPROTO);
    assert(!dropped && !q.dequeued && !q.released);
}
int main(void)
{
    simulation(17, 500000);
    simulation(64, 500000);
    simulation(257, 500000);
    invalid_layout_is_not_dropped();
    puts(
        "PASS: 1500000 latest-frame transitions; latest selection, held-buffer generations, READY discard, deferred "
        "ordered repost, wrap and copy/doorbell failure models");
    return 0;
}
