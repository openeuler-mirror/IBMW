/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#ifndef SENSORHUB_CLOCK_UAPI_H
#define SENSORHUB_CLOCK_UAPI_H
#include <linux/types.h>
#include <linux/ioctl.h>
/* Matches the delivered clock ABI3. Only the independent clock3 CSR bank is used. */
struct sensorhub_clock_exchange_v2 {
    __u32 version, clock_id, seq, flags;
    __u64 host_tx_ns, fpga_rx_ns, fpga_tx_ns, host_rx_ns;
};
#define SENSORHUB_CLOCK_EXCHANGE_RAW _IOR('S', 0x53, struct sensorhub_clock_exchange_v2)
#endif
