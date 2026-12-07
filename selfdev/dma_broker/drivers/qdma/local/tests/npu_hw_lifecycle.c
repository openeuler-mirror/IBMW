/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#define _POSIX_C_SOURCE 200809L
#include "qdma_npu.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <pthread.h>
#include <poll.h>
#include <time.h>

struct waiter {
    qdma_hbm_pool* pool;
    int rc;
};
static void* wait_packet(void* arg)
{
    struct waiter* w = arg;
    struct qdma_npu_packet p;
    w->rc = qdma_buf_dequeue(w->pool, 2000, &p);
    return NULL;
}

static void check(int ok, const char* what, int rc)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s rc=%d (%s)\n", what, rc, rc < 0 ? strerror(-rc) : "unexpected");
        exit(1);
    }
}

static void check_stop_wakeup(qdma_hbm_pool* p, const struct qdma_npu_status* st)
{
    struct qdma_npu_token bad = {.cookie = st->cookie + 1, .sequence = 1};
    struct pollfd fd = {.fd = qdma_npu_fd(p), .events = POLLIN};
    struct waiter w = {.pool = p};
    struct timespec pause = {.tv_nsec = 20000000};
    pthread_t t;
    int rc;

    rc = ioctl(fd.fd, QDMA_NPU_RELEASE, &bad);
    check(rc == -1 && errno == ESTALE, "kernel stale cookie", rc);
    check(poll(&fd, 1, 0) == 0, "empty poll", 0);
    check(!pthread_create(&t, NULL, wait_packet, &w), "waiter create", 0);
    nanosleep(&pause, NULL);
    rc = qdma_npu_stop(p);
    check(!rc, "STOP", rc);
    check(!pthread_join(t, NULL), "waiter join", 0);
    check(w.rc == -ESHUTDOWN, "STOP wakes DEQUEUE", w.rc);
    check(poll(&fd, 1, 0) == 1 && (fd.revents & POLLHUP), "stopped poll HUP", 0);
}

static void test_session(struct qdma_npu_config* c, unsigned cycle, unsigned q, size_t* total)
{
    qdma_hbm_pool *p = NULL, *alias = NULL;
    struct qdma_npu_status st;
    struct qdma_npu_packet packet;
    size_t free_after;
    int rc;

    c->qid = q;
    rc = qdma_hbm_alloc("/dev/qdma-npu-0000:01:00.0", c, 256U * 1024 * 1024, &p);
    check(rc == 0, "HBM alloc/register", rc);
    rc = qdma_npu_query(p, &st);
    check(!rc && st.state == QDMA_NPU_BOUND, "BOUND", rc);
    c->qid = (q + 1) % 3;
    rc = qdma_hbm_import("/dev/qdma-npu-0000:01:00.0", c, qdma_hbm_address(p), qdma_hbm_size(p), &alias);
    check(rc == -EBUSY && !alias, "overlap rejected", rc);
    rc = qdma_npu_start(p);
    check(!rc, "START", rc);
    rc = qdma_npu_start(p);
    check(rc == -EINVAL, "duplicate START rejected", rc);
    rc = qdma_npu_query(p, &st);
    printf("QUERY state=%u ring=%u error=%d completed=%llu stride=%u\n", st.state, st.ring_slots, st.error,
           (unsigned long long)st.completed, st.stride);
    check(!rc && st.state == QDMA_NPU_RUNNING && st.ring_slots > 1 && st.ring_slots <= 16384 && st.error == 0,
          "RUNNING/ring", rc);
    rc = qdma_buf_dequeue(p, 0, &packet);
    check(rc == -EAGAIN, "empty nonblock", rc);
    rc = qdma_buf_dequeue(p, 30, &packet);
    check(rc == -ETIMEDOUT, "empty timeout", rc);
    check_stop_wakeup(p, &st);
    rc = qdma_npu_query(p, &st);
    check(!rc && st.state == QDMA_NPU_STOPPED && !st.held_descriptors, "STOPPED", rc);
    rc = qdma_npu_start(p);
    check(rc == -EINVAL, "terminal STOP", rc);
    rc = qdma_hbm_free(&p);
    check(!rc && !p, "unbind/free", rc);
    check(aclrtGetMemInfo(ACL_HBM_MEM, &free_after, total) == ACL_SUCCESS, "memory info", 0);
    printf("PASS cycle=%u Q%u alloc overlap start timeout stale-cookie stop-wakeup poll free; free_hbm=%zu\n", cycle, q,
           free_after);
}

int main(void)
{
    aclrtContext ctx;
    struct qdma_npu_config c = {.stride = 16384,
                                .ring_index = 15,
                                .buffer_index = 15,
                                .completion_index = 15,
                                .malloc_policy = ACL_MEM_MALLOC_HUGE_FIRST};
    unsigned cycle, q;
    size_t free_before, total;
    setbuf(stdout, NULL);
    check(aclInit(NULL) == ACL_SUCCESS, "aclInit", 0);
    check(aclrtSetDevice(0) == ACL_SUCCESS, "device", 0);
    check(aclrtCreateContext(&ctx, 0) == ACL_SUCCESS, "context", 0);
    check(aclrtGetMemInfo(ACL_HBM_MEM, &free_before, &total) == ACL_SUCCESS, "memory info", 0);
    printf("MEMORY baseline_free=%zu total=%zu\n", free_before, total);
    for (cycle = 0; cycle < 3; cycle++) {
        for (q = 0; q < 3; q++) {
            test_session(&c, cycle, q, &total);
        }
    }
    check(aclrtDestroyContext(ctx) == ACL_SUCCESS, "destroy context", 0);
    check(aclrtResetDevice(0) == ACL_SUCCESS, "release device context", 0);
    check(aclFinalize() == ACL_SUCCESS, "finalize", 0);
    puts("PASS hardware lifecycle 9 sessions");
    return 0;
}
