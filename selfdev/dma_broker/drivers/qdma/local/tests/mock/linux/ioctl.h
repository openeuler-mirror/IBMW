/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#ifdef _WIN32
#ifndef QDMA_TEST_LINUX_IOCTL
#define QDMA_TEST_LINUX_IOCTL
#define _IOC(d, t, n, s) (((unsigned long)(d) << 30) | ((unsigned long)(s) << 16) | ((t) << 8) | (n))
#define _IO(t, n) _IOC(0, t, n, 0)
#define _IOR(t, n, s) _IOC(2, t, n, sizeof(s))
#define _IOW(t, n, s) _IOC(1, t, n, sizeof(s))
#define _IOWR(t, n, s) _IOC(3, t, n, sizeof(s))
#endif
#else
#include_next <linux/ioctl.h>
#endif
