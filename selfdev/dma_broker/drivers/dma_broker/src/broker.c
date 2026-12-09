// SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-only
/* Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame. */
#include <linux/capability.h>
#include <linux/compat.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/cred.h>
#include <linux/mutex.h>
#include <linux/overflow.h>
#include <linux/poll.h>
#include <linux/pid.h>
#include <linux/sched/mm.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>
#include <kernel/dma_broker.h>
#ifdef DB_ASCEND_P2P
#include <ascend_kernel_hal.h>
#endif

#define DB_SUBSCRIBERS 1024
#define DB_QUEUE 64
enum db_state { DB_FREE, DB_LOANED, DB_PUBLISHED, DB_QUARANTINED };
struct db_chunk {
    u64 generation;
    u32 references;
    enum db_state state;
};
struct db_subscriber {
    struct DbFrame queue[DB_QUEUE];
    u32 head, count;
    u64 held[DB_MAX_CHUNKS];
    wait_queue_head_t wait;
    u32 topic_id, capacity, max_held, held_count;
};
struct db_pool {
    struct list_head node;
    struct kref ref;
    struct mm_struct* mm;
    struct mm_struct* device_mm;
    u64 device_va;
    spinlock_t lock;
    wait_queue_head_t available_wait;
    atomic64_t available_sequence;
    struct DbPoolConfig config;
    struct db_chunk chunks[DB_MAX_CHUNKS];
    struct db_subscriber* subscribers[DB_SUBSCRIBERS];
    u32 publishers;
    u64 publications, dropped;
    bool orphan;
    kuid_t uid;
    u32 users;
    u32 free_count, min_free;
    struct mutex dma_lock, callback_lock;
    atomic_t dma_invalid;
    u32 dma_users;
    struct db_dma_view dma_view;
    void (*invalidate)(void*);
    void* invalidate_data;
#ifdef DB_ASCEND_P2P
    struct p2p_page_table* dma_pages;
#endif
};
struct db_file {
    struct db_pool* pool;
    struct db_subscriber* subscriber;
    struct mutex lock;
    bool publisher;
    bool observer;
    u32 topic_id;
    u64 loans[DB_MAX_CHUNKS];
};
static DEFINE_MUTEX(pools_lock);
static LIST_HEAD(pools);
static u32 next_pool;
static void pool_free(struct kref* ref);

static void pool_available_changed(struct db_pool* p)
{
    atomic64_inc(&p->available_sequence);
    wake_up_interruptible(&p->available_wait);
}
wait_queue_head_t* db_pool_available_waitqueue(struct db_pool* p)
{
    return &p->available_wait;
}
EXPORT_SYMBOL_GPL(db_pool_available_waitqueue);
u64 db_pool_available_sequence(struct db_pool* p)
{
    return atomic64_read(&p->available_sequence);
}
EXPORT_SYMBOL_GPL(db_pool_available_sequence);

#ifdef DB_ASCEND_P2P
static void dma_invalidated(void* data)
{
    struct db_pool* p = data;
    unsigned long flags;
    u32 i;
    atomic_set(&p->dma_invalid, 1);
    pool_available_changed(p);
    mutex_lock(&p->callback_lock);
    if (p->invalidate) {
        p->invalidate(p->invalidate_data);
    }
    mutex_unlock(&p->callback_lock);
    spin_lock_irqsave(&p->lock, flags);
    for (i = 0; i < DB_SUBSCRIBERS; i++) {
        if (p->subscribers[i]) {
            wake_up_interruptible(&p->subscribers[i]->wait);
        }
    }
    spin_unlock_irqrestore(&p->lock, flags);
}
#endif

static int unregister_dma(struct db_pool* p)
{
    int ret = 0;
    mutex_lock(&p->dma_lock);
    if (p->dma_users) {
        ret = -EBUSY;
        goto out;
    }
#ifdef DB_ASCEND_P2P
    if (p->dma_pages) {
        ret = hal_kernel_p2p_put_pages(p->dma_pages);
        if (ret) {
            ret = ret < 0 ? ret : -EIO;
            goto out;
        }
        p->dma_pages = NULL;
    }
#endif
    if (p->dma_view.cpu_pages) {
        unpin_user_pages_dirty_lock((struct page**)p->dma_view.cpu_pages, p->dma_view.page_count, true);
        kvfree(p->dma_view.cpu_pages);
    }
    kvfree(p->dma_view.physical_pages);
    memset(&p->dma_view, 0, sizeof(p->dma_view));
out:
    mutex_unlock(&p->dma_lock);
    return ret;
}

#ifdef DB_ASCEND_P2P
static bool hbm_page_table_matches_pool(const struct db_pool* p)
{
    return !(!p->dma_pages || !p->dma_pages->pages_info || !is_power_of_2(p->dma_pages->page_size) ||
             !IS_ALIGNED(p->config.ownerVa, p->dma_pages->page_size) ||
             !IS_ALIGNED(p->config.allocationBytes, p->dma_pages->page_size) ||
             p->dma_pages->page_num < p->config.allocationBytes / p->dma_pages->page_size);
}

static int set_hbm_dma_view(struct db_pool* p)
{
    u64* physical;
    u64 i;
    physical = kvcalloc(p->dma_pages->page_num, sizeof(*physical), GFP_KERNEL);
    if (!physical) {
        return -ENOMEM;
    }
    for (i = 0; i < p->dma_pages->page_num; i++) {
        physical[i] = p->dma_pages->pages_info[i].pa;
    }
    p->dma_view = (struct db_dma_view){
        .owner_va = p->config.ownerVa,
        .bytes = p->config.allocationBytes,
        .page_size = p->dma_pages->page_size,
        .page_count = p->dma_pages->page_num,
        .physical_pages = physical,
        .memory_type = DB_DMA_HBM,
    };
    return atomic_read(&p->dma_invalid) ? -EPIPE : 0;
}
#endif

