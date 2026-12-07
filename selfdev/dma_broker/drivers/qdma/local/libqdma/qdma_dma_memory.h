/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#ifndef QDMA_DMA_MEMORY_H
#define QDMA_DMA_MEMORY_H
#include "qdma_peer.h"
struct page;
int qdma_dma_map(struct qdma_peer_ring* peer, u32 slot, struct page* page, u64 physical, u32 offset);
int qdma_dma_map_cpu_span(struct qdma_peer_ring* peer, u32 slot, struct page** pages, u32 count, u32 offset);
void qdma_dma_sync_device(struct qdma_peer_ring* peer, u32 slot);
void qdma_dma_sync_cpu(struct qdma_peer_ring* peer, u32 slot);
dma_addr_t qdma_dma_get_span(const struct qdma_peer_ring* peer, u32 slot);
void qdma_dma_unmap(struct qdma_peer_ring* peer, u32 mapped);
#endif
