/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#ifndef QDMA_BROKER_H
#define QDMA_BROKER_H
struct qdma_descq;
struct qdma_peer_ring;
struct qdma_broker;
struct qdma_npu_frame_config;
struct qdma_npu_payload_layout;
struct qdma_broker_wake {
    u64 irq_sequence, irq_tai_ns, worker_tai_ns;
    u64 irq_raw_ns, worker_raw_ns;
    const char* reason;
};
#ifdef QDMA_BROKER_ENABLED
#include <kernel/dma_broker.h>
int qdma_broker_attach(struct qdma_peer_ring*, u32, u64, u64, const struct qdma_npu_frame_config*,
                       const struct qdma_npu_payload_layout*);
void qdma_broker_detach(struct qdma_peer_ring*);
int qdma_broker_prepare(struct qdma_descq*);
int qdma_broker_complete(struct qdma_descq*, u32, u32, u32);
int qdma_broker_service(struct qdma_descq*, const struct qdma_broker_wake*);
wait_queue_head_t* qdma_broker_available_waitqueue(struct qdma_peer_ring*);
u64 qdma_broker_available_sequence(struct qdma_peer_ring*);
bool qdma_broker_partial_frame(struct qdma_peer_ring*);
u32 qdma_broker_initial_credits(struct qdma_peer_ring*);
#else
static inline int qdma_broker_prepare(struct qdma_descq* q)
{
    return 0;
}
static inline int qdma_broker_complete(struct qdma_descq* q, u32 f, u32 n, u32 b)
{
    return -EOPNOTSUPP;
}
static inline u32 qdma_broker_initial_credits(struct qdma_peer_ring* p)
{
    return 0;
}
#endif
#endif
