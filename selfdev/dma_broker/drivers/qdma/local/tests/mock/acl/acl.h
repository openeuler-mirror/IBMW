/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
/* See the QDMA component's COPYING file for license terms and warranty disclaimer. */

/* Test double declarations only. NOT an Ascend ABI header. */
#ifndef QDMA_TEST_ACL_H
#define QDMA_TEST_ACL_H
#include <stddef.h>
typedef void* aclrtContext;
typedef void* aclrtStream;
typedef int aclError;
typedef enum { ACL_MEM_MALLOC_HUGE_FIRST = 0 } aclrtMemMallocPolicy;
typedef enum { ACL_MEMCPY_DEVICE_TO_HOST = 2 } aclrtMemcpyKind;
#define ACL_SUCCESS 0
aclError aclInit(const char*);
aclError aclFinalize(void);
aclError aclrtSetDevice(int);
aclError aclrtResetDevice(int);
aclError aclrtCreateContext(aclrtContext*, int);
aclError aclrtDestroyContext(aclrtContext);
aclError aclrtGetCurrentContext(aclrtContext*);
aclError aclrtMalloc(void**, size_t, aclrtMemMallocPolicy);
aclError aclrtFree(void*);
aclError aclrtMemcpy(void*, size_t, const void*, size_t, aclrtMemcpyKind);
aclError aclrtSynchronizeStream(aclrtStream);
aclError aclrtSynchronizeDevice(void);
#endif
