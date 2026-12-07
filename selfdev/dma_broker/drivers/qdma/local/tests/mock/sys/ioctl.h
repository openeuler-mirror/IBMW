/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

#ifdef _WIN32
int ioctl(int fd, unsigned long request, ...);
#else
#include_next <sys/ioctl.h>
#endif
