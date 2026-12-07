/* SPDX-License-Identifier: Apache-2.0 OR (GPL-2.0-only WITH Linux-syscall-note) */
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
#ifndef DMA_BROKER_UAPI_H
#define DMA_BROKER_UAPI_H
#include <linux/ioctl.h>
#include <linux/types.h>

#define DB_ABI 2U
#define DB_MAX_CHUNKS 64U
#define DB_MAX_PACKETS 64U
#define DB_TOPIC_BYTES 64U
#define DB_IPC_BYTES 128U

struct DbPoolConfig {
    __u32 version, poolId;
    __aligned_u64 ownerVa, allocationBytes;
    __u32 chunkBytes, chunkCount, deviceId, reserved;
    char topic[DB_TOPIC_BYTES];
    char ipcName[DB_IPC_BYTES];
    __u32 topicId, reserved2;
};
struct DbToken {
    __u32 poolId, chunkId;
    __aligned_u64 generation;
};
struct DbFrame {
    struct DbToken token;
    __aligned_u64 sequence, offset, validBytes, publishTaiNs;
    __u32 packetCount, packetStride;
    __u32 packetLength[DB_MAX_PACKETS];
    __u32 topicId, reserved;
    __aligned_u64 timestampNs, queuePushNs;
};
struct DbEndpoint {
    __u32 version, poolId, topicId, queueCapacity;
    __u32 maxHeld, reserved;
};
/* Owner-authorized process-local DMA mapping. This is not a payload allocator. */
struct DbDeviceAccess {
    __u32 version, processId, topicId, reserved;
    __aligned_u64 localVa, allocationBytes;
};
struct DbDeviceStatus {
    __u32 authorized, attached;
};
struct DbDmaStatus {
    __u32 registered, invalidated, users, reserved;
    __aligned_u64 pageSize, pageCount;
};
struct DbPoolStatus {
    __u32 poolId, total, free, loaned, published, references;
    __u32 publishers, subscribers, quarantined, minFree;
    __aligned_u64 publications, dropped;
};

/* One open file is a pool owner, publisher, subscriber or observer. TAKE is nonblocking;
 * poll() supplies readiness. RELEASE is valid only after device work ends.
 */
#define DB_CREATE _IOWR('B', 0x01, struct DbPoolConfig)
#define DB_DESTROY _IO('B', 0x02)
#define DB_SUBSCRIBE _IOWR('B', 0x03, struct DbPoolConfig)
#define DB_TAKE _IOR('B', 0x04, struct DbFrame)
#define DB_RELEASE _IOW('B', 0x05, struct DbToken)
#define DB_QUERY _IOR('B', 0x06, struct DbPoolStatus)
#define DB_LOAN _IOR('B', 0x07, struct DbToken)
#define DB_CANCEL _IOW('B', 0x08, struct DbToken)
#define DB_PUBLISH _IOW('B', 0x09, struct DbFrame)
#define DB_OPEN_PUBLISHER _IOW('B', 0x0a, struct DbEndpoint)
#define DB_OPEN_SUBSCRIBER _IOW('B', 0x0b, struct DbEndpoint)
#define DB_OPEN_OBSERVER _IOW('B', 0x0c, struct DbEndpoint)
#define DB_AUTHORIZE_DEVICE _IOW('B', 0x0d, struct DbDeviceAccess)
#define DB_REVOKE_DEVICE _IO('B', 0x0e)
#define DB_DEVICE_STATUS _IOR('B', 0x0f, struct DbDeviceStatus)
/* Owner registers its original allocation once. DB_DESTROY unregisters it. */
#define DB_REGISTER_HBM _IO('B', 0x10)
#define DB_DMA_STATUS _IOR('B', 0x11, struct DbDmaStatus)
/* Pin the Owner's writable CPU allocation for the lifetime of the pool. */
#define DB_REGISTER_CPU _IO('B', 0x12)
#endif