static int register_dma(struct db_file* f)
{
#ifdef DB_ASCEND_P2P
    struct db_pool* p = f->pool;
    int ret;
    if (f->subscriber || f->publisher || f->observer || p->mm != current->mm || !capable(CAP_SYS_RAWIO)) {
        return -EPERM;
    }
    if (p->config.deviceId == U32_MAX) {
        return -EINVAL;
    }
    mutex_lock(&p->dma_lock);
    if (p->dma_pages || p->dma_view.physical_pages || atomic_read(&p->dma_invalid)) {
        ret = -EBUSY;
        goto out;
    }
    ret = hal_kernel_p2p_get_pages(p->config.ownerVa, p->config.allocationBytes, dma_invalidated, p, &p->dma_pages);
    if (ret) {
        ret = ret < 0 ? ret : -EIO;
        goto out;
    }
    if (!hbm_page_table_matches_pool(p)) {
        ret = -EINVAL;
        goto out; /* DB_DESTROY releases even a partially registered table. */
    }
    ret = set_hbm_dma_view(p);
out:
    mutex_unlock(&p->dma_lock);
    return ret;
#else
    return -EOPNOTSUPP;
#endif
}

static int pin_cpu_dma_view(struct db_pool* p, u64 count)
{
    struct page** pages;
    u64* physical;
    u64 i;
    long pinned;
    pages = kvcalloc(count, sizeof(*pages), GFP_KERNEL);
    physical = kvcalloc(count, sizeof(*physical), GFP_KERNEL);
    if (!pages || !physical) {
        kvfree(pages);
        kvfree(physical);
        return -ENOMEM;
    }
    pinned = pin_user_pages_fast(p->config.ownerVa, count, FOLL_WRITE | FOLL_LONGTERM, pages);
    if (pinned != count) {
        if (pinned > 0) {
            unpin_user_pages(pages, pinned);
        }
        kvfree(pages);
        kvfree(physical);
        return pinned < 0 ? pinned : -EFAULT;
    }
    for (i = 0; i < count; i++) {
        physical[i] = page_to_phys(pages[i]);
    }
    p->dma_view = (struct db_dma_view){
        .owner_va = p->config.ownerVa,
        .bytes = p->config.allocationBytes,
        .page_size = PAGE_SIZE,
        .page_count = count,
        .physical_pages = physical,
        .memory_type = DB_DMA_CPU,
        .cpu_pages = pages,
    };
    return 0;
}

static int register_cpu_dma(struct db_file* f)
{
    struct db_pool* p = f->pool;
    u64 count;
    int ret;
    if (f->subscriber || f->publisher || f->observer || p->mm != current->mm || !capable(CAP_SYS_RAWIO)) {
        return -EPERM;
    }
    if (p->config.deviceId != U32_MAX || !IS_ALIGNED(p->config.ownerVa, PAGE_SIZE) ||
        !IS_ALIGNED(p->config.allocationBytes, PAGE_SIZE)) {
        return -EINVAL;
    }
    count = p->config.allocationBytes / PAGE_SIZE;
    if (!count || count > INT_MAX) {
        return -EINVAL;
    }
    mutex_lock(&p->dma_lock);
    if (p->dma_view.physical_pages || p->dma_users || atomic_read(&p->dma_invalid)) {
        ret = -EBUSY;
        goto out;
    }
    ret = pin_cpu_dma_view(p, count);
out:
    mutex_unlock(&p->dma_lock);
    return ret;
}

static struct db_pool* attach_dma_callback(struct db_pool* p, struct db_dma_view* view, void (*invalidate)(void*),
                                           void* data)
{
    struct db_pool* result;
    mutex_lock(&p->callback_lock);
    if (atomic_read(&p->dma_invalid)) {
        result = ERR_PTR(-EPIPE);
    } else {
        p->invalidate = invalidate;
        p->invalidate_data = data;
        p->dma_users = 1;
        kref_get(&p->ref);
        *view = p->dma_view;
        result = p;
    }
    mutex_unlock(&p->callback_lock);
    return result;
}

static struct db_pool* acquire_pool_dma_view(struct db_pool* p, struct db_dma_view* view, void (*invalidate)(void*),
                                             void* data)
{
    struct db_pool* result;
    mutex_lock(&p->dma_lock);
    if (p->orphan || p->device_mm != current->mm) {
        result = ERR_PTR(-EPERM);
    } else if (!p->dma_view.physical_pages || atomic_read(&p->dma_invalid)) {
        result = ERR_PTR(-ENXIO);
    } else if (p->dma_users) {
        result = ERR_PTR(-EBUSY);
    } else {
        result = attach_dma_callback(p, view, invalidate, data);
    }
    mutex_unlock(&p->dma_lock);
    return result;
}

struct db_pool* db_dma_acquire(u32 id, struct db_dma_view* view, void (*invalidate)(void*), void* data)
{
    struct db_pool *p, *result = ERR_PTR(-ENOENT);
    if (!view || !invalidate) {
        return ERR_PTR(-EINVAL);
    }
    mutex_lock(&pools_lock);
    list_for_each_entry(p, &pools, node)
    {
        if (p->config.poolId != id) {
            continue;
        }
        result = acquire_pool_dma_view(p, view, invalidate, data);
        break;
    }
    mutex_unlock(&pools_lock);
    return result;
}
EXPORT_SYMBOL_GPL(db_dma_acquire);

