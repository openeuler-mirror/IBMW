/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#include <linux/mm.h>
#include <linux/slab.h>
#include "qdma_dma_memory.h"

int qdma_dma_map(struct qdma_peer_ring* p, u32 slot, struct page* page, u64 physical, u32 offset)
{
    dma_addr_t address;
    if (slot >= p->capacity || !p->dma_device) {
        return -EINVAL;
    }
    if (p->cpu_pages) {
        if (!page || offset > PAGE_SIZE || p->stride > PAGE_SIZE - offset) {
            return -EINVAL;
        }
        address = dma_map_page(p->dma_device, page, offset, p->stride, DMA_FROM_DEVICE);
    } else {
        address = dma_map_resource(p->dma_device, physical + offset, p->stride, DMA_FROM_DEVICE, 0);
    }
    if (dma_mapping_error(p->dma_device, address)) {
        return -EIO;
    }
    p->dma[slot] = address;
    return 0;
}

int qdma_dma_map_cpu_span(struct qdma_peer_ring* p, u32 slot, struct page** pages, u32 count, u32 offset)
{
    struct sg_table* table;
    struct scatterlist* sg;
    u32 i, remaining = p->stride;
    int mapped, ret;
    if (!p->cpu_sg || slot >= p->capacity || !count || offset >= PAGE_SIZE) {
        return -EINVAL;
    }
    table = &p->cpu_sg[slot];
    ret = sg_alloc_table(table, count, GFP_KERNEL);
    if (ret) {
        return ret;
    }
    for_each_sg(table->sgl, sg, count, i)
    {
        u32 bytes = min_t(u32, remaining, PAGE_SIZE - offset);
        if (!pages[i] || !bytes) {
            ret = -EINVAL;
            goto fail;
        }
        sg_set_page(sg, pages[i], bytes, offset);
        remaining -= bytes;
        offset = 0;
    }
    if (remaining) {
        ret = -EINVAL;
        goto fail;
    }
    mapped = dma_map_sg(p->dma_device, table->sgl, table->orig_nents, DMA_FROM_DEVICE);
    if (!mapped) {
        ret = -EIO;
        goto fail;
    }
    table->nents = mapped;
    /* A descriptor accepts one continuous DMA span, never disjoint pages. */
    if (mapped != 1 || sg_dma_len(table->sgl) != p->stride) {
        dev_err(p->dma_device, "Broker DDR slot %u: %u-byte buffer maps to %d DMA segments; one required\n", slot,
                p->stride, mapped);
        dma_unmap_sg(p->dma_device, table->sgl, table->orig_nents, DMA_FROM_DEVICE);
        ret = -EOPNOTSUPP;
        goto fail;
    }
    p->dma[slot] = sg_dma_address(table->sgl);
    return 0;
fail:
    sg_free_table(table);
    memset(table, 0, sizeof(*table));
    return ret;
}

void qdma_dma_sync_device(struct qdma_peer_ring* p, u32 slot)
{
    if (p->cpu_sg) {
        dma_sync_sg_for_device(p->dma_device, p->cpu_sg[slot].sgl, p->cpu_sg[slot].orig_nents, DMA_FROM_DEVICE);
    }
}

void qdma_dma_sync_cpu(struct qdma_peer_ring* p, u32 slot)
{
    if (p->cpu_sg) {
        dma_sync_sg_for_cpu(p->dma_device, p->cpu_sg[slot].sgl, p->cpu_sg[slot].orig_nents, DMA_FROM_DEVICE);
    }
}

dma_addr_t qdma_dma_get_span(const struct qdma_peer_ring* p, u32 slot)
{
    return p->dma[slot];
}

void qdma_dma_unmap(struct qdma_peer_ring* p, u32 mapped)
{
    u32 i;
    for (i = 0; i < mapped; i++) {
        if (p->cpu_sg) {
            dma_unmap_sg(p->dma_device, p->cpu_sg[i].sgl, p->cpu_sg[i].orig_nents, DMA_FROM_DEVICE);
            sg_free_table(&p->cpu_sg[i]);
            memset(&p->cpu_sg[i], 0, sizeof(p->cpu_sg[i]));
        } else if (p->cpu_pages) {
            dma_unmap_page(p->dma_device, p->dma[i], p->stride, DMA_FROM_DEVICE);
        } else {
            dma_unmap_resource(p->dma_device, p->dma[i], p->stride, DMA_FROM_DEVICE, 0);
        }
    }
}
