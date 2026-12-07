/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

/* Explicit hardware lifecycle test. Requires source OFF and exclusive Q0-Q2. */
#define _POSIX_C_SOURCE 200809L
#include "qdma_npu.h"
#include <errno.h>
#include <pthread.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
struct waiter {
    qdma_hbm_pool* pool;
    int rc;
};
static void* wait_frame(void* data)
{
    struct waiter* w = data;
    struct qdma_npu_frame f;
    w->rc = qdma_frame_dequeue(w->pool, 2000, &f);
    return NULL;
}
static void check(int ok, const char* what, int rc)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s rc=%d\n", what, rc);
        exit(1);
    }
}

static void check_stop_wakeup(qdma_hbm_pool* pool)
{
    struct pollfd fd = {.fd = qdma_npu_fd(pool), .events = POLLIN};
    struct waiter w = {.pool = pool};
    struct timespec pause = {.tv_nsec = 20000000};
    pthread_t thread;
    int rc;

    check(poll(&fd, 1, 0) == 0, "empty poll", 0);
    check(!pthread_create(&thread, NULL, wait_frame, &w), "thread", 0);
    nanosleep(&pause, NULL);
    rc = qdma_npu_stop(pool);
    check(!rc, "STOP", rc);
    check(!pthread_join(thread, NULL) && w.rc == -ESHUTDOWN, "STOP wakes frame waiter", w.rc);
    check(poll(&fd, 1, 0) == 1 && (fd.revents & POLLHUP), "stop poll", 0);
}

static void test_session(struct qdma_npu_config* cfg, const struct qdma_npu_frame_config* layout, unsigned cycle,
                         unsigned q)
{
    qdma_hbm_pool* pool = NULL;
    struct qdma_npu_frame f;
    struct qdma_npu_packet packet;
    struct qdma_npu_frame_status fs;
    struct qdma_npu_status status;
    struct qdma_npu_token bad;
    int rc;

    cfg->qid = q;
    rc = qdma_hbm_alloc("/dev/qdma-npu-0000:01:00.0", cfg, 256U * 1024 * 1024, &pool);
    check(!rc, "HBM alloc/bind", rc);
    rc = qdma_frame_configure(pool, layout);
    check(!rc, "latest config", rc);
    rc = qdma_npu_start(pool);
    check(!rc, "START", rc);
    rc = qdma_frame_query(pool, &fs);
    check(!rc && fs.flags == layout->flags && fs.packet_count == 3 && !fs.completed_frames && !fs.delivered_frames &&
              !fs.dropped_frames && !fs.pending_drop_packets && !fs.held_packets,
          "frame query", rc);
    rc = qdma_frame_configure(pool, layout);
    check(rc == -EBUSY, "running config rejected", rc);
    rc = qdma_buf_dequeue(pool, 0, &packet);
    check(rc == -EOPNOTSUPP, "packet API rejected", rc);
    rc = qdma_frame_dequeue(pool, 0, &f);
    check(rc == -EAGAIN && !f.cookie, "nonblock/zero output", rc);
    rc = qdma_frame_dequeue(pool, 30, &f);
    check(rc == -ETIMEDOUT && !f.cookie, "timeout/zero output", rc);
    rc = qdma_npu_query(pool, &status);
    check(!rc, "pool query", rc);
    bad.cookie = status.cookie + 1;
    bad.sequence = 1;
    rc = ioctl(qdma_npu_fd(pool), QDMA_NPU_FRAME_RELEASE, &bad);
    check(rc == -1 && errno == ESTALE, "stale token", rc);
    check_stop_wakeup(pool);
    rc = qdma_hbm_free(&pool);
    check(!rc && !pool, "UNBIND/free", rc);
    printf("PASS latest lifecycle cycle=%u Q%u ring=%u\n", cycle, q, status.ring_slots);
}

int main(void)
{
    struct qdma_npu_config cfg = {.stride = 16384,
                                  .ring_index = 15,
                                  .buffer_index = 15,
                                  .completion_index = 15,
                                  .malloc_policy = ACL_MEM_MALLOC_HUGE_FIRST};
    struct qdma_npu_frame_config layout = {.packet_count = 3,
                                           .flags = QDMA_NPU_FRAME_LATEST | QDMA_NPU_FRAME_IRQ_NOTIFY,
                                           .packet_length = {4096, 8192, 123}};
    aclrtContext ctx;
    unsigned cycle, q;
    setbuf(stdout, NULL);
    check(aclInit(NULL) == ACL_SUCCESS, "aclInit", 0);
    check(aclrtSetDevice(0) == ACL_SUCCESS, "device", 0);
    check(aclrtCreateContext(&ctx, 0) == ACL_SUCCESS, "context", 0);
    for (cycle = 0; cycle < 3; cycle++) {
        for (q = 0; q < 3; q++) {
            test_session(&cfg, &layout, cycle, q);
        }
    }
    check(aclrtDestroyContext(ctx) == ACL_SUCCESS, "context destroy", 0);
    check(aclrtResetDevice(0) == ACL_SUCCESS, "device context release", 0);
    check(aclFinalize() == ACL_SUCCESS, "finalize", 0);
    puts("PASS latest hardware lifecycle: 9 HBM sessions; source stayed OFF");
    return 0;
}