void db_dma_release(struct db_pool* p)
{
    mutex_lock(&p->dma_lock);
    mutex_lock(&p->callback_lock);
    p->invalidate = NULL;
    p->invalidate_data = NULL;
    WARN_ON(p->dma_users != 1);
    p->dma_users = 0;
    mutex_unlock(&p->callback_lock);
    mutex_unlock(&p->dma_lock);
    kref_put(&p->ref, pool_free);
}
EXPORT_SYMBOL_GPL(db_dma_release);

static void pool_free(struct kref* ref)
{
    struct db_pool* p = container_of(ref, struct db_pool, ref);
    if (p->device_mm) {
        mmput(p->device_mm);
    }
    mmdrop(p->mm);
    kfree(p);
    module_put(THIS_MODULE);
}
static bool token_valid(struct db_pool* p, const struct DbToken* t)
{
    return t->poolId == p->config.poolId && t->chunkId < p->config.chunkCount && t->generation &&
           p->chunks[t->chunkId].generation == t->generation;
}
static void drop_reference(struct db_pool* p, const struct DbToken* t)
{
    struct db_chunk* c = &p->chunks[t->chunkId];
    if (WARN_ON(!token_valid(p, t) || !c->references)) {
        return;
    }
    if (!--c->references && c->state == DB_PUBLISHED) {
        c->state = DB_FREE;
        p->free_count++;
        pool_available_changed(p);
    }
}

struct db_pool* db_publisher_attach(u32 id, u64 va, u64 bytes, struct DbPoolConfig* config)
{
    struct db_pool *p, *result = ERR_PTR(-ENOENT);
    unsigned long flags;
    u32 i;
    mutex_lock(&pools_lock);
    list_for_each_entry(p, &pools, node)
    {
        if (p->config.poolId != id) {
            continue;
        }
        if (p->orphan || atomic_read(&p->dma_invalid) || p->config.allocationBytes != bytes ||
            (p->device_mm ? (p->device_mm != current->mm ||
                             (p->device_va != va && !(p->dma_users && p->dma_view.owner_va == va)))
                          : (p->mm != current->mm || p->config.ownerVa != va))) {
            result = ERR_PTR(-EPERM);
            break;
        }
        spin_lock_irqsave(&p->lock, flags);
        for (i = 0; i < p->config.chunkCount; i++) {
            if (p->chunks[i].state == DB_LOANED) {
                break;
            }
        }
        if (p->publishers || p->users || i != p->config.chunkCount) {
            result = ERR_PTR(-EBUSY);
        } else {
            p->publishers++;
            kref_get(&p->ref);
            *config = p->config;
            result = p;
        }
        spin_unlock_irqrestore(&p->lock, flags);
        break;
    }
    mutex_unlock(&pools_lock);
    return result;
}
EXPORT_SYMBOL_GPL(db_publisher_attach);

void db_publisher_detach(struct db_pool* p)
{
    unsigned long flags;
    spin_lock_irqsave(&p->lock, flags);
    WARN_ON(!p->publishers);
    if (p->publishers) {
        p->publishers--;
    }
    spin_unlock_irqrestore(&p->lock, flags);
    kref_put(&p->ref, pool_free);
}
EXPORT_SYMBOL_GPL(db_publisher_detach);

int db_chunk_loan(struct db_pool* p, struct DbToken* t)
{
    unsigned long flags;
    u32 i;
    int ret = -EAGAIN;
    spin_lock_irqsave(&p->lock, flags);
    if (p->orphan || atomic_read(&p->dma_invalid)) {
        ret = -ESHUTDOWN;
        goto out;
    }
    for (i = 0; i < p->config.chunkCount; i++) {
        struct db_chunk* c = &p->chunks[i];
        if (c->state != DB_FREE) {
            continue;
        }
        if (c->generation == U64_MAX) {
            c->state = DB_QUARANTINED;
            p->free_count--;
            p->min_free = min(p->min_free, p->free_count);
            continue;
        }
        c->state = DB_LOANED;
        p->free_count--;
        p->min_free = min(p->min_free, p->free_count);
        c->references = 1;
        *t = (struct DbToken){p->config.poolId, i, ++c->generation};
        ret = 0;
        break;
    }
out:
    spin_unlock_irqrestore(&p->lock, flags);
    return ret;
}
EXPORT_SYMBOL_GPL(db_chunk_loan);

int db_chunk_cancel(struct db_pool* p, const struct DbToken* t)
{
    unsigned long flags;
    int ret = -ESTALE;
    spin_lock_irqsave(&p->lock, flags);
    if (token_valid(p, t) && p->chunks[t->chunkId].state == DB_LOANED) {
        p->chunks[t->chunkId].state = DB_FREE;
        p->free_count++;
        p->chunks[t->chunkId].references = 0;
        pool_available_changed(p);
        ret = 0;
    }
    spin_unlock_irqrestore(&p->lock, flags);
    return ret;
}
EXPORT_SYMBOL_GPL(db_chunk_cancel);

static bool publish_frame_matches_pool(const struct db_pool* p, const struct DbFrame* f)
{
    u64 total = 0;
    u32 i;
    if (!f->packetCount || f->packetCount > DB_MAX_PACKETS || !f->packetStride ||
        (u64)f->packetCount * f->packetStride > p->config.chunkBytes ||
        f->offset != (u64)f->token.chunkId * p->config.chunkBytes) {
        return false;
    }
    for (i = 0; i < f->packetCount; i++) {
        if (!f->packetLength[i] || f->packetLength[i] > f->packetStride) {
            return false;
        }
        total += f->packetLength[i];
    }
    return total == f->validBytes;
}

