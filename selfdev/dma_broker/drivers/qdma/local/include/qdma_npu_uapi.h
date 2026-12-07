/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING and Linux-syscall-note files. */

#ifndef QDMA_NPU_UAPI_H
#define QDMA_NPU_UAPI_H
#include <linux/ioctl.h>
#include <linux/types.h>

#define QDMA_NPU_ABI 1U
#define QDMA_NPU_MAX_BYTES (256ULL * 1024 * 1024)
/* One open file owns one C2H queue. All reserved fields must be zero. */
enum qdma_npu_state { // NOLINT(readability-identifier-naming) Public ioctl state type.
    QDMA_NPU_EMPTY,
    QDMA_NPU_BOUND,
    QDMA_NPU_RUNNING,
    QDMA_NPU_STOPPED,
    QDMA_NPU_ERROR,
    QDMA_NPU_REMOVED
};
struct qdma_npu_bind { // NOLINT(readability-identifier-naming) Public ioctl type.
    __u32 version, qid;
    __aligned_u64 npu_va, length;                             // NOLINT(readability-identifier-naming) ioctl ABI
    __u32 stride, ring_index, buffer_index, completion_index; // NOLINT(readability-identifier-naming) ioctl ABI
    __aligned_u64 cookie;                                     /* output: unique allocation generation */
    __u32 reserved[4];
};
struct qdma_npu_packet { // NOLINT(readability-identifier-naming) Public ioctl type.
    __aligned_u64 cookie, sequence;
    __aligned_u64 offset[2];                  /* at most two spans across the descriptor ring */
    __u32 length[2];                          /* packet bytes, excluding descriptor tail slack */
    __u32 first_descriptor, descriptor_count; // NOLINT(readability-identifier-naming) ioctl ABI
    /* 0: nonblocking; maximum 60000 */
    __u32 timeout_ms; // NOLINT(readability-identifier-naming) ioctl ABI
    __u32 reserved[3];
};
struct qdma_npu_token { // NOLINT(readability-identifier-naming) Public ioctl type.
    __aligned_u64 cookie, sequence;
};
struct qdma_npu_status { // NOLINT(readability-identifier-naming) Public ioctl type.
    __u32 version, state;
    __s32 error;
    __u32 ring_slots;               // NOLINT(readability-identifier-naming) ioctl ABI
    __u32 stride, held_descriptors; // NOLINT(readability-identifier-naming) ioctl ABI
    __aligned_u64 cookie, completed, dequeued, released;
    __u32 reserved[4];
};
#define QDMA_NPU_BIND _IOWR('N', 0x80, struct qdma_npu_bind)
#define QDMA_NPU_START _IO('N', 0x81)
#define QDMA_NPU_DEQUEUE _IOWR('N', 0x82, struct qdma_npu_packet)
#define QDMA_NPU_RELEASE _IOW('N', 0x83, struct qdma_npu_token)
#define QDMA_NPU_STOP _IO('N', 0x84)
#define QDMA_NPU_UNBIND _IO('N', 0x85)
#define QDMA_NPU_QUERY _IOR('N', 0x86, struct qdma_npu_status)
/* Optional fixed-frame modes; packet ABI above stays compatible.
 * IRQ_PER_FRAME is the legacy strict IRQ-counted FIFO mode.
 * IRQ_NOTIFY | LATEST uses IRQ as notification and discards old READY frames.
 * Source must be idle and aligned to packet zero until START succeeds.
 */
#define QDMA_NPU_FRAME_MAX_PACKETS 64U
#define QDMA_NPU_FRAME_IRQ_PER_FRAME 1U
/* Latest mode: IRQ is a wakeup hint, never a frame counter. Complete fixed
 * records determine frame boundaries. Only READY frames may be discarded.
 */
#define QDMA_NPU_FRAME_LATEST 2U
#define QDMA_NPU_FRAME_IRQ_NOTIFY 4U
/* IRQ_NOTIFY alone: Broker FIFO, IRQ wakeups plus pool-return notifications.
 * Packet completions remain the sole frame boundary authority.
 */
