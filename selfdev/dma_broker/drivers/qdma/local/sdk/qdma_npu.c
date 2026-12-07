/* SPDX-License-Identifier: MIT OR GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See LICENSE-MIT and COPYING in the QDMA component for terms and disclaimers. */

#define _GNU_SOURCE
#include "qdma_npu.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "qdma_npu_layout.h"

struct qdma_hbm_pool {
    int fd, allocated, bound;
    void* address;
    size_t bytes;
    uint64_t cookie;
    aclrtContext context;
};
static int CallIoctl(qdma_hbm_pool* p, unsigned long cmd, void* arg)
{
    if (!p || p->fd < 0) {
        return -EINVAL;
    }
    return ioctl(p->fd, cmd, arg) < 0 ? -errno : 0;
}
static int ContextMatches(qdma_hbm_pool* p)
{
    aclrtContext current;
    if (aclrtGetCurrentContext(&current) != ACL_SUCCESS) {
        return -EIO;
    }
    return current == p->context ? 0 : -EXDEV;
}
int qdma_hbm_import(const char* device, const struct qdma_npu_config* cfg, void* address, size_t bytes,
                    qdma_hbm_pool** out)
{
    struct qdma_npu_bind bind = {0};
    qdma_hbm_pool* p;
    int ret;
    if (!out || !cfg || !device || !address || !bytes || bytes > QDMA_NPU_MAX_BYTES) {
        return -EINVAL;
    }
    *out = NULL;
    p = calloc(1, sizeof(*p));
    if (!p) {
        return -ENOMEM;
    }
    p->fd = -1;
    if (aclrtGetCurrentContext(&p->context) != ACL_SUCCESS || !p->context) {
        free(p);
        return -EINVAL;
    }
    p->fd = open(device, O_RDWR | O_CLOEXEC);
    if (p->fd < 0) {
        ret = -errno;
        free(p);
        return ret;
    }
    bind.version = QDMA_NPU_ABI;
    bind.qid = cfg->qid;
    bind.npu_va = (uintptr_t)address;
    bind.length = bytes;
    bind.stride = cfg->stride;
    bind.ring_index = cfg->ring_index;
    bind.buffer_index = cfg->buffer_index;
    bind.completion_index = cfg->completion_index;
    ret = CallIoctl(p, QDMA_NPU_BIND, &bind);
    if (ret) {
        close(p->fd); /* BIND never starts DMA */
        free(p);
        return ret;
    }
    p->address = address;
    p->bytes = bytes;
    p->cookie = bind.cookie;
    p->bound = 1;
    *out = p;
    return 0;
}
int qdma_hbm_alloc(const char* device, const struct qdma_npu_config* cfg, size_t bytes, qdma_hbm_pool** out)
{
    void* address = NULL;
    int ret;
    if (!out || !cfg || !device || !bytes || bytes > QDMA_NPU_MAX_BYTES) {
        return -EINVAL;
    }
    *out = NULL;
    if (aclrtMalloc(&address, bytes, cfg->malloc_policy) != ACL_SUCCESS) {
        return -ENOMEM;
    }
    ret = qdma_hbm_import(device, cfg, address, bytes, out);
    if (ret) {
        aclrtFree(address);
        return ret;
    }
    (*out)->allocated = 1;
    return 0;
}
int qdma_pool_bind(const char* device, const struct qdma_npu_config* cfg, uint32_t poolId, qdma_pool** out)
{
    struct qdma_npu_pool_bind bind = {0};
    qdma_hbm_pool* p;
    int ret;
    if (!device || !cfg || !out || !poolId) {
        return -EINVAL;
    }
    *out = NULL;
    p = calloc(1, sizeof(*p));
    if (!p) {
        return -ENOMEM;
    }
    p->fd = open(device, O_RDWR | O_CLOEXEC);
    if (p->fd < 0) {
        ret = -errno;
        free(p);
        return ret;
    }
    bind.version = QDMA_NPU_ABI;
    bind.pool_id = poolId;
    bind.qid = cfg->qid;
    bind.stride = cfg->stride;
    bind.ring_index = cfg->ring_index;
    bind.buffer_index = cfg->buffer_index;
    bind.completion_index = cfg->completion_index;
    ret = CallIoctl(p, QDMA_NPU_BIND_POOL, &bind);
    if (ret) {
        close(p->fd);
        free(p);
        return ret;
    }
    p->bytes = bind.bytes;
    p->cookie = bind.cookie;
    p->bound = 1;
    *out = p;
    return 0;
}
int qdma_hbm_bind_pool(const char* device, const struct qdma_npu_config* cfg, uint32_t poolId, qdma_hbm_pool** out)
{
    return qdma_pool_bind(device, cfg, poolId, out);
}
int qdma_pool_bind_layout(const char* device, const struct qdma_npu_config* cfg, uint32_t poolId,
                          const struct qdma_npu_payload_layout* layout, qdma_pool** out)
{
    struct qdma_npu_pool_layout_bind bind = {0};
    qdma_pool* p;
    int ret;
    if (!device || !cfg || !poolId || !out || !layout) {
        return -EINVAL;
    }
    *out = NULL;
    ret = QdmaLayoutValidate(layout, cfg->stride, QDMA_NPU_MAX_BYTES);
    if (ret) {
        return ret;
    }
    p = calloc(1, sizeof(*p));
    if (!p) {
        return -ENOMEM;
    }
    p->fd = open(device, O_RDWR | O_CLOEXEC);
    if (p->fd < 0) {
        ret = -errno;
        free(p);
        return ret;
    }
    bind.pool.version = QDMA_NPU_ABI;
    bind.pool.pool_id = poolId;
    bind.pool.qid = cfg->qid;
    bind.pool.stride = cfg->stride;
    bind.pool.ring_index = cfg->ring_index;
    bind.pool.buffer_index = cfg->buffer_index;
    bind.pool.completion_index = cfg->completion_index;
    bind.layout = *layout;
    ret = CallIoctl(p, QDMA_NPU_BIND_POOL_LAYOUT, &bind);
    if (ret) {
        close(p->fd);
        free(p);
        return ret;
    }
    p->bytes = bind.pool.bytes;
    p->cookie = bind.pool.cookie;
    p->bound = 1;
    *out = p;
    return 0;
}
int qdma_pool_configure(qdma_pool* pool, uint32_t poolId, const struct qdma_npu_frame_config* frame)
{
    struct qdma_npu_broker_config binding = {poolId, 0};
    int ret;
    if (!poolId || !frame) {
        return -EINVAL;
    }
    ret = qdma_frame_configure(pool, frame);
    return ret ? ret : CallIoctl(pool, QDMA_NPU_BROKER_CONFIG, &binding);
}
int qdma_pool_start(qdma_pool* pool)
{
    return qdma_npu_start(pool);
}
int qdma_pool_stop(qdma_pool* pool)
{
    return qdma_npu_stop(pool);
}
int qdma_pool_unbind(qdma_pool** pool)
{
    return qdma_hbm_free(pool);
}
int qdma_npu_start(qdma_hbm_pool* pool)
{
    return CallIoctl(pool, QDMA_NPU_START, NULL);
}
int qdma_frame_configure(qdma_hbm_pool* pool, const struct qdma_npu_frame_config* config)
{
    if (!config) {
        return -EINVAL;
    }
    return CallIoctl(pool, QDMA_NPU_FRAME_CONFIG, (void*)config);
}
int qdma_frame_query(qdma_hbm_pool* pool, struct qdma_npu_frame_status* status)
{
    if (!status) {
        return -EINVAL;
    }
    memset(status, 0, sizeof(*status));
    return CallIoctl(pool, QDMA_NPU_FRAME_QUERY, status);
}
int qdma_frame_dequeue(qdma_hbm_pool* pool, unsigned timeoutMs, struct qdma_npu_frame* frame)
{
    int ret;
    if (!frame) {
        return -EINVAL;
    }
    memset(frame, 0, sizeof(*frame));
    frame->timeout_ms = timeoutMs;
    ret = CallIoctl(pool, QDMA_NPU_FRAME_DEQUEUE, frame);
    /* Driver may copy metadata and then observe a fatal error before commit.
     * A failed call grants no ownership; do not expose a plausible frame token.
     */
    if (ret) {
        memset(frame, 0, sizeof(*frame));
    }
    return ret;
}
int qdma_frame_release(qdma_hbm_pool* pool, const struct qdma_npu_frame* frame)
{
    struct qdma_npu_token token;
    if (!pool || !frame || !pool->bound || frame->cookie != pool->cookie) {
        return -ESTALE;
    }
    token.cookie = frame->cookie;
    token.sequence = frame->sequence;
    return CallIoctl(pool, QDMA_NPU_FRAME_RELEASE, &token);
}
int qdma_frame_release_after_stream(qdma_hbm_pool* pool, const struct qdma_npu_frame* frame, aclrtStream stream)
{
    int ret;
    if (!pool || !frame) {
        return -EINVAL;
    }
    if (!pool->bound || frame->cookie != pool->cookie) {
        return -ESTALE;
    }
    ret = ContextMatches(pool);
    if (ret) {
        return ret;
    }
    if (aclrtSynchronizeStream(stream) != ACL_SUCCESS) {
        return -EIO;
    }
    return qdma_frame_release(pool, frame);
}
int qdma_buf_dequeue(qdma_hbm_pool* pool, unsigned timeoutMs, struct qdma_npu_packet* packet)
{
    if (!packet) {
        return -EINVAL;
    }
    memset(packet, 0, sizeof(*packet));
    packet->timeout_ms = timeoutMs;
    return CallIoctl(pool, QDMA_NPU_DEQUEUE, packet);
}
int qdma_buf_release(qdma_hbm_pool* pool, const struct qdma_npu_packet* packet)
{
    struct qdma_npu_token token;
    if (!pool || !packet || !pool->bound || packet->cookie != pool->cookie) {
        return -ESTALE;
    }
    token.cookie = packet->cookie;
    token.sequence = packet->sequence;
    return CallIoctl(pool, QDMA_NPU_RELEASE, &token);
}
int qdma_buf_release_after_stream(qdma_hbm_pool* pool, const struct qdma_npu_packet* packet, aclrtStream stream)
{
    int ret;
    if (!pool || !packet) {
        return -EINVAL;
    }
    ret = ContextMatches(pool);
    if (ret) {
        return ret;
    }
    if (aclrtSynchronizeStream(stream) != ACL_SUCCESS) {
        return -EIO; /* keep the lease; a failed wait is not completion */
    }
    return qdma_buf_release(pool, packet);
}
int qdma_npu_query(qdma_hbm_pool* pool, struct qdma_npu_status* status)
{
    if (!status) {
        return -EINVAL;
    }
    memset(status, 0, sizeof(*status));
    return CallIoctl(pool, QDMA_NPU_QUERY, status);
}
int qdma_npu_stop(qdma_hbm_pool* pool)
{
    return CallIoctl(pool, QDMA_NPU_STOP, NULL);
}
int qdma_hbm_free(qdma_hbm_pool** pool)
{
    qdma_hbm_pool* p;
    int ret;
    if (!pool || !(p = *pool)) {
        return -EINVAL;
    }
    if (p->allocated) {
        ret = ContextMatches(p);
        if (ret) {
            return ret;
        }
    }
    if (p->bound) {
        ret = CallIoctl(p, QDMA_NPU_UNBIND, NULL);
        if (ret) {
            return ret;
        }
        p->bound = 0;
    }
    if (p->allocated && aclrtFree(p->address) != ACL_SUCCESS) {
        return -EIO; /* retain object so freeing the allocation can be retried */
    }
    close(p->fd);
    free(p);
    *pool = NULL;
    return 0;
}
int qdma_npu_fd(const qdma_hbm_pool* pool)
{
    return pool ? pool->fd : -1;
}
void* qdma_hbm_address(const qdma_hbm_pool* pool)
{
    return pool ? pool->address : NULL;
}
size_t qdma_hbm_size(const qdma_hbm_pool* pool)
{
    return pool ? pool->bytes : 0;
}