static void enqueue_frame_locked(struct db_pool* p, struct db_subscriber* s, struct db_chunk* c,
                                 const struct DbFrame* f, u64* first_queue_raw_ns)
{
    u32 tail;
    if (s->count == s->capacity) {
        drop_reference(p, &s->queue[s->head].token);
        s->head = (s->head + 1) % s->capacity;
        s->count--;
        p->dropped++;
    }
    tail = (s->head + s->count) % s->capacity;
    s->queue[tail] = *f;
    s->queue[tail].publishTaiNs = ktime_get_clocktai_ns();
    s->queue[tail].topicId = f->topicId ? f->topicId : p->config.topicId;
    s->queue[tail].timestampNs = f->timestampNs ? f->timestampNs : ktime_get_ns();
    s->queue[tail].queuePushNs = ktime_get_ns();
    s->count++;
    c->references++;
    if (first_queue_raw_ns && !*first_queue_raw_ns) {
        *first_queue_raw_ns = ktime_get_raw_ns();
    }
    wake_up_interruptible(&s->wait);
}

int db_chunk_publish_timed(struct db_pool* p, const struct DbFrame* f, u64* first_queue_raw_ns)
{
    unsigned long flags;
    struct db_chunk* c;
    u32 i;
    int ret = -ESTALE;
    if (first_queue_raw_ns) {
        *first_queue_raw_ns = 0;
    }
    if (!publish_frame_matches_pool(p, f)) {
        return -EINVAL;
    }
    spin_lock_irqsave(&p->lock, flags);
    if (p->orphan || atomic_read(&p->dma_invalid)) {
        ret = -ESHUTDOWN;
        goto out;
    }
    if (!token_valid(p, &f->token) || p->chunks[f->token.chunkId].state != DB_LOANED) {
        goto out;
    }
    c = &p->chunks[f->token.chunkId];
    c->state = DB_PUBLISHED;
    for (i = 0; i < DB_SUBSCRIBERS; i++) {
        struct db_subscriber* s = p->subscribers[i];
        if (!s || s->topic_id != (f->topicId ? f->topicId : p->config.topicId)) {
            continue;
        }
        enqueue_frame_locked(p, s, c, f, first_queue_raw_ns);
    }
    p->publications++;
    drop_reference(p, &f->token); /* transfer publisher hold to subscriber queues */
    ret = 0;
out:
    spin_unlock_irqrestore(&p->lock, flags);
    return ret;
}
EXPORT_SYMBOL_GPL(db_chunk_publish_timed);

int db_chunk_publish(struct db_pool* p, const struct DbFrame* f)
{
    return db_chunk_publish_timed(p, f, NULL);
}
EXPORT_SYMBOL_GPL(db_chunk_publish);

static bool valid_pool_config(const struct DbPoolConfig* config, u64* end)
{
    return !(config->version != DB_ABI || config->poolId || config->reserved || config->reserved2 || !config->ownerVa ||
             !config->chunkBytes || !config->chunkCount || config->chunkCount > DB_MAX_CHUNKS ||
             (u64)config->chunkBytes * config->chunkCount > config->allocationBytes ||
             check_add_overflow(config->ownerVa, config->allocationBytes, end) || !config->topic[0] ||
             !memchr(config->topic, 0, DB_TOPIC_BYTES) || !memchr(config->ipcName, 0, DB_IPC_BYTES));
}

static struct db_pool* allocate_pool(void)
{
    struct db_pool* p;
    p = kzalloc(sizeof(*p), GFP_KERNEL);
    if (!p) {
        return NULL;
    }
    p->mm = current->mm;
    p->uid = current_euid();
    mmgrab(p->mm);
    spin_lock_init(&p->lock);
    mutex_init(&p->dma_lock);
    mutex_init(&p->callback_lock);
    init_waitqueue_head(&p->available_wait);
    atomic64_set(&p->available_sequence, 0);
    atomic_set(&p->dma_invalid, 0);
    kref_init(&p->ref);
    __module_get(THIS_MODULE); /* registered pool prevents accidental unload */
    return p;
}

static bool pool_conflicts_locked(const struct db_pool* p, const struct DbPoolConfig* config, u64 end)
{
    struct db_pool* other;
    list_for_each_entry(other, &pools, node)
    {
        if (!strcmp(other->config.topic, config->topic) ||
            (other->mm == p->mm && config->ownerVa < other->config.ownerVa + other->config.allocationBytes &&
             other->config.ownerVa < end)) {
            return true;
        }
    }
    return false;
}

static long create_pool(struct db_file* file, void __user* arg)
{
    struct DbPoolConfig config;
    struct db_pool* p;
    u64 end;
    int ret = 0;
    if (!capable(CAP_SYS_RAWIO)) {
        return -EPERM;
    }
    if (file->pool) {
        return -EBUSY;
    }
    if (copy_from_user(&config, arg, sizeof(config))) {
        return -EFAULT;
    }
    if (!valid_pool_config(&config, &end)) {
        return -EINVAL;
    }
    p = allocate_pool();
    if (!p) {
        return -ENOMEM;
    }
    mutex_lock(&pools_lock);
    if (pool_conflicts_locked(p, &config, end)) {
        ret = -EEXIST;
        goto fail;
    }
    if (next_pool == U32_MAX) {
        ret = -EOVERFLOW;
        goto fail;
    }
    config.poolId = ++next_pool;
    p->config = config;
    p->free_count = p->min_free = config.chunkCount;
    if (copy_to_user(arg, &config, sizeof(config))) {
        ret = -EFAULT;
        goto fail;
    }
    list_add_tail(&p->node, &pools);
    file->pool = p;
    mutex_unlock(&pools_lock);
    return 0;
fail:
    mutex_unlock(&pools_lock);
    kref_put(&p->ref, pool_free);
    return ret;
}