/* Broker DDR records use packet completions, without image User IRQ gating. */
#define QDMA_NPU_FRAME_COMPLETION 8U
struct qdma_npu_frame_config {                       // NOLINT(readability-identifier-naming) Public ioctl type.
    __u32 packet_count, flags;                       // NOLINT(readability-identifier-naming) ioctl ABI
    __u32 packet_length[QDMA_NPU_FRAME_MAX_PACKETS]; // NOLINT(readability-identifier-naming) ioctl ABI
    __u32 reserved[2];
};
struct qdma_npu_frame_part { // NOLINT(readability-identifier-naming) Public ioctl type.
    __aligned_u64 offset[2];
    __u32 length[2];
    __u32 first_descriptor, descriptor_count; // NOLINT(readability-identifier-naming) ioctl ABI
};
struct qdma_npu_frame {             // NOLINT(readability-identifier-naming) Public ioctl type.
    __aligned_u64 cookie, sequence; /* sequence is local, NOT a wire frame ID */
    /* latest: last observed IRQ, not frame ID */
    __aligned_u64 irq_sequence, total_bytes;                 // NOLINT(readability-identifier-naming) ioctl ABI
    __u32 packet_count, descriptor_count, timeout_ms, flags; // NOLINT(readability-identifier-naming) ioctl ABI
    struct qdma_npu_frame_part packets[QDMA_NPU_FRAME_MAX_PACKETS];
    __u32 reserved[4];
};
#define QDMA_NPU_FRAME_CONFIG _IOW('N', 0x87, struct qdma_npu_frame_config)
#define QDMA_NPU_FRAME_DEQUEUE _IOWR('N', 0x88, struct qdma_npu_frame)
#define QDMA_NPU_FRAME_RELEASE _IOW('N', 0x89, struct qdma_npu_token)
struct qdma_npu_frame_status { // NOLINT(readability-identifier-naming) Public ioctl type.
    __u32 flags, packet_count; // NOLINT(readability-identifier-naming) ioctl ABI
    __aligned_u64 completed_frames, delivered_frames, dropped_frames; // NOLINT(readability-identifier-naming) ioctl ABI
    __aligned_u64 last_delivered, irq_count, pending_drop_packets;    // NOLINT(readability-identifier-naming) ioctl ABI
    __aligned_u64 held_packets;                                       // NOLINT(readability-identifier-naming) ioctl ABI
};
#define QDMA_NPU_FRAME_QUERY _IOR('N', 0x8a, struct qdma_npu_frame_status)
/* Optional broker backend: configure after FRAME_CONFIG, before START.
 * Pool must be owned by the same HBM allocation process. Packet/frame dequeue
 * and release are then disabled; subscribers use /dev/dma_broker instead.
 */
struct qdma_npu_broker_config { // NOLINT(readability-identifier-naming) Public ioctl type.
    __u32 pool_id, reserved;    // NOLINT(readability-identifier-naming) ioctl ABI
};
#define QDMA_NPU_BROKER_CONFIG _IOW('N', 0x8b, struct qdma_npu_broker_config)
/* Uses Owner-registered pages, never queries an IPC-import virtual address. */
struct qdma_npu_pool_bind {              // NOLINT(readability-identifier-naming) Public ioctl type.
    __u32 version, pool_id, qid, stride; // NOLINT(readability-identifier-naming) ioctl ABI
    __u32 ring_index, buffer_index, completion_index, reserved; // NOLINT(readability-identifier-naming) ioctl ABI
    __aligned_u64 cookie, bytes;
};
#define QDMA_NPU_BIND_POOL _IOWR('N', 0x8c, struct qdma_npu_pool_bind)
/* Layout binding is opt-in; the existing packet-slot ABI is unchanged. */
#define QDMA_NPU_LAYOUT_ABI 1U
#define QDMA_NPU_LAYOUT_NCHW_FP32 1U
struct qdma_npu_payload_layout {                   // NOLINT(readability-identifier-naming) Public ioctl type.
    __u32 version, kind, chunk_bytes, chunk_count; // NOLINT(readability-identifier-naming) ioctl ABI
    __u32 payload_bytes, packet_count, status_offset, status_bytes; // NOLINT(readability-identifier-naming) ioctl ABI
    __u32 packet_offset[QDMA_NPU_FRAME_MAX_PACKETS];                // NOLINT(readability-identifier-naming) ioctl ABI
};
struct qdma_npu_pool_layout_bind { // NOLINT(readability-identifier-naming) Public ioctl type.
    struct qdma_npu_pool_bind pool;
    struct qdma_npu_payload_layout layout;
};
#define QDMA_NPU_BIND_POOL_LAYOUT _IOWR('N', 0x8d, struct qdma_npu_pool_layout_bind)
#endif
