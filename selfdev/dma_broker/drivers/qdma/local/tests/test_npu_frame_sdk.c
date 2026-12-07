/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

/* Real SDK + shared lease/frame logic, with a simulated ioctl backend.
 * This tests the application contract, not IRQ hardware, kernel locking or PCIe.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#ifdef _WIN32
#ifndef ESTALE
#define ESTALE 116
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#endif
static int mock_open(const char*, int, ...);
static int mock_close(int);
static int mock_ioctl(int, unsigned long, ...);
#define open mock_open
#define close mock_close
#define ioctl mock_ioctl
#include "../sdk/qdma_npu.c"
#undef open
#undef close
#undef ioctl
#include "qdma_npu_frame.h"

static struct nq_packet records[16];
static struct nq_lease lease;
static struct qdma_npu_frame_config layout;
static unsigned state, error, irq_frames, doorbells, doorbell_attempts;
static int bound, copy_fault, doorbell_fault, sync_fault;
static unsigned cookie = 10, freed;
static int mock_open(const char* path, int flags, ...)
{
    (void)path;
    (void)flags;
    return 42;
}
static int mock_close(int fd)
{
    assert(fd == 42 && !bound);
    return 0;
}

static int mock_frame_dequeue(struct qdma_npu_frame* f)
{
    unsigned timeout = f->timeout_ms;
    int ret = error ? -(int)error : nq_frame_peek(&lease, &layout, irq_frames, f);

    if (ret == -EAGAIN && timeout) {
        ret = -ETIMEDOUT;
    }
    if (ret == -EPROTO) {
        error = EPROTO;
    }
    if (ret) {
        return ret;
    }
    f->cookie = cookie;
    f->irq_sequence = f->sequence;
    if (copy_fault) {
        return -EFAULT;
    }
    nq_frame_dequeue_commit(&lease, layout.packet_count);
    return 0;
}

static int mock_frame_release(const struct qdma_npu_token* t)
{
    struct nq_packet aggregate;
    int ret;

    if (t->cookie != cookie) {
        return -ESTALE;
    }
    if (error && state == QDMA_NPU_RUNNING) {
        return -(int)error;
    }
    ret = nq_release_batch_check(&lease, t->sequence * layout.packet_count, layout.packet_count, &aggregate);
    if (ret) {
        return ret;
    }
    if (state == QDMA_NPU_RUNNING) {
        doorbell_attempts++;
        if (doorbell_fault) {
            error = EIO;
            return -EIO;
        }
        doorbells++;
    }
    lease.released += layout.packet_count;
    lease.held -= aggregate.count;
    return 0;
}

static int mock_dispatch_ioctl(unsigned long cmd, void* arg)
{
    int ret = 0;
    switch (cmd) {
        case QDMA_NPU_BIND:
            assert(!bound);
            assert(!nq_init(&lease, records, 16, 4096));
            memset(&layout, 0, sizeof(layout));
            irq_frames = error = 0;
            bound = 1;
            state = QDMA_NPU_BOUND;
            ((struct qdma_npu_bind*)arg)->cookie = ++cookie;
            break;
        case QDMA_NPU_FRAME_CONFIG:
            ret = state != QDMA_NPU_BOUND ? -EBUSY : nq_frame_validate(arg, lease.stride, lease.size);
            if (!ret) {
                layout = *(struct qdma_npu_frame_config*)arg;
            }
            break;
        case QDMA_NPU_START:
            assert(bound && state == QDMA_NPU_BOUND && layout.packet_count);
            state = QDMA_NPU_RUNNING;
            break;
        case QDMA_NPU_FRAME_DEQUEUE:
            ret = mock_frame_dequeue(arg);
            break;
        case QDMA_NPU_FRAME_RELEASE:
            ret = mock_frame_release(arg);
            break;
        case QDMA_NPU_DEQUEUE:
        case QDMA_NPU_RELEASE:
            ret = -EOPNOTSUPP;
            break;
        case QDMA_NPU_STOP:
            state = QDMA_NPU_STOPPED;
            break;
        case QDMA_NPU_UNBIND:
            if (lease.dequeued != lease.released) {
                ret = -EBUSY;
                break;
            }
            bound = 0;
            break;
        default:
            assert(0);
    }
    return ret;
}

static int mock_ioctl(int fd, unsigned long cmd, ...)
{
    va_list args;
    void* arg;
    assert(fd == 42);
    va_start(args, cmd);
    arg = va_arg(args, void*);
    va_end(args);
    int ret = mock_dispatch_ioctl(cmd, arg);
    if (ret) {
        errno = -ret;
        return -1;
    }
    return 0;
}
aclError aclrtGetCurrentContext(aclrtContext* out)
{
    *out = (void*)(uintptr_t)1;
    return ACL_SUCCESS;
}
aclError aclrtMalloc(void** out, size_t bytes, aclrtMemMallocPolicy policy)
{
    (void)policy;
    *out = malloc(bytes);
    return *out ? ACL_SUCCESS : 1;
}
aclError aclrtFree(void* address)
{
    assert(!bound);
    free(address);
    freed++;
    return ACL_SUCCESS;
}
aclError aclrtSynchronizeStream(aclrtStream stream)
{
    (void)stream;
    return sync_fault ? 1 : ACL_SUCCESS;
}
static void receive_packet(unsigned bytes)
{
    assert(!nq_complete(&lease, lease.next, (bytes - 1) / lease.stride + 1, bytes));
}
static int zero_frame(const struct qdma_npu_frame* f)
{
    const unsigned char* bytes = (const unsigned char*)f;
    size_t i;
    for (i = 0; i < sizeof(*f); i++) {
        if (bytes[i]) {
            return 0;
        }
    }
    return 1;
}
static void take_frames(qdma_hbm_pool* pool, struct qdma_npu_frame* first, struct qdma_npu_frame* second)
{
    struct qdma_npu_packet packet;

    receive_packet(4096);
    receive_packet(8192);
    receive_packet(123);
    assert(qdma_frame_dequeue(pool, 1, first) == -ETIMEDOUT && zero_frame(first));
    assert(lease.dequeued == 0 && lease.held == 4);
    irq_frames++;
    copy_fault = 1;
    assert(qdma_frame_dequeue(pool, 0, first) == -EFAULT && zero_frame(first));
    assert(!lease.dequeued); /* SDK clears a copied-but-uncommitted token. */
    copy_fault = 0;
    assert(!qdma_frame_dequeue(pool, 0, first));
    assert(first->sequence == 1 && first->total_bytes == 12411 && first->descriptor_count == 4);
    assert(qdma_buf_dequeue(pool, 0, &packet) == -EOPNOTSUPP);
    irq_frames++;
    receive_packet(4096);
    receive_packet(8192);
    assert(qdma_frame_dequeue(pool, 0, second) == -EAGAIN && zero_frame(second));
    receive_packet(123);
    assert(!qdma_frame_dequeue(pool, 0, second) && second->sequence == 2);
}