static u32 find_subscriber_slot_locked(const struct db_pool* p)
{
    u32 i;
    for (i = 0; i < DB_SUBSCRIBERS; i++) {
        if (!p->subscribers[i]) {
            break;
        }
    }
    return i;
}

static int attach_legacy_subscriber(struct db_file* file, struct db_pool* p, struct db_subscriber* s, void __user* arg)
{
    struct DbPoolConfig config;
    unsigned long flags;
    u32 i;
    spin_lock_irqsave(&p->lock, flags);
    i = find_subscriber_slot_locked(p);
    spin_unlock_irqrestore(&p->lock, flags);
    if (i == DB_SUBSCRIBERS) {
        return -ENOSPC;
    }
    config = p->config;
    s->topic_id = config.topicId;
    config.ownerVa = 0; /* never return another process's virtual address */
    if (copy_to_user(arg, &config, sizeof(config))) {
        return -EFAULT;
    }
    spin_lock_irqsave(&p->lock, flags);
    p->subscribers[i] = s;
    kref_get(&p->ref);
    file->pool = p;
    file->subscriber = s;
    spin_unlock_irqrestore(&p->lock, flags);
    return 0;
}

static long subscribe(struct db_file* file, void __user* arg)
{
    struct DbPoolConfig config;
    struct db_subscriber* s;
    struct db_pool* p;
    int ret = -ENOENT;
    if (file->pool) {
        return -EBUSY;
    }
    if (copy_from_user(&config, arg, sizeof(config))) {
        return -EFAULT;
    }
    if (config.version != DB_ABI || !memchr(config.topic, 0, DB_TOPIC_BYTES)) {
        return -EINVAL;
    }
    s = kzalloc(sizeof(*s), GFP_KERNEL);
    if (!s) {
        return -ENOMEM;
    }
    init_waitqueue_head(&s->wait);
    s->capacity = 16;
    s->max_held = DB_MAX_CHUNKS;
    mutex_lock(&pools_lock);
    list_for_each_entry(p, &pools, node)
    {
        if (p->orphan || strcmp(p->config.topic, config.topic)) {
            continue;
        }
        ret = attach_legacy_subscriber(file, p, s, arg);
        break;
    }
    mutex_unlock(&pools_lock);
    if (ret) {
        kfree(s);
    }
    return ret;
}

static long take_frame(struct db_file* file, void __user* arg)
{
    struct db_subscriber* s = file->subscriber;
    struct db_pool* p = file->pool;
    struct DbFrame* f;
    unsigned long flags;
    int ret;
    if (!s) {
        return -EINVAL;
    }
    f = kmalloc(sizeof(*f), GFP_KERNEL);
    if (!f) {
        return -ENOMEM;
    }
    spin_lock_irqsave(&p->lock, flags);
    ret = atomic_read(&p->dma_invalid) ? -EPIPE : (s->count ? 0 : -EAGAIN);
    if (!ret && s->held_count >= s->max_held) {
        ret = -ENOBUFS;
    }
    if (!ret) {
        *f = s->queue[s->head];
        if (WARN_ON(s->held[f->token.chunkId])) {
            ret = -EUCLEAN;
        } else {
            s->held[f->token.chunkId] = f->token.generation;
            s->held_count++;
            s->head = (s->head + 1) % s->capacity;
            s->count--;
        }
    }
    spin_unlock_irqrestore(&p->lock, flags);
    if (ret) {
        goto out;
    }
    if (copy_to_user(arg, f, sizeof(*f))) {
        /* Failed delivery drops this queue reference, never leaks a lease. */
        spin_lock_irqsave(&p->lock, flags);
        s->held[f->token.chunkId] = 0;
        s->held_count--;
        drop_reference(p, &f->token);
        spin_unlock_irqrestore(&p->lock, flags);
        ret = -EFAULT;
    }
out:
    kfree(f);
    return ret;
}

static int destroy_pool(struct db_file* f)
{
    struct db_pool* p = f->pool;
    unsigned long flags;
    u32 i;
    int ret = 0;
    if (!p || f->subscriber || f->publisher || f->observer) {
        return -EINVAL;
    }
    mutex_lock(&pools_lock);
    spin_lock_irqsave(&p->lock, flags);
    if (p->publishers || p->users || p->device_mm || READ_ONCE(p->dma_users)) {
        ret = -EBUSY;
    }
    for (i = 0; i < p->config.chunkCount; i++) {
        if (p->chunks[i].state != DB_FREE) {
            ret = -EBUSY;
        }
    }
    for (i = 0; i < DB_SUBSCRIBERS; i++) {
        if (p->subscribers[i]) {
            ret = -EBUSY;
        }
    }
    spin_unlock_irqrestore(&p->lock, flags);
    if (!ret) {
        ret = unregister_dma(p);
    }
    if (!ret) {
        list_del(&p->node);
        f->pool = NULL;
    }
    mutex_unlock(&pools_lock);
    if (!ret) {
        kref_put(&p->ref, pool_free);
    }
    return ret;
}

static struct db_subscriber* allocate_endpoint_subscriber(const struct DbEndpoint* e)
{
    struct db_subscriber* s = kzalloc(sizeof(*s), GFP_KERNEL);
    if (!s) {
        return NULL;
    }
    init_waitqueue_head(&s->wait);
    s->topic_id = e->topicId;
    s->capacity = e->queueCapacity;
    s->max_held = e->maxHeld;
    return s;
}

static int add_endpoint_locked(struct db_file* f, struct db_pool* p, struct db_subscriber* s,
                               const struct DbEndpoint* e, bool publisher)
{
    if (publisher) {
        if (p->publishers || p->device_mm) {
            return -EBUSY;
        }
        p->users++;
    } else {
        u32 slot = find_subscriber_slot_locked(p);
        if (slot == DB_SUBSCRIBERS) {
            return -ENOSPC;
        }
        p->subscribers[slot] = s;
    }
    kref_get(&p->ref);
    f->pool = p;
    f->subscriber = s;
    f->publisher = publisher;
    f->topic_id = e->topicId;
    return 0;
}

