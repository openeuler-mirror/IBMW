/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#define _POSIX_C_SOURCE 200809L
#include "qdma_npu.h"
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static unsigned checks;
static void ck(int yes, const char* name, int rc)
{
    if (!yes) {
        fprintf(stderr, "FAIL %s rc=%d\n", name, rc);
        exit(1);
    }
    ++checks;
    printf("PASS %s rc=%d\n", name, rc);
}
struct waiter {
    qdma_hbm_pool* p;
    int rc;
};
static void* waiter(void* arg)
{
    struct waiter* w = arg;
    struct qdma_npu_frame f;
    w->rc = qdma_frame_dequeue(w->p, 60000, &f);
    return NULL;
}
static void check_rejected_strides(const char* dev, const struct qdma_npu_config* cfg, qdma_hbm_pool** second)
{
    for (unsigned q = 0; q < 3; q++) {
        for (unsigned n = 0; n < 4; n++) {
            const unsigned strides[] = {4096, 8192, 32768, 65536};
            struct qdma_npu_config rejected = *cfg;
            rejected.qid = q;
            rejected.stride = strides[n];
            rejected.buffer_index = n == 0 ? 0 : n == 1 ? 13 : 15;
            int rc = qdma_hbm_alloc(dev, &rejected, 2U * 1024 * 1024, second);
            ck(rc == -EOPNOTSUPP && !*second, "raw3 unsupported stride rejected before queue creation", rc);
        }
    }
}

static void check_invalid_configs(qdma_hbm_pool* p, const struct qdma_npu_frame_config* good)
{
    struct qdma_npu_frame_config bad;
    int rc;

    for (unsigned mode = 0; mode < 8; mode++) {
        if (mode == 1 || mode == 6) {
            continue;
        }
        bad = *good;
        bad.flags = mode;
        rc = qdma_frame_configure(p, &bad);
        ck(rc == -EINVAL, "invalid flags", rc);
    }
    bad = *good;
    bad.packet_count = 65;
    rc = qdma_frame_configure(p, &bad);
    ck(rc == -EINVAL, "N greater than 64", rc);
    bad = *good;
    bad.packet_count = 0;
    rc = qdma_frame_configure(p, &bad);
    ck(rc == -EINVAL, "N zero", rc);
    bad = *good;
    bad.packet_length[0] = 0;
    rc = qdma_frame_configure(p, &bad);
    ck(rc == -EINVAL, "zero length", rc);
    bad = *good;
    bad.packet_length[0] = 65536;
    rc = qdma_frame_configure(p, &bad);
    ck(rc == -EINVAL, "length overflow", rc);
    bad = *good;
    bad.packet_length[63] = 1;
    rc = qdma_frame_configure(p, &bad);
    ck(rc == -EINVAL, "unused length", rc);
    bad = *good;
    bad.reserved[0] = 1;
    rc = qdma_frame_configure(p, &bad);
    ck(rc == -EINVAL, "reserved field", rc);
}

static void check_cross_process(qdma_hbm_pool* p)
{
    pid_t pid = fork();
    ck(pid >= 0, "fork", 0);
    if (!pid) {
        struct qdma_npu_status st;
        int rc = ioctl(qdma_npu_fd(p), QDMA_NPU_QUERY, &st);
        _exit(rc == -1 && errno == EXDEV ? 0 : 1);
    }
    int status;
    ck(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "cross-process ioctl EXDEV",
       0);
}

static void check_running(qdma_hbm_pool* p, const struct qdma_npu_frame_config* good)
{
    struct qdma_npu_status st;
    struct qdma_npu_frame f;
    struct qdma_npu_packet packet;
    int rc;

    rc = qdma_frame_configure(p, good);
    ck(!rc, "valid config after negatives", rc);
    rc = qdma_npu_start(p);
    ck(!rc, "start", rc);
    rc = qdma_npu_query(p, &st);
    ck(!rc && st.ring_slots == 512 && st.stride == 16384, "actual ring", rc);
    rc = qdma_frame_configure(p, good);
    ck(rc == -EBUSY, "running reconfigure", rc);
    rc = qdma_buf_dequeue(p, 0, &packet);
    ck(rc == -EOPNOTSUPP, "reject packet API", rc);
    memset(&f, 0x55, sizeof(f));
    rc = qdma_frame_dequeue(p, 60001, &f);
    ck(rc == -EINVAL && !f.cookie && !f.sequence, "invalid timeout clears output", rc);
    rc = qdma_frame_dequeue(p, 0, &f);
    ck(rc == -EAGAIN, "empty nonblock", rc);
    rc = qdma_frame_dequeue(p, 20, &f);
    ck(rc == -ETIMEDOUT, "empty timeout", rc);
}

