/* SPDX-License-Identifier: MIT OR GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See LICENSE-MIT and COPYING in the QDMA component for terms and disclaimers. */

#ifndef QDMA_NPU_LAYOUT_H
#define QDMA_NPU_LAYOUT_H
#include "qdma_npu_uapi.h"

/* Shared validation for the kernel, SDK and hardware-free tests. */
static inline int QdmaLayoutValidateOffsets(const struct qdma_npu_payload_layout* l, __u32 stride)
{
    __u32 i;

    for (i = 0; i < QDMA_NPU_FRAME_MAX_PACKETS; ++i) {
        if (i >= l->packet_count) {
            if (l->packet_offset[i]) {
                return -EINVAL;
            }
        } else if ((l->packet_offset[i] & 127) || (__u64)l->packet_offset[i] + stride > l->chunk_bytes) {
            return -EINVAL;
        }
    }
    return l->packet_offset[l->packet_count - 1] == l->status_offset ? 0 : -EINVAL;
}

static inline int QdmaLayoutValidate(const struct qdma_npu_payload_layout* l, __u32 stride, __u64 allocationBytes)
{
    if (!l || l->version != QDMA_NPU_LAYOUT_ABI || l->kind != QDMA_NPU_LAYOUT_NCHW_FP32 || !stride ||
        l->chunk_count < 3 || l->chunk_count > 64 || !l->chunk_bytes || l->chunk_bytes % stride || !l->payload_bytes ||
        l->payload_bytes % 4 || l->payload_bytes > l->status_offset ||
        (l->status_bytes != 64 && l->status_bytes != 96) || l->status_bytes > stride || l->packet_count < 2 ||
        l->packet_count > QDMA_NPU_FRAME_MAX_PACKETS || (__u64)l->chunk_count * l->chunk_bytes > allocationBytes) {
        return -EINVAL;
    }
    return QdmaLayoutValidateOffsets(l, stride);
}

static inline int QdmaLayoutValidateFrame(const struct qdma_npu_payload_layout* l,
                                          const struct qdma_npu_frame_config* f)
{
    __u32 i, j;
    if (f->packet_count != l->packet_count || f->packet_length[f->packet_count - 1] != l->status_bytes) {
        return -EINVAL;
    }
    for (i = 0; i + 1 < f->packet_count; ++i) {
        __u64 end = (__u64)l->packet_offset[i] + f->packet_length[i];
        if (!f->packet_length[i] || end > l->payload_bytes) {
            return -EINVAL;
        }
        for (j = 0; j < i; ++j) {
            if (l->packet_offset[i] < (__u64)l->packet_offset[j] + f->packet_length[j] && l->packet_offset[j] < end) {
                return -EINVAL;
            }
        }
    }
    return 0;
}

static inline __u64 QdmaLayoutOffset(const struct qdma_npu_payload_layout* l, __u32 slot)
{
    return (__u64)(slot / l->packet_count) * l->chunk_bytes + l->packet_offset[slot % l->packet_count];
}
#endif