static long open_endpoint(struct db_file* f, void __user* arg, bool publisher)
{
    struct DbEndpoint e;
    struct db_pool* p;
    struct db_subscriber* s = NULL;
    unsigned long flags;
    int ret = -ENOENT;
    if (f->pool) {
        return -EBUSY;
    }
    if (copy_from_user(&e, arg, sizeof(e))) {
        return -EFAULT;
    }
    if (e.version != DB_ABI || !e.topicId || e.reserved ||
        (!publisher && (!e.queueCapacity || e.queueCapacity > DB_QUEUE || !e.maxHeld || e.maxHeld > DB_MAX_CHUNKS))) {
        return -EINVAL;
    }
    if (!publisher) {
        s = allocate_endpoint_subscriber(&e);
        if (!s) {
            return -ENOMEM;
        }
    }
    mutex_lock(&pools_lock);
    list_for_each_entry(p, &pools, node)
    {
        if (p->config.poolId != e.poolId) {
            continue;
        }
        if (p->orphan || !uid_eq(p->uid, current_euid())) {
            ret = -EPERM;
            break;
        }
        spin_lock_irqsave(&p->lock, flags);
        ret = add_endpoint_locked(f, p, s, &e, publisher);
        spin_unlock_irqrestore(&p->lock, flags);
        break;
    }
    mutex_unlock(&pools_lock);
    if (ret) {
        kfree(s);
    }
    return ret;
}

static struct mm_struct* get_device_publisher_mm(const struct db_pool* p, void __user* arg,
                                                 struct DbDeviceAccess* access)
{
    struct task_struct* task;
    struct mm_struct* mm;
    u64 end;
    if (copy_from_user(access, arg, sizeof(*access))) {
        return ERR_PTR(-EFAULT);
    }
    if (access->version != DB_ABI || access->reserved || !access->processId || !access->localVa ||
        !IS_ALIGNED(access->localVa, PAGE_SIZE) || access->allocationBytes != p->config.allocationBytes ||
        access->topicId != p->config.topicId || check_add_overflow(access->localVa, access->allocationBytes, &end)) {
        return ERR_PTR(-EINVAL);
    }
    rcu_read_lock();
    task = pid_task(find_vpid(access->processId), PIDTYPE_TGID);
    if (task) {
        get_task_struct(task);
    }
    rcu_read_unlock();
    if (!task) {
        return ERR_PTR(-ESRCH);
    }
    mm = get_task_mm(task);
    put_task_struct(task);
    if (!mm) {
        return ERR_PTR(-ESRCH);
    }
    return mm;
}

static int validate_device_access_locked(const struct db_pool* p, bool revoke)
{
    u32 i;
    int ret = 0;
    if (p->orphan) {
        ret = -EPERM;
    } else if (p->publishers || READ_ONCE(p->dma_users) || (!revoke && (p->users || p->device_mm))) {
        ret = -EBUSY;
    }
    for (i = 0; !ret && !revoke && i < p->config.chunkCount; i++) {
        if (p->chunks[i].state == DB_LOANED) {
            ret = -EBUSY;
        }
    }
    return ret;
}

static long device_access(struct db_file* f, void __user* arg, bool revoke)
{
    struct db_pool* p = f->pool;
    struct DbDeviceAccess access;
    struct mm_struct *mm = NULL, *old = NULL;
    unsigned long flags;
    int ret = 0;
    if (!p || f->subscriber || f->publisher || f->observer || p->mm != current->mm) {
        return -EPERM;
    }
    if (!revoke) {
        mm = get_device_publisher_mm(p, arg, &access);
        if (IS_ERR(mm)) {
            return PTR_ERR(mm);
        }
    }
    mutex_lock(&pools_lock);
    spin_lock_irqsave(&p->lock, flags);
    ret = validate_device_access_locked(p, revoke);
    if (!ret) {
        old = p->device_mm;
        p->device_mm = revoke ? NULL : mm;
        p->device_va = revoke ? 0 : access.localVa;
        mm = NULL;
    }
    spin_unlock_irqrestore(&p->lock, flags);
    mutex_unlock(&pools_lock);
    if (old) {
        mmput(old);
    }
    if (mm) {
        mmput(mm);
    }
    return ret;
}

static long open_observer(struct db_file* f, void __user* up)
{
    struct db_pool* p;
    long ret;
    struct DbEndpoint e;
    if (f->pool) {
        return -EBUSY;
    }
    if (copy_from_user(&e, up, sizeof(e))) {
        return -EFAULT;
    }
    if (e.version != DB_ABI || e.reserved) {
        return -EINVAL;
    }
    ret = -ENOENT;
    mutex_lock(&pools_lock);
    list_for_each_entry(p, &pools, node)
    {
        if (p->config.poolId != e.poolId) {
            continue;
        }
        if (!uid_eq(p->uid, current_euid()) || p->orphan) {
            ret = -EPERM;
        } else {
            kref_get(&p->ref);
            f->pool = p;
            f->observer = true;
            ret = 0;
        }
        break;
    }
    mutex_unlock(&pools_lock);
    return ret;
}

static long query_dma_status(struct db_pool* p, void __user* up)
{
    struct DbDmaStatus dma = {0};
    mutex_lock(&p->dma_lock);
    dma.registered = !!p->dma_view.physical_pages;
    dma.invalidated = atomic_read(&p->dma_invalid);
    dma.users = p->dma_users;
    dma.pageSize = p->dma_view.page_size;
    dma.pageCount = p->dma_view.page_count;
    mutex_unlock(&p->dma_lock);
    return copy_to_user(up, &dma, sizeof(dma)) ? -EFAULT : 0;
}