static void check_stop_waiters(qdma_hbm_pool* p)
{
    struct waiter ws[4];
    pthread_t threads[4];
    for (unsigned i = 0; i < 4; i++) {
        ws[i] = (struct waiter){p, 0};
        ck(!pthread_create(&threads[i], NULL, waiter, &ws[i]), "create blocked waiter", 0);
    }
    struct timespec delay = {.tv_nsec = 100000000};
    nanosleep(&delay, NULL);
    int rc = qdma_npu_stop(p);
    ck(!rc, "stop with four waiters", rc);
    for (unsigned i = 0; i < 4; i++) {
        ck(!pthread_join(threads[i], NULL), "join waiter", 0);
        ck(ws[i].rc == -ESHUTDOWN, "waiter wakes ESHUTDOWN", ws[i].rc);
    }
    rc = qdma_npu_start(p);
    ck(rc == -EINVAL, "stopped restart rejected", rc);
}

static void run_abrupt_case(qdma_hbm_pool* p, const struct qdma_npu_frame_config* good)
{
    int rc = qdma_frame_configure(p, good);
    ck(!rc, "abrupt config", rc);
    rc = qdma_npu_start(p);
    ck(!rc, "abrupt start idle", rc);
    puts("ABRUPT_READY");
    for (;;) {
        pause();
    }
}

int main(int argc, char** argv)
{
    const char* dev = "/dev/qdma-npu-0000:01:00.0";
    aclrtContext ctx, other;
    qdma_hbm_pool *p = NULL, *second = NULL;
    struct qdma_npu_config cfg = {.qid = 0,
                                  .stride = 16384,
                                  .ring_index = 6,
                                  .buffer_index = 15,
                                  .completion_index = 6,
                                  .malloc_policy = ACL_MEM_MALLOC_HUGE_FIRST};
    struct qdma_npu_frame_config good = {.packet_count = 28, .flags = 6};
    int rc;
    setbuf(stdout, NULL);
    ck(aclInit(NULL) == ACL_SUCCESS, "init", 0);
    ck(aclrtSetDevice(0) == ACL_SUCCESS, "device", 0);
    ck(aclrtCreateContext(&ctx, 0) == ACL_SUCCESS, "context", 0);
    for (unsigned i = 0; i < 28; i++) {
        good.packet_length[i] = i < 3 ? 3584 : i < 24 ? 14336 : i < 27 ? 8960 : 64;
    }
    check_rejected_strides(dev, &cfg, &second);
    rc = qdma_hbm_alloc(dev, &cfg, 8U * 1024 * 1024, &p);
    ck(!rc, "exact-size alloc", rc);
    if (argc > 1 && !strcmp(argv[1], "--abrupt")) {
        run_abrupt_case(p, &good);
    }
    check_invalid_configs(p, &good);
    rc = qdma_hbm_import(dev, &cfg, qdma_hbm_address(p), qdma_hbm_size(p), &second);
    ck(rc < 0 && !second, "duplicate queue", rc);
    cfg.qid = 1;
    rc = qdma_hbm_import(dev, &cfg, qdma_hbm_address(p), qdma_hbm_size(p), &second);
    ck(rc == -EBUSY && !second, "overlapping HBM cross Q", rc);
    cfg.qid = 0;
    check_cross_process(p);
    ck(aclrtCreateContext(&other, 0) == ACL_SUCCESS, "other context", 0);
    rc = qdma_hbm_free(&p);
    ck(rc == -EXDEV && p, "wrong context free retains", rc);
    ck(aclrtSetCurrentContext(ctx) == ACL_SUCCESS, "restore context", 0);
    check_running(p, &good);
    check_stop_waiters(p);
    rc = qdma_hbm_free(&p);
    ck(!rc && !p, "free", rc);
    ck(aclrtDestroyContext(other) == ACL_SUCCESS, "other context destroy", 0);
    ck(aclrtSetCurrentContext(ctx) == ACL_SUCCESS, "restore context before destroy", 0);
    ck(aclrtDestroyContext(ctx) == ACL_SUCCESS, "context destroy", 0);
    ck(aclrtResetDevice(0) == ACL_SUCCESS, "reset", 0);
    ck(aclFinalize() == ACL_SUCCESS, "finalize", 0);
    printf("IDLE_CHECKS_PASSED %u\n", checks);
    return 0;
}
