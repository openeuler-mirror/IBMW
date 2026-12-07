/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "qdma_npu_layout.h"

int main(void)
{
    struct qdma_npu_payload_layout l = {0}, broken;
    struct qdma_npu_frame_config f = {0};
    unsigned int block, row = 0, ch, rows[] = {4, 16, 16, 16, 16, 16, 16, 16, 10};
    l.version = 1;
    l.kind = 1;
    l.chunk_bytes = 655360;
    l.chunk_count = 8;
    l.payload_bytes = 602112;
    l.packet_count = f.packet_count = 28;
    l.status_offset = 606208;
    l.status_bytes = 64;
    for (block = 0; block < 9; ++block) {
        for (ch = 0; ch < 3; ++ch) {
            unsigned int packet = block * 3 + ch;
            l.packet_offset[packet] = ch * 200704 + (49 + row) * 896;
            f.packet_length[packet] = rows[block] * 896;
        }
        row += rows[block];
    }
    l.packet_offset[27] = 606208;
    f.packet_length[27] = 64;
    assert(!QdmaLayoutValidate(&l, 16384, 8ULL * 655360));
    assert(!QdmaLayoutValidateFrame(&l, &f));
    assert(QdmaLayoutOffset(&l, 28) == 655360 + 43904);
    assert(QdmaLayoutOffset(&l, 7 * 28 + 27) == 7ULL * 655360 + 606208);
    broken = l;
    broken.packet_offset[6] = broken.packet_offset[0];
    assert(QdmaLayoutValidateFrame(&broken, &f) == -EINVAL);
    broken = l;
    broken.packet_offset[63] = 128;
    assert(QdmaLayoutValidate(&broken, 16384, 8ULL * 655360) == -EINVAL);
    broken = l;
    broken.chunk_bytes = 622591;
    assert(QdmaLayoutValidate(&broken, 16384, 8ULL * 655360) == -EINVAL);
    broken = l;
    broken.status_offset = 1;
    assert(QdmaLayoutValidate(&broken, 16384, 8ULL * 655360) == -EINVAL);
    assert(QdmaLayoutValidate(&l, 16384, 655360) == -EINVAL);
    f.packet_length[27] = 96;
    assert(QdmaLayoutValidateFrame(&l, &f) == -EINVAL);
    puts("PASS NCHW layout: offsets, cross-page destination, chunk bounds and overlap rejection");
    return 0;
}