static long query_device_status(struct db_pool* p, void __user* up)
{
    unsigned long flags;
    struct DbDeviceStatus device;
    spin_lock_irqsave(&p->lock, flags);
    device.authorized = !!p->device_mm;
    device.attached = p->publishers;
    spin_unlock_irqrestore(&p->lock, flags);
    return copy_to_user(up, &device, sizeof(device)) ? -EFAULT : 0;
}

static long release_subscriber_chunk(struct db_file* f, struct db_pool* p, void __user* up)
{
    struct DbToken token;
    unsigned long flags;
    long ret;
    if (!f->subscriber) {
        return -EPERM;
    }
    if (copy_from_user(&token, up, sizeof(token))) {
        return -EFAULT;
    }
    spin_lock_irqsave(&p->lock, flags);
    ret = -ESTALE;
    if (token_valid(p, &token) && f->subscriber->held[token.chunkId] == token.generation) {
        f->subscriber->held[token.chunkId] = 0;
        f->subscriber->held_count--;
        drop_reference(p, &token);
        ret = 0;
    }
    spin_unlock_irqrestore(&p->lock, flags);
    return ret;
}

static long query_pool_status(struct db_pool* p, void __user* up)
{
    struct DbPoolStatus status = {0};
    unsigned long flags;
    u32 i;
    spin_lock_irqsave(&p->lock, flags);
    status.poolId = p->config.poolId;
    status.total = p->config.chunkCount;
    /* An authorized-but-not-attached device also prevents owner teardown. */
    status.publishers = p->publishers + p->users + !!(p->device_mm && !p->publishers);
    status.publications = p->publications;
    status.dropped = p->dropped;
    status.minFree = p->min_free;
    for (i = 0; i < p->config.chunkCount; i++) {
        struct db_chunk* c = &p->chunks[i];
        status.free += c->state == DB_FREE;
        status.loaned += c->state == DB_LOANED;
        status.published += c->state == DB_PUBLISHED;
        status.quarantined += c->state == DB_QUARANTINED;
        status.references += c->references;
    }
    for (i = 0; i < DB_SUBSCRIBERS; i++) {
        status.subscribers += !!p->subscribers[i];
    }
    spin_unlock_irqrestore(&p->lock, flags);
    return copy_to_user(up, &status, sizeof(status)) ? -EFAULT : 0;
}

static long loan_publisher_chunk(struct db_file* f, struct db_pool* p, void __user* up)
{
    struct DbToken token;
    long ret;
    ret = db_chunk_loan(p, &token);
    if (!ret) {
        f->loans[token.chunkId] = token.generation;
    }
    if (!ret && copy_to_user(up, &token, sizeof(token))) {
        db_chunk_cancel(p, &token);
        f->loans[token.chunkId] = 0;
        ret = -EFAULT;
    }
    return ret;
}

static long cancel_publisher_chunk(struct db_file* f, struct db_pool* p, void __user* up)
{
    struct DbToken token;
    long ret;
    ret = copy_from_user(&token, up, sizeof(token)) ? -EFAULT : -ESTALE;
    if (ret != -EFAULT && token_valid(p, &token) && f->loans[token.chunkId] == token.generation) {
        ret = db_chunk_cancel(p, &token);
        if (!ret) {
            f->loans[token.chunkId] = 0;
        }
    }
    return ret;
}

static long publish_publisher_chunk(struct db_file* f, struct db_pool* p, void __user* up)
{
    struct DbFrame* frame = memdup_user(up, sizeof(*frame));
    long ret = -ESTALE;
    if (IS_ERR(frame)) {
        return PTR_ERR(frame);
    }
    if (token_valid(p, &frame->token) && f->loans[frame->token.chunkId] == frame->token.generation &&
        (!f->publisher || frame->topicId == f->topic_id)) {
        ret = db_chunk_publish(p, frame);
        if (!ret) {
            f->loans[frame->token.chunkId] = 0;
        }
    }
    kfree(frame);
    return ret;
}

static long handle_publisher_ioctl(struct db_file* f, struct db_pool* p, unsigned int cmd, void __user* up)
{
    long ret;
    mutex_lock(&pools_lock);
    if (f->subscriber || f->observer || (!f->publisher && p->mm != current->mm) || p->publishers || p->device_mm ||
        p->orphan) {
        mutex_unlock(&pools_lock);
        return -EPERM;
    }
    switch (cmd) {
        case DB_LOAN:
            ret = loan_publisher_chunk(f, p, up);
            break;
        case DB_CANCEL:
            ret = cancel_publisher_chunk(f, p, up);
            break;
        default:
            ret = publish_publisher_chunk(f, p, up);
            break;
    }
    mutex_unlock(&pools_lock);
    return ret;
}

static long handle_pool_ioctl(struct db_file* f, struct db_pool* p, unsigned int cmd, void __user* up)
{
    switch (cmd) {
        case DB_REGISTER_HBM:
            return register_dma(f);
        case DB_REGISTER_CPU:
            return register_cpu_dma(f);
        case DB_DMA_STATUS:
            return query_dma_status(p, up);
        case DB_DEVICE_STATUS:
            return query_device_status(p, up);
        case DB_AUTHORIZE_DEVICE:
            return device_access(f, up, false);
        case DB_REVOKE_DEVICE:
            return device_access(f, NULL, true);
        case DB_DESTROY:
            return destroy_pool(f);
        case DB_TAKE:
            return take_frame(f, up);
        case DB_RELEASE:
            return release_subscriber_chunk(f, p, up);
        case DB_QUERY:
            return query_pool_status(p, up);
        case DB_LOAN:
        case DB_CANCEL:
        case DB_PUBLISH:
            return handle_publisher_ioctl(f, p, cmd, up);
        default:
            return -ENOTTY;
    }
}

