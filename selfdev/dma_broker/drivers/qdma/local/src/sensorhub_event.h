/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#ifndef __SENSORHUB_QDMA_EVENT_H__
#define __SENSORHUB_QDMA_EVENT_H__

#include <linux/types.h>
#include <linux/wait.h>

struct pci_dev;
struct sensorhub_qdma_event_ctx;

#define SENSORHUB_QDMA_EVENT_ABI_VERSION 2U
/* Five success hints, then shared PL/PF error hint. Counts are NOT records. */
#define SENSORHUB_QDMA_PAIR_IRQ_COUNT 6
#define SENSORHUB_QDMA_SUCCESS_IRQ_COUNT 5

#define SENSORHUB_QDMA_IRQ_TS_ABI_VERSION 1U
#define SENSORHUB_QDMA_IRQ_TS_F_MONOTONIC_SAMPLED (1U << 0)
#define SENSORHUB_QDMA_IRQ_TS_F_TAI_SAMPLED (1U << 1)

struct sensorhub_qdma_event_snapshot_v2 {
    __u32 version;
    __u32 changed_mask;
    __u64 irq_count[SENSORHUB_QDMA_PAIR_IRQ_COUNT];
};

/*
 * One record for each V0..V4 interrupt delivered to the host driver.
 * TAI_SAMPLED means CLOCK_TAI was sampled; it does not prove PTP lock.
 */
struct sensorhub_qdma_irq_timestamp_v1 {
    __u32 version;
    __u16 vector;
    __u16 flags;
    __u64 irq_sequence;
    __u64 irq_monotonic_ns;
    __u64 irq_tai_ns;
    __u64 dropped_events;
};

struct sensorhub_qdma_event_ctx* sensorhub_qdma_event_create(struct pci_dev* pdev);
int sensorhub_qdma_event_register(struct sensorhub_qdma_event_ctx* ctx, int clock_bar);
void sensorhub_qdma_event_mark_removed(struct sensorhub_qdma_event_ctx* ctx);
void sensorhub_qdma_event_release_owner(struct sensorhub_qdma_event_ctx* ctx);
/* NPU worker only; caller joins worker before releasing the event owner. */
u64 sensorhub_qdma_event_count(struct sensorhub_qdma_event_ctx* ctx, u32 vector);
wait_queue_head_t* sensorhub_qdma_event_waitqueue(struct sensorhub_qdma_event_ctx* ctx);
bool sensorhub_qdma_event_removed(struct sensorhub_qdma_event_ctx* ctx);
void sensorhub_qdma_event_latest(struct sensorhub_qdma_event_ctx* ctx, u32 vector,
                                 struct sensorhub_qdma_irq_timestamp_v1* record);
void sensorhub_qdma_event_latest_raw(struct sensorhub_qdma_event_ctx* ctx, u32 vector,
                                     struct sensorhub_qdma_irq_timestamp_v1* record, u64* raw_ns);
int sensorhub_qdma_event_wait(struct sensorhub_qdma_event_ctx* ctx, u32 vector, u64 seen, unsigned int timeout_ms);

void sensorhub_qdma_event_user_irq(unsigned long dev_hndl, int irq_index, unsigned long uld);

#endif /* __SENSORHUB_QDMA_EVENT_H__ */
