/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

/* Fault-inject the real SDK source; no device or CANN installation required. */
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
static int test_open(const char*, int, ...);
static int test_close(int);
int test_ioctl(int, unsigned long, ...);
#define open test_open
#define close test_close
#define ioctl test_ioctl
#include "../sdk/qdma_npu.c"
#undef open
#undef close
#undef ioctl

static int frees, closes, releases, bound, fail_bind, fail_unbind, fail_free, fail_sync;
static int frame_releases, frame_configs, fail_frame;
static int pool_binds, broker_configs, fail_config, starts, stops;
static aclrtContext ctx = (void*)(uintptr_t)1;
static int test_open(const char* path, int flags, ...)
{
    (void)path;
    (void)flags;
    return 42;
}
static int test_close(int fd)
{
    assert(fd == 42);
    closes++;
    return 0;
}
static int test_frame_ioctl(unsigned long op, void* arg)
{
    switch (op) {
        case QDMA_NPU_FRAME_CONFIG: {
            const struct qdma_npu_frame_config* f = arg;
            assert(f->packet_count == 3 ||
                   (f->packet_count == 1 && f->packet_length[0] == 160 && f->flags == QDMA_NPU_FRAME_COMPLETION));
            if (fail_config) {
                errno = EINVAL;
                return -1;
            }
            frame_configs++;
            break;
        }
        case QDMA_NPU_FRAME_DEQUEUE: {
            struct qdma_npu_frame* f = arg;
            assert(f->timeout_ms == 123 && !f->reserved[0] && !f->flags);
            if (fail_frame) {
                errno = ETIMEDOUT;
                return -1;
            }
            f->cookie = 99;
            f->sequence = 1;
            f->packet_count = 3;
            break;
        }
        case QDMA_NPU_FRAME_RELEASE:
            assert(((struct qdma_npu_token*)arg)->cookie == 99);
            assert(((struct qdma_npu_token*)arg)->sequence == 1);
            frame_releases++;
            break;
        case QDMA_NPU_FRAME_QUERY: {
            struct qdma_npu_frame_status* s = arg;
            assert(!s->held_packets && !s->flags);
            s->flags = QDMA_NPU_FRAME_IRQ_NOTIFY | QDMA_NPU_FRAME_LATEST;
            s->completed_frames = 9;
            s->dropped_frames = 7;
            break;
        }
        default:
            break;
    }
    return 0;
}

static int test_pool_bind(struct qdma_npu_pool_bind* b)
{
    assert(b->version == QDMA_NPU_ABI && b->pool_id == 7);
    assert(b->qid == 3 && b->stride == 4096 && b->buffer_index == 0);
    if (fail_bind) {
        errno = EPERM;
        return -1;
    }
    b->cookie = 99;
    b->bytes = 32768;
    bound = 1;
    pool_binds++;
    return 0;
}

int test_ioctl(int fd, unsigned long op, ...)
{
    va_list va;
    void* arg;
    assert(fd == 42);
    va_start(va, op);
    arg = va_arg(va, void*);
    va_end(va);
    switch (op) {
        case QDMA_NPU_BIND:
            if (fail_bind) {
                errno = EPERM;
                return -1;
            }
            ((struct qdma_npu_bind*)arg)->cookie = 99;
            bound = 1;
            break;
        case QDMA_NPU_BIND_POOL:
            return test_pool_bind(arg);
        case QDMA_NPU_BROKER_CONFIG:
            assert(((struct qdma_npu_broker_config*)arg)->pool_id == 7);
            broker_configs++;
            break;
        case QDMA_NPU_START:
            starts++;
            break;
        case QDMA_NPU_STOP:
            stops++;
            break;
        case QDMA_NPU_UNBIND:
            if (fail_unbind) {
                errno = EBUSY;
                return -1;
            }
            bound = 0;
            break;
        case QDMA_NPU_RELEASE:
            assert(((struct qdma_npu_token*)arg)->cookie == 99);
            releases++;
            break;
        default:
            return test_frame_ioctl(op, arg);
    }
    return 0;
}
aclError aclrtGetCurrentContext(aclrtContext* out)
{
    *out = ctx;
    return 0;
}
aclError aclrtMalloc(void** p, size_t n, aclrtMemMallocPolicy policy)
{
    (void)policy;
    *p = malloc(n);
    return *p ? 0 : 1;
}
aclError aclrtFree(void* p)
{
    assert(!bound); /* allocation MUST outlive driver unbind */
    if (fail_free) {
        return 1;
    }
    free(p);
    frees++;
    return 0;
}
aclError aclrtSynchronizeStream(aclrtStream stream)
{
    (void)stream;
    return fail_sync ? 1 : 0;
}
static void check_alloc_and_packet_release(const struct qdma_npu_config* cfg, qdma_hbm_pool** p)
{
    struct qdma_npu_packet packet = {.cookie = 99, .sequence = 1};
    _Static_assert(sizeof(struct qdma_npu_bind) == 64, "bind ABI");
    _Static_assert(sizeof(struct qdma_npu_packet) == 64, "packet ABI");
    _Static_assert(sizeof(struct qdma_npu_status) == 72, "status ABI");
    fail_bind = 1;
    assert(qdma_hbm_alloc("test", cfg, 4096, p) == -EPERM && !*p);
    assert(frees == 1 && closes == 1);
    fail_bind = 0;
    assert(!qdma_hbm_alloc("test", cfg, 4096, p));
    fail_unbind = 1;
    assert(qdma_hbm_free(p) == -EBUSY && *p && bound);
    assert(frees == 1 && closes == 1);
    packet.cookie = 98;
    assert(qdma_buf_release(*p, &packet) == -ESTALE && !releases);
    packet.cookie = 99;
    fail_sync = 1;
    assert(qdma_buf_release_after_stream(*p, &packet, NULL) == -EIO && !releases);
    fail_sync = 0;
    ctx = (void*)(uintptr_t)2;
    assert(qdma_buf_release_after_stream(*p, &packet, NULL) == -EXDEV && !releases);
    assert(qdma_hbm_free(p) == -EXDEV && bound);
    ctx = (void*)(uintptr_t)1;
    assert(!qdma_buf_release_after_stream(*p, &packet, NULL) && releases == 1);
}

