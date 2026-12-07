/* SPDX-License-Identifier: MIT OR GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See LICENSE-MIT and COPYING in the QDMA component for terms and disclaimers. */

#ifndef QDMA_NPU_SDK_H
#define QDMA_NPU_SDK_H
#include <stddef.h>
#include <stdint.h>
#include <acl/acl.h>
#include "qdma_npu_uapi.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct qdma_hbm_pool qdma_hbm_pool; // NOLINT(readability-identifier-naming): Public opaque C SDK tag.
typedef struct qdma_hbm_pool qdma_pool;
struct qdma_npu_config { // NOLINT(readability-identifier-naming): Public C SDK config tag.
    /* raw3 r0.10 image Q0-Q2 require stride=16384 (Profile 5, CSR 0xF18).
     * Generic HAL/QDMA page support does not relax this firmware contract.
     */
    uint32_t qid, stride;
    uint32_t ring_index;                // NOLINT(readability-identifier-naming): Public C SDK config field.
    uint32_t buffer_index;              // NOLINT(readability-identifier-naming): Public C SDK config field.
    uint32_t completion_index;          // NOLINT(readability-identifier-naming): Public C SDK config field.
    aclrtMemMallocPolicy malloc_policy; // NOLINT(readability-identifier-naming): Public C SDK config field.
};
/* Runtime/device/context must already be initialized by the application.
 * Each pool uses a separate control fd and a previously uncreated queue.
 * Return 0 or negative errno; no implicit device reset or model operations.
 * Serialize alloc/free/configure/start/stop against other calls for the SAME pool.
 * dequeue and release may run concurrently; free requires all calls joined.
 */
int qdma_hbm_alloc( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    const char* device, const struct qdma_npu_config* cfg, size_t bytes, qdma_hbm_pool** out);
int qdma_hbm_import( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    const char* device, const struct qdma_npu_config* cfg, void* address, size_t bytes, qdma_hbm_pool** out);
int qdma_hbm_bind_pool( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    const char* device, const struct qdma_npu_config* cfg, uint32_t poolId, qdma_hbm_pool** out);
/* Memory-neutral Broker binding. Broker owns DDR/HBM allocation and pages. */
int qdma_pool_bind( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    const char* device, const struct qdma_npu_config* cfg, uint32_t poolId, qdma_pool** out);
int qdma_pool_bind_layout( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    const char* device, const struct qdma_npu_config* cfg, uint32_t poolId,
    const struct qdma_npu_payload_layout* layout, qdma_pool** out);
int qdma_pool_configure( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_pool* pool, uint32_t poolId, const struct qdma_npu_frame_config* frame);
int qdma_pool_start(qdma_pool* pool);   // NOLINT(readability-identifier-naming): Exported C SDK symbol.
int qdma_pool_stop(qdma_pool* pool);    // NOLINT(readability-identifier-naming): Exported C SDK symbol.
int qdma_pool_unbind(qdma_pool** pool); // NOLINT(readability-identifier-naming): Exported C SDK symbol.
/* START posts the whole initial pool; RELEASE atomically requeues a packet. */
int qdma_npu_start(qdma_hbm_pool* pool); // NOLINT(readability-identifier-naming): Exported C SDK symbol.
/* Configure after alloc/import and before START. Source must remain idle at
 * packet zero until START succeeds. raw3 Q0-Q2 only.
 * IRQ_PER_FRAME: legacy FIFO mode, requires one delivered IRQ per frame.
 * IRQ_NOTIFY | LATEST: IRQ wakes reception; fixed completion records define
 * frames. Dequeue refreshes and returns the latest fully received frame at its
 * completion snapshot. Older READY frames are discarded; APP frames untouched.
 * Discarded buffers behind held frames wait for ordered reclamation. No finite
 * ring guarantees continuous reception if consumers hold frames indefinitely.
 * Frame mode forbids packet dequeue/release on this pool.
 */
int qdma_frame_configure( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_hbm_pool* pool, const struct qdma_npu_frame_config* config);
/* Return 0 owns one entire frame. On error *frame is zeroed and grants no lease.
 * Use distinct frame objects for outstanding leases. First buffer ID is
 * frame.packets[0].first_descriptor; total_bytes excludes per-packet slack.
 */
int qdma_frame_dequeue( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_hbm_pool* pool, unsigned timeoutMs, struct qdma_npu_frame* frame);
/* One atomic credit update for the entire frame. Ordered release required. */
int qdma_frame_release( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_hbm_pool* pool, const struct qdma_npu_frame* frame);
int qdma_frame_release_after_stream( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_hbm_pool* pool, const struct qdma_npu_frame* frame, aclrtStream stream);
/* Latest mode statistics. completed/dropped/delivered are FRAME counts;
 * held_packets excludes discarded records pending ordered DMA repost.
 */
int qdma_frame_query( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_hbm_pool* pool, struct qdma_npu_frame_status* status);
/* Legacy packet API; not available on a pool configured for frames. */
int qdma_buf_dequeue( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_hbm_pool* pool, unsigned timeoutMs, struct qdma_npu_packet* packet);
/* Call only after ALL consumers have completed; release in sequence order. */
int qdma_buf_release( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_hbm_pool* pool, const struct qdma_npu_packet* packet);
int qdma_buf_release_after_stream( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_hbm_pool* pool, const struct qdma_npu_packet* packet, aclrtStream stream);
int qdma_npu_query( // NOLINT(readability-identifier-naming): Exported C SDK symbol.
    qdma_hbm_pool* pool, struct qdma_npu_status* status);
int qdma_npu_stop(qdma_hbm_pool* pool); // NOLINT(readability-identifier-naming): Exported C SDK symbol.
/* On failure the object and HBM remain owned by the caller; never free early. */
int qdma_hbm_free(qdma_hbm_pool** pool);           // NOLINT(readability-identifier-naming): Exported C SDK symbol.
int qdma_npu_fd(const qdma_hbm_pool* pool);        // NOLINT(readability-identifier-naming): Exported C SDK symbol.
void* qdma_hbm_address(const qdma_hbm_pool* pool); // NOLINT(readability-identifier-naming): Exported C SDK symbol.
size_t qdma_hbm_size(const qdma_hbm_pool* pool);   // NOLINT(readability-identifier-naming): Exported C SDK symbol.
#ifdef __cplusplus
}
#endif
#endif
