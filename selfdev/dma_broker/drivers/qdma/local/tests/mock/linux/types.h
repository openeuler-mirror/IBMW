/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

/* Windows-only test compatibility. Linux tests use the system UAPI. */
#ifdef _WIN32
#ifndef QDMA_TEST_LINUX_TYPES
#define QDMA_TEST_LINUX_TYPES
#include <stdint.h>
typedef uint32_t __u32;
typedef int32_t __s32;
#define __aligned_u64 uint64_t __attribute__((aligned(8)))
#endif
#else
#include_next <linux/types.h>
#endif