static void test_frame_lifecycle(const struct qdma_npu_config* cfg, const struct qdma_npu_frame_config* fc)
{
    struct qdma_npu_frame first, second;
    qdma_hbm_pool* pool = NULL;

    assert(!qdma_hbm_alloc("mock", cfg, 16 * 4096, &pool));
    assert(!qdma_frame_configure(pool, fc));
    assert(!qdma_npu_start(pool));
    assert(qdma_frame_configure(pool, fc) == -EBUSY);
    take_frames(pool, &first, &second);
    assert(qdma_frame_release(pool, &second) == -EAGAIN && !doorbells);
    assert(qdma_hbm_free(&pool) == -EBUSY && pool && !freed);
    sync_fault = 1;
    assert(qdma_frame_release_after_stream(pool, &first, NULL) == -EIO);
    assert(!doorbells && lease.held == 8 && lease.released == 0);
    sync_fault = 0;
    assert(!qdma_frame_release_after_stream(pool, &first, NULL));
    assert(doorbells == 1 && lease.held == 4 && lease.released == 3);
    assert(qdma_frame_release(pool, &first) == -ESTALE);
    doorbell_fault = 1;
    assert(qdma_frame_release(pool, &second) == -EIO);
    assert(doorbell_attempts == 2 && doorbells == 1 && lease.held == 4 && lease.released == 3);
    assert(qdma_frame_release(pool, &second) == -EIO && doorbell_attempts == 2);
    assert(!qdma_npu_stop(pool));
    assert(!qdma_frame_release(pool, &second));
    assert(!lease.held && doorbells == 1 && lease.released == 6);
    assert(!qdma_hbm_free(&pool) && !pool && freed == 1);
}

static void test_wrong_length(const struct qdma_npu_config* cfg, const struct qdma_npu_frame_config* fc)
{
    struct qdma_npu_frame first;
    qdma_hbm_pool* pool = NULL;

    /* A wrong length never becomes an application-owned frame. */
    assert(!qdma_hbm_alloc("mock", cfg, 16 * 4096, &pool));
    assert(!qdma_frame_configure(pool, fc));
    assert(!qdma_npu_start(pool));
    irq_frames = 1;
    receive_packet(4096);
    receive_packet(8191);
    receive_packet(123);
    assert(qdma_frame_dequeue(pool, 0, &first) == -EPROTO && zero_frame(&first));
    assert(!lease.dequeued);
    assert(!qdma_npu_stop(pool));
    assert(!qdma_hbm_free(&pool) && freed == 2);
}

int main(void)
{
    struct qdma_npu_config cfg = {.stride = 4096};
    struct qdma_npu_frame_config fc = {
        .packet_count = 3, .flags = QDMA_NPU_FRAME_IRQ_PER_FRAME, .packet_length = {4096, 8192, 123}};

    test_frame_lifecycle(&cfg, &fc);
    test_wrong_length(&cfg, &fc);
    puts(
        "PASS: SDK frame lifecycle with simulated ioctl; IRQ/partial/error gating, copy failure, stream failure, "
        "ordered whole-frame release, uncertain doorbell and stop cleanup");
    return 0;
}