static long dispatch_broker_ioctl(struct db_file* f, unsigned int cmd, void __user* up)
{
    switch (cmd) {
        case DB_CREATE:
            return create_pool(f, up);
        case DB_SUBSCRIBE:
            return subscribe(f, up);
        case DB_OPEN_OBSERVER:
            return open_observer(f, up);
        case DB_OPEN_PUBLISHER:
        case DB_OPEN_SUBSCRIBER:
            return open_endpoint(f, up, cmd == DB_OPEN_PUBLISHER);
        default:
            return f->pool ? handle_pool_ioctl(f, f->pool, cmd, up) : -ENOTCONN;
    }
}

static long broker_ioctl(struct file* file, unsigned int cmd, unsigned long arg)
{
    struct db_file* f = file->private_data;
    long ret;
    mutex_lock(&f->lock);
    ret = dispatch_broker_ioctl(f, cmd, (void __user*)arg);
    mutex_unlock(&f->lock);
    return ret;
}

static __poll_t broker_poll(struct file* file, poll_table* wait)
{
    struct db_file* f = file->private_data;
    struct db_subscriber* s = f->subscriber;
    __poll_t result = 0;
    unsigned long flags;
    if (!s) {
        return EPOLLERR;
    }
    poll_wait(file, &s->wait, wait);
    spin_lock_irqsave(&f->pool->lock, flags);
    if (s->count) {
        result = EPOLLIN | EPOLLRDNORM;
    }
    if (f->pool->orphan) {
        result |= EPOLLHUP;
    }
    if (atomic_read(&f->pool->dma_invalid)) {
        result |= EPOLLERR;
    }
    spin_unlock_irqrestore(&f->pool->lock, flags);
    return result;
}
static int broker_open(struct inode* inode, struct file* file)
{
    struct db_file* f = kzalloc(sizeof(*f), GFP_KERNEL);
    if (!f) {
        return -ENOMEM;
    }
    mutex_init(&f->lock);
    file->private_data = f;
    return 0;
}
static void close_subscriber(struct db_pool* p, struct db_subscriber* s)
{
    unsigned long flags;
    u32 i;
    spin_lock_irqsave(&p->lock, flags);
    for (i = 0; i < DB_SUBSCRIBERS; i++) {
        if (p->subscribers[i] == s) {
            p->subscribers[i] = NULL;
        }
    }
    while (s->count) {
        drop_reference(p, &s->queue[s->head].token);
        s->head = (s->head + 1) % s->capacity;
        s->count--;
    }
    for (i = 0; i < p->config.chunkCount; i++) {
        if (s->held[i]) {
            /* A dead client may have asynchronous NPU work. Never recycle
             * its held payload just because its file was closed.
             */
            p->chunks[i].state = DB_QUARANTINED;
        }
    }
    spin_unlock_irqrestore(&p->lock, flags);
    kfree(s);
    kref_put(&p->ref, pool_free);
}

static void close_publisher(struct db_pool* p, const struct db_file* f)
{
    unsigned long flags;
    u32 i;
    spin_lock_irqsave(&p->lock, flags);
    for (i = 0; i < p->config.chunkCount; i++) {
        if (f->loans[i]) {
            p->chunks[i].state = DB_QUARANTINED;
        }
    }
    p->users--;
    spin_unlock_irqrestore(&p->lock, flags);
    kref_put(&p->ref, pool_free);
}

static void retain_orphan_pool(struct db_pool* p)
{
    unsigned long flags;
    u32 i;
    mutex_lock(&pools_lock);
    spin_lock_irqsave(&p->lock, flags);
    p->orphan = true;
    pool_available_changed(p);
    for (i = 0; i < DB_SUBSCRIBERS; i++) {
        if (p->subscribers[i]) {
            wake_up_interruptible(&p->subscribers[i]->wait);
        }
    }
    spin_unlock_irqrestore(&p->lock, flags);
    mutex_unlock(&pools_lock);
    pr_err("dma_broker: retained unsafe/orphan pool %u\n", p->config.poolId);
}

static void close_pool_file(struct db_file* f)
{
    struct db_pool* p = f->pool;
    if (f->subscriber) {
        close_subscriber(p, f->subscriber);
        return;
    }
    if (!p) {
        return;
    }
    if (f->observer) {
        kref_put(&p->ref, pool_free);
        return;
    }
    if (f->publisher) {
        close_publisher(p, f);
        return;
    }
    if (destroy_pool(f)) {
        retain_orphan_pool(p);
    }
}

static int broker_close(struct inode* inode, struct file* file)
{
    struct db_file* f = file->private_data;
    close_pool_file(f);
    kfree(f);
    return 0;
}
static const struct file_operations broker_ops = {
    .owner = THIS_MODULE,
    .open = broker_open,
    .release = broker_close,
    .unlocked_ioctl = broker_ioctl,
    .compat_ioctl = compat_ptr_ioctl,
    .poll = broker_poll,
    .llseek = no_llseek,
};
static struct miscdevice broker_device = {
    .minor = MISC_DYNAMIC_MINOR,
    .name = "dma_broker",
    .fops = &broker_ops,
    .mode = 0600,
};
static int __init broker_init(void)
{
    return misc_register(&broker_device);
}
static void __exit broker_exit(void)
{
    misc_deregister(&broker_device);
}
module_init(broker_init);
module_exit(broker_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Frame chunk lifecycle for QDMA and native HBM subscribers");
