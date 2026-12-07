/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#define ESTALE 116
#endif
#include "qdma_npu_frame.h"

static struct nq_packet storage[16];
static struct nq_lease q;
static struct qdma_npu_frame frame;
static struct qdma_npu_frame_config config = {
    .packet_count = 3, .flags = QDMA_NPU_FRAME_IRQ_PER_FRAME, .packet_length = {4096, 8192, 123}};
static void reset(void)
{
    memset(storage, 0, sizeof(storage));
    assert(!nq_init(&q, storage, 16, 4096));
}
static void packet(unsigned bytes)
{
    assert(!nq_complete(&q, q.next, (bytes - 1) / q.stride + 1, bytes));
}
static int peek(unsigned irqs)
{
    memset(&frame, 0, sizeof(frame));
    return nq_frame_peek(&q, &config, irqs, &frame);
}
static void complete_frame(void)
{
    packet(4096);
    packet(8192);
    packet(123);
}
static void release_frame(unsigned sequence)
{
    struct nq_packet aggregate;
    assert(!nq_release_batch_check(&q, sequence * 3, 3, &aggregate));
    assert(aggregate.count == 4);
    q.held -= aggregate.count;
    q.released += 3;
}
static void test_config_validation(void)
{
    struct qdma_npu_frame_config bad;
    _Static_assert(sizeof(struct qdma_npu_frame_config) == 272, "config ABI");
    _Static_assert(sizeof(struct qdma_npu_frame_part) == 32, "part ABI");
    _Static_assert(sizeof(struct qdma_npu_frame) == 2112, "frame ABI");
    assert(!nq_frame_validate(&config, 4096, 5));
    assert(nq_frame_validate(&config, 4096, 4) == -ENOSPC);
    bad = config;
    bad.flags = 0;
    assert(nq_frame_validate(&bad, 4096, 16) == -EINVAL);
    bad = (struct qdma_npu_frame_config){.packet_count = 1, .flags = QDMA_NPU_FRAME_COMPLETION, .packet_length = {160}};
    assert(!nq_frame_validate(&bad, 4096, 8));
    bad.flags |= QDMA_NPU_FRAME_IRQ_NOTIFY;
    assert(nq_frame_validate(&bad, 4096, 8) == -EINVAL);
    bad.flags = QDMA_NPU_FRAME_IRQ_NOTIFY;
    assert(!nq_frame_validate(&bad, 4096, 8));
    bad.flags |= QDMA_NPU_FRAME_IRQ_PER_FRAME;
    assert(nq_frame_validate(&bad, 4096, 8) == -EINVAL);
    bad = config;
    bad.packet_length[3] = 1;
    assert(nq_frame_validate(&bad, 4096, 16) == -EINVAL);
    bad = config;
    bad.packet_length[0] = 65536;
    assert(nq_frame_validate(&bad, 4096, 64) == -EINVAL);
    bad = config;
    bad.packet_length[0] = 0;
    assert(nq_frame_validate(&bad, 4096, 64) == -EINVAL);
    bad = config;
    bad.packet_count = 65;
    assert(nq_frame_validate(&bad, 4096, 128) == -EINVAL);
}

static void test_irq_and_ordered_release(void)
{
    struct nq_packet aggregate;
    unsigned i;

    reset();
    assert(peek(1) == -EAGAIN); /* IRQ before DMA */
    packet(4096);
    packet(8192);
    assert(peek(1) == -EAGAIN && !q.dequeued); /* partial frame */
    packet(123);
    assert(peek(0) == -EAGAIN && !q.dequeued); /* DMA before IRQ */
    assert(!peek(1) && frame.sequence == 1 && frame.total_bytes == 12411);
    assert(frame.descriptor_count == 4 && frame.packets[2].length[0] == 123);
    /* A failed userspace copy does not commit or change the next frame. */
    assert(!peek(1) && frame.sequence == 1 && q.dequeued == 0);
    nq_frame_dequeue_commit(&q, 3);
    packet(4096); /* next frame already partly present */
    assert(peek(2) == -EAGAIN);
    packet(8192);
    packet(123);
    assert(peek(1) == -EAGAIN); /* one IRQ cannot authorize two frames */
    assert(!peek(2) && frame.sequence == 2);
    assert(nq_release_batch_check(&q, 6, 3, &aggregate) == -EINVAL);
    nq_frame_dequeue_commit(&q, 3);
    assert(nq_release_batch_check(&q, 6, 3, &aggregate) == -EAGAIN);
    assert(q.held == 8 && !q.released);
    release_frame(1);
    assert(nq_release_batch_check(&q, 3, 3, &aggregate) == -ESTALE);
    release_frame(2);
    assert(!q.held && q.released == q.dequeued);
    /* Repeated records wrap both descriptor and packet rings. */
    for (i = 3; i < 10003; i++) {
        complete_frame();
        assert(!peek(i));
        nq_frame_dequeue_commit(&q, 3);
        release_frame(i);
    }
}

static void test_wrap_length_and_capacity(void)
{
    /* A multi-descriptor packet itself crosses the HBM ring end. */
    reset();
    q.next = 14;
    complete_frame();
    assert(!peek(1));
    assert(frame.packets[1].offset[0] == 15 * 4096);
    assert(frame.packets[1].length[0] == 4096);
    assert(frame.packets[1].offset[1] == 0 && frame.packets[1].length[1] == 4096);
    assert(frame.packets[2].offset[0] == 4096);
    /* Wrong length is an error; never search ahead and silently realign. */
    reset();
    packet(4096);
    packet(8191);
    packet(123);
    assert(peek(1) == -EPROTO && !q.dequeued && q.held == 4);
    /* Holding an entire frame prevents those descriptors being overwritten. */
    reset();
    complete_frame();
    assert(!peek(1));
    nq_frame_dequeue_commit(&q, 3);
    complete_frame();
    complete_frame();
    packet(4096);
    packet(8192);
    assert(q.held == 15);
    assert(nq_complete(&q, q.next, 1, 123) == -EOVERFLOW);
    assert(storage[0].sequence == 1);
    release_frame(1);
    packet(123);
    assert(!peek(2) && frame.sequence == 2);
}

int main(void)
{
    test_config_validation();
    test_irq_and_ordered_release();
    test_wrap_length_and_capacity();
    puts("PASS: fixed frame IRQ gating, partials, length errors, wrap, capacity, ownership, ordered batch release");
    return 0;
}
