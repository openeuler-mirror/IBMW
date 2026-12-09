/* SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
#ifndef DMA_BROKER_KERNEL_H
#define DMA_BROKER_KERNEL_H
#include <uapi/dma_broker.h>
#include <linux/wait.h>
struct db_pool;
struct page;
enum db_dma_memory_type { DB_DMA_HBM = 1, DB_DMA_CPU = 2 };
struct db_dma_view {
    __u64 owner_va, bytes, page_size, page_count;
    const __u64* physical_pages;
    enum db_dma_memory_type memory_type;
    struct page* const * cpu_pages;
};
/* Only an owner-authorized process may acquire registered pages. Release after
 * DMA unmap; invalidation callback storage stays alive until release returns.
 */
struct db_pool* db_dma_acquire(__u32 pool_id, struct db_dma_view* view, void (*invalidate)(void*), void* data);
void db_dma_release(struct db_pool* pool);
/* QDMA owns DMA mappings, not chunk lifecycle. Acquire checks the authorized
 * process and range. detach is permitted only after queue DMA is quiescent.
 */
struct db_pool* db_publisher_attach(__u32 pool_id, __u64 va, __u64 bytes, struct DbPoolConfig* config);
void db_publisher_detach(struct db_pool* pool);
int db_chunk_loan(struct db_pool* pool, struct DbToken* token);
int db_chunk_cancel(struct db_pool* pool, const struct DbToken* token);
int db_chunk_publish(struct db_pool* pool, const struct DbFrame* frame);
int db_chunk_publish_timed(struct db_pool* pool, const struct DbFrame* frame, u64* first_queue_raw_ns);
/* Borrowed waitqueue: caller retains an attached pool until finish_wait().
 * Snapshot the sequence BEFORE servicing DMA, then prepare/check/wait.
 */
wait_queue_head_t* db_pool_available_waitqueue(struct db_pool* pool);
__u64 db_pool_available_sequence(struct db_pool* pool);
#endif
