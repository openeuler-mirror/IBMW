/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#ifndef QDMA_PEER_H
#define QDMA_PEER_H
#include <linux/dma-mapping.h>
#include <linux/scatterlist.h>
#include <linux/spinlock.h>
#include <linux/wait.h>
#include "qdma_npu_lease.h"
struct qdma_npu_frame_config;
struct qdma_descq;
/* Storage belongs to the NPU session and outlives queue stop. */
struct qdma_peer_ring {
    struct qdma_broker* broker;
    dma_addr_t* dma;
    struct sg_table* cpu_sg;
    struct device* dma_device;
    bool cpu_pages;
    u32 capacity, stride;
    spinlock_t lock;
    wait_queue_head_t waitq;
    wait_queue_head_t* notify;
    struct nq_lease lease;
    u64 dropped_frames, pending_drop_packets;
    int error;
    bool stopped;
};
void qdma_peer_fail(struct qdma_peer_ring* peer, int error);
int qdma_peer_complete(struct qdma_descq* q, u32 first, u32 count, u32 bytes);
int qdma_peer_release(struct qdma_descq* q, u64 sequence);
int qdma_peer_release_batch(struct qdma_descq* q, u64 last, u32 packets);
int qdma_peer_keep_latest(struct qdma_descq* q, const struct qdma_npu_frame_config* config, u64 ready_frames);
#endif