static void check_frame_calls(qdma_hbm_pool* p, const struct qdma_npu_frame_config* layout)
{
    struct qdma_npu_frame frame;
    struct qdma_npu_frame_status fs;

    assert(qdma_frame_configure(p, NULL) == -EINVAL);
    assert(!qdma_frame_configure(p, layout) && frame_configs == 1);
    memset(&fs, 0xff, sizeof(fs));
    assert(!qdma_frame_query(p, &fs) && fs.completed_frames == 9 && fs.dropped_frames == 7);
    assert(qdma_frame_query(p, NULL) == -EINVAL);
    memset(&frame, 0xff, sizeof(frame));
    fail_frame = 1;
    assert(qdma_frame_dequeue(p, 123, &frame) == -ETIMEDOUT && !frame.cookie);
    fail_frame = 0;
    assert(!qdma_frame_dequeue(p, 123, &frame) && frame.packet_count == 3);
    frame.cookie = 98;
    assert(qdma_frame_release(p, &frame) == -ESTALE && !frame_releases);
    frame.cookie = 99;
    fail_sync = 1;
    assert(qdma_frame_release_after_stream(p, &frame, NULL) == -EIO && !frame_releases);
    fail_sync = 0;
    ctx = (void*)(uintptr_t)2;
    assert(qdma_frame_release_after_stream(p, &frame, NULL) == -EXDEV && !frame_releases);
    ctx = (void*)(uintptr_t)1;
    assert(!qdma_frame_release_after_stream(p, &frame, NULL) && frame_releases == 1);
}

static void check_free_and_import(const struct qdma_npu_config* cfg, qdma_hbm_pool** p)
{
    void* imported;

    fail_unbind = 0;
    fail_free = 1;
    assert(qdma_hbm_free(p) == -EIO && *p && !bound);
    assert(frees == 1 && closes == 1);
    fail_free = 0;
    assert(!qdma_hbm_free(p) && !*p && frees == 2 && closes == 2);
    imported = malloc(4096);
    assert(!qdma_hbm_import("test", cfg, imported, 4096, p));
    assert(!qdma_hbm_free(p) && frees == 2); /* borrowed allocation */
    free(imported);
}

static void check_cpu_broker(struct qdma_npu_config* cfg, struct qdma_npu_frame_config* layout, qdma_hbm_pool** p)
{
    /* CPU Broker binding must work without a CANN context or allocation. */
    ctx = NULL;
    cfg->qid = 3;
    cfg->stride = 4096;
    cfg->buffer_index = 0;
    assert(qdma_pool_bind("test", cfg, 0, p) == -EINVAL);
    fail_bind = 1;
    assert(qdma_pool_bind("test", cfg, 7, p) == -EPERM && !*p);
    fail_bind = 0;
    assert(!qdma_pool_bind("test", cfg, 7, p) && pool_binds == 1);
    assert(qdma_hbm_size(*p) == 32768 && !qdma_hbm_address(*p));
    memset(layout, 0, sizeof(*layout));
    layout->packet_count = 1;
    layout->packet_length[0] = 160;
    layout->flags = QDMA_NPU_FRAME_COMPLETION;
    fail_config = 1;
    assert(qdma_pool_configure(*p, 7, layout) == -EINVAL && !broker_configs);
    fail_config = 0;
    assert(!qdma_pool_configure(*p, 7, layout) && broker_configs == 1);
    assert(!qdma_pool_start(*p) && starts == 1);
    assert(!qdma_pool_stop(*p) && stops == 1);
    fail_unbind = 1;
    assert(qdma_pool_unbind(p) == -EBUSY && *p && bound);
    fail_unbind = 0;
    assert(!qdma_pool_unbind(p) && !*p && frees == 2);
}

int main(void)
{
    struct qdma_npu_config cfg = {0};
    struct qdma_npu_frame_config layout = {
        .packet_count = 3, .flags = QDMA_NPU_FRAME_IRQ_PER_FRAME, .packet_length = {4096, 8192, 123}};
    qdma_hbm_pool* p = NULL;

    check_alloc_and_packet_release(&cfg, &p);
    check_frame_calls(p, &layout);
    check_free_and_import(&cfg, &p);
    check_cpu_broker(&cfg, &layout, &p);
    puts("PASS: SDK ABI, import ownership, failure rollback, busy free, stream/context guards, retryable free");
    return 0;
}
