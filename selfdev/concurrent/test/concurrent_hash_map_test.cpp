/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "ibmw_selfdev/concurrent/concurrent_hash_map.h"
#include "ibmw_selfdev/concurrent/detail/node_cache.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <new>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace concurrent_hash_map_test {

using ibmw::selfdev::concurrent::ConcurrentHashMap;

// HM-01
TEST(ConcurrentHashMapTest, EmplaceNewAndExisting)
{
    ConcurrentHashMap<uint32_t, std::unique_ptr<int>> m;
    EXPECT_TRUE(m.Emplace(1, std::make_unique<int>(10)));
    auto p = std::make_unique<int>(20);
    EXPECT_FALSE(m.Emplace(1, std::move(p)));
    EXPECT_NE(p, nullptr); // not moved from
    EXPECT_EQ(m.Size(), 1u);
}

// HM-02
TEST(ConcurrentHashMapTest, Take)
{
    ConcurrentHashMap<uint32_t, std::string> m;
    ASSERT_TRUE(m.Emplace(7, "seven"));
    auto v = m.Take(7);
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, "seven");
    EXPECT_FALSE(m.Contains(7));
    EXPECT_FALSE(m.Take(7).has_value());
}

// HM-02b: TakeIf leaves the value in place when the predicate rejects it.
TEST(ConcurrentHashMapTest, TakeIf)
{
    ConcurrentHashMap<uint32_t, std::string> m;
    ASSERT_TRUE(m.Emplace(7, "seven"));
    EXPECT_FALSE(m.TakeIf(7, [](const std::string& v) { return v == "eight"; }).has_value());
    EXPECT_TRUE(m.Contains(7));
    EXPECT_FALSE(m.TakeIf(8, [](const std::string&) { return true; }).has_value());
    auto v = m.TakeIf(7, [](const std::string& s) { return s == "seven"; });
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, "seven");
    EXPECT_FALSE(m.Contains(7));
}

// HM-03
TEST(ConcurrentHashMapTest, EraseContainsGet)
{
    ConcurrentHashMap<std::string, int> m;
    ASSERT_TRUE(m.Emplace("a", 1));
    EXPECT_TRUE(m.Contains("a"));
    EXPECT_EQ(m.Get("a"), std::optional<int>(1));
    EXPECT_FALSE(m.Get("b").has_value());
    EXPECT_TRUE(m.Erase("a"));
    EXPECT_FALSE(m.Erase("a"));
    EXPECT_FALSE(m.Contains("a"));
}

// HM-04
TEST(ConcurrentHashMapTest, InsertOrAssign)
{
    ConcurrentHashMap<int, int> m;
    EXPECT_TRUE(m.InsertOrAssign(1, 1));
    EXPECT_FALSE(m.InsertOrAssign(1, 2));
    EXPECT_EQ(m.Get(1), std::optional<int>(2));
}

// HM-05
TEST(ConcurrentHashMapTest, Visit)
{
    ConcurrentHashMap<int, int> m;
    ASSERT_TRUE(m.Emplace(1, 1));
    EXPECT_TRUE(m.Visit(1, [](int& v) { v += 41; }));
    EXPECT_EQ(m.Get(1), std::optional<int>(42));
    bool called = false;
    EXPECT_FALSE(m.Visit(2, [&called](int&) { called = true; }));
    EXPECT_FALSE(called);
    const auto& cm = m;
    int seen = 0;
    EXPECT_TRUE(cm.Visit(1, [&seen](const int& v) { seen = v; }));
    EXPECT_EQ(seen, 42);
}

// HM-06
TEST(ConcurrentHashMapTest, ForEachSizeClear)
{
    ConcurrentHashMap<int, int> m(4);
    EXPECT_TRUE(m.Empty());
    for (int i = 0; i < 100; ++i) {
        ASSERT_TRUE(m.Emplace(i, i * 2));
    }
    EXPECT_EQ(m.Size(), 100u);
    int count = 0;
    long sum = 0;
    m.ForEach([&count, &sum](const int& k, int& v) {
        EXPECT_EQ(v, k * 2);
        ++count;
        sum += k;
    });
    EXPECT_EQ(count, 100);
    EXPECT_EQ(sum, 99 * 100 / 2);
    m.Clear();
    EXPECT_TRUE(m.Empty());
}

// HM-07
TEST(ConcurrentHashMapTest, ShardCountRounding)
{
    EXPECT_EQ((ConcurrentHashMap<int, int>(0).ShardCount()), 1u);
    EXPECT_EQ((ConcurrentHashMap<int, int>(1).ShardCount()), 1u);
    EXPECT_EQ((ConcurrentHashMap<int, int>(3).ShardCount()), 4u);
    EXPECT_EQ((ConcurrentHashMap<int, int>(16).ShardCount()), 16u);
    EXPECT_EQ((ConcurrentHashMap<int, int>().ShardCount()), 512u);
}

// HM-08
TEST(ConcurrentHashMapTest, MoveOnlyValue)
{
    ConcurrentHashMap<int, std::unique_ptr<int>> m;
    ASSERT_TRUE(m.Emplace(1, std::make_unique<int>(5)));
    auto v = m.Take(1);
    ASSERT_TRUE(v.has_value());
    ASSERT_NE(*v, nullptr);
    EXPECT_EQ(**v, 5);
}

// HM-09
TEST(ConcurrentHashMapTest, ConcurrentEmplaceSameKey)
{
    for (int round = 0; round < 50; ++round) {
        ConcurrentHashMap<uint32_t, int> m;
        std::atomic<int> winners{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&m, &winners, t] {
                if (m.Emplace(1, t)) {
                    ++winners;
                }
            });
        }
        for (auto& th : threads) {
            th.join();
        }
        ASSERT_EQ(winners.load(), 1);
    }
}

// HM-10: RPC timeout racing the response for one req_id.
TEST(ConcurrentHashMapTest, ConcurrentTakeSameKey)
{
    for (int round = 0; round < 50; ++round) {
        ConcurrentHashMap<uint32_t, std::shared_ptr<int>> m;
        ASSERT_TRUE(m.Emplace(1, std::make_shared<int>(1)));
        std::atomic<int> winners{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t) {
            threads.emplace_back([&m, &winners] {
                if (auto v = m.Take(1); v && *v) {
                    ++winners;
                }
            });
        }
        for (auto& th : threads) {
            th.join();
        }
        ASSERT_EQ(winners.load(), 1);
    }
}

// MixedStress thread `t`: `ops` random Emplace, Take and Visit calls.
void RandomOps(ConcurrentHashMap<uint32_t, uint64_t>& m, std::atomic<long>& inserted, std::atomic<long>& taken, int t,
               int ops)
{
    std::mt19937 rng(static_cast<uint32_t>(t) * 7919u + 1u);
    std::uniform_int_distribution<uint32_t> key(0, 1023);
    std::uniform_int_distribution<int> op(0, 2);
    for (int i = 0; i < ops; ++i) {
        uint32_t k = key(rng);
        switch (op(rng)) {
            case 0:
                if (m.Emplace(k, uint64_t{k})) {
                    ++inserted;
                }
                break;
            case 1:
                if (auto v = m.Take(k)) {
                    EXPECT_EQ(*v, uint64_t{k});
                    ++taken;
                }
                break;
            default:
                m.Visit(k, [k](uint64_t& v) { EXPECT_EQ(v, uint64_t{k}); });
                break;
        }
    }
}

// HM-11
TEST(ConcurrentHashMapTest, MixedStress)
{
    constexpr int kThreads = 8;
    constexpr int kOps = 50000;
    ConcurrentHashMap<uint32_t, uint64_t> m;
    std::atomic<long> inserted{0};
    std::atomic<long> taken{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&m, &inserted, &taken, t] { RandomOps(m, inserted, taken, t, kOps); });
    }
    for (auto& th : threads) {
        th.join();
    }
    EXPECT_EQ(static_cast<long>(m.Size()), inserted.load() - taken.load());
}

// HM-12: identity hashes of consecutive keys must still spread over shards.
TEST(ConcurrentHashMapTest, ShardDistribution)
{
    ConcurrentHashMap<uint32_t, int> m(16);
    std::vector<int> perShard(m.ShardCount(), 0);
    constexpr uint32_t kKeys = 65536;
    for (uint32_t k = 0; k < kKeys; ++k) {
        ++perShard[m.ShardIndex(k)];
    }
    const double mean = static_cast<double>(kKeys) / static_cast<double>(m.ShardCount());
    for (size_t i = 0; i < perShard.size(); ++i) {
        EXPECT_LT(std::abs(perShard[i] - mean), mean * 0.5) << "shard " << i << ": " << perShard[i];
    }
}

// HM-13: hashers that carry state and have no default constructor.
struct SeededHash {
    explicit SeededHash(uint64_t s) : seed(s) {}
    size_t operator()(uint32_t k) const { return static_cast<size_t>(k ^ seed); }
    uint64_t seed;
};

TEST(ConcurrentHashMapTest, StatefulHash)
{
    ConcurrentHashMap<uint32_t, int, SeededHash> m(8, SeededHash(0x9e3779b9u));
    for (uint32_t k = 0; k < 1000; ++k) {
        EXPECT_TRUE(m.Emplace(k, static_cast<int>(k)));
    }
    EXPECT_EQ(m.Size(), 1000u);
    for (uint32_t k = 0; k < 1000; ++k) {
        EXPECT_EQ(m.Get(k), std::optional<int>(static_cast<int>(k)));
    }
    m.Clear();
    EXPECT_TRUE(m.Empty());
    EXPECT_TRUE(m.Emplace(7u, 7));
}

// HM-14: shard count rounding is clamped instead of overflowing.
TEST(ConcurrentHashMapTest, ShardCountClamped)
{
    EXPECT_EQ((ConcurrentHashMap<int, int>(0).ShardCount()), 1u);
    EXPECT_EQ((ConcurrentHashMap<int, int>(5).ShardCount()), 8u);
    using Map = ConcurrentHashMap<int, int>;
    EXPECT_EQ(Map(Map::kMaxShards + 1).ShardCount(), Map::kMaxShards);
    EXPECT_EQ(Map(~size_t{0}).ShardCount(), Map::kMaxShards);
}

// HM-15: a value's destructor may use the same map (here it erases another
// key, as an entry that unregisters something would): Erase and
// InsertOrAssign destroy the old value, and Take the moved-from one, after
// releasing the shard lock. One shard, so all keys share it. Run on its
// own thread, so a deadlock fails the test instead of hanging it.
struct ErasesOnDestroy {
    using Map = ConcurrentHashMap<int, ErasesOnDestroy>;
    Map* map = nullptr;
    int other = 0;
    ErasesOnDestroy() = default;
    ErasesOnDestroy(Map* m, int k) : map(m), other(k) {}
    ErasesOnDestroy(ErasesOnDestroy&& o) noexcept : map(std::exchange(o.map, nullptr)), other(o.other) {}
    ErasesOnDestroy& operator=(ErasesOnDestroy&& o) noexcept
    {
        map = std::exchange(o.map, nullptr);
        other = o.other;
        return *this;
    }
    ~ErasesOnDestroy()
    {
        if (map != nullptr) {
            EXPECT_TRUE(map->Erase(other));
        }
    }
};

// Uses the map in its destructor even when moved from (as Take() leaves
// the stored one).
struct LooksUpOnDestroy {
    using Map = ConcurrentHashMap<int, LooksUpOnDestroy>;
    Map* map = nullptr;
    LooksUpOnDestroy() = default;
    explicit LooksUpOnDestroy(Map* m) : map(m) {}
    LooksUpOnDestroy(LooksUpOnDestroy&& o) noexcept : map(o.map) {}
    LooksUpOnDestroy& operator=(LooksUpOnDestroy&& o) noexcept
    {
        map = o.map;
        return *this;
    }
    ~LooksUpOnDestroy()
    {
        if (map != nullptr) {
            map->Contains(0);
        }
    }
};

// Runs `body` on its own thread; false if it did not finish within 10 s
// (then `body` and what it uses are leaked, as a shard lock is still held).
bool FinishesInTime(std::function<void()> body)
{
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread t([body = std::move(body), done] {
        struct Done { // also when a fatal assertion returns early
            std::atomic<bool>& d;
            ~Done() { d = true; }
        } mark{*done};
        body();
    });
    const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!*done && std::chrono::steady_clock::now() < giveUp) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!*done) {
        t.detach();
        return false;
    }
    t.join();
    return true;
}

TEST(ConcurrentHashMapTest, ValueDestructorMayUseMap)
{
    using Map = ErasesOnDestroy::Map;
    auto* m = new Map(1);
    const bool finished = FinishesInTime([m] {
        EXPECT_TRUE(m->Emplace(1, m, 2));
        EXPECT_TRUE(m->Emplace(2));
        EXPECT_TRUE(m->Erase(1));
        EXPECT_FALSE(m->Contains(2));

        EXPECT_TRUE(m->InsertOrAssign(3, ErasesOnDestroy(m, 4)));
        EXPECT_TRUE(m->Emplace(4));
        EXPECT_FALSE(m->InsertOrAssign(3, ErasesOnDestroy()));
        EXPECT_FALSE(m->Contains(4));
        EXPECT_TRUE(m->Contains(3));
        EXPECT_EQ(m->Size(), 1u);
    });
    EXPECT_TRUE(finished) << "deadlock: a value was destroyed under its shard lock (Erase or InsertOrAssign)";
    if (finished) {
        delete m;
    }

    using TakeMap = LooksUpOnDestroy::Map;
    auto* tm = new TakeMap(1);
    const bool took = FinishesInTime([tm] {
        EXPECT_TRUE(tm->Emplace(5, tm));
        const auto v = tm->Take(5);
        EXPECT_TRUE(v.has_value());
        EXPECT_FALSE(tm->Contains(5));
    });
    EXPECT_TRUE(took) << "deadlock: Take destroyed the moved-from value under its shard lock";
    if (took) {
        delete tm;
    }
}

// HM-21: NodeCache keeps up to kCapacity blocks of one size and hands them
// back last in, first out; other sizes pass through until it is empty.
TEST(NodeCacheTest, KeepsBlocksOfOneSize)
{
    using ibmw::selfdev::concurrent::detail::NodeCache;
    NodeCache c;
    EXPECT_EQ(c.Pop(32), nullptr);
    void* a = ::operator new(32);
    void* b = ::operator new(32);
    void* extra = ::operator new(32);
    void* other = ::operator new(48);
    EXPECT_TRUE(c.Push(a, 32));
    EXPECT_FALSE(c.Push(other, 48)); // holds 32-byte blocks now
    EXPECT_EQ(c.Pop(48), nullptr);
    EXPECT_TRUE(c.Push(b, 32));
    static_assert(NodeCache::kCapacity == 2);
    EXPECT_FALSE(c.Push(extra, 32)); // full
    EXPECT_EQ(c.Pop(32), b);
    EXPECT_EQ(c.Pop(32), a);
    EXPECT_EQ(c.Pop(32), nullptr);
    EXPECT_TRUE(c.Push(other, 48)); // empty: any size
    EXPECT_EQ(c.Pop(48), other);
    if constexpr (sizeof(size_t) > sizeof(uint32_t)) {
        EXPECT_FALSE(c.Push(extra, size_t{UINT32_MAX} + 1));
    }
    ::operator delete(a);
    ::operator delete(b);
    ::operator delete(extra);
    EXPECT_TRUE(c.Push(other, 48)); // freed by ~NodeCache (ASAN/LSAN: no leak)
}

// HM-22: NodeCacheAllocator caches single, normally aligned objects only;
// rebound copies share the cache and compare equal.
TEST(NodeCacheTest, AllocatorRoutesSingleObjects)
{
    using ibmw::selfdev::concurrent::detail::NodeCache;
    using ibmw::selfdev::concurrent::detail::NodeCacheAllocator;
    struct alignas(64) Wide {
        char c[64];
    };
    NodeCache c;
    NodeCache otherCache;
    NodeCacheAllocator<uint64_t> a(&c);
    NodeCacheAllocator<Wide> w(a);
    EXPECT_TRUE(a == w);
    EXPECT_FALSE(a != w);
    EXPECT_TRUE(a != NodeCacheAllocator<uint64_t>(&otherCache));

    uint64_t* one = a.allocate(1);
    a.deallocate(one, 1);
    uint64_t* again = a.allocate(1);
    ASSERT_EQ(again, one); // reused
    uint64_t* many = a.allocate(4);
    a.deallocate(many, 4); // n > 1: not cached
    EXPECT_EQ(c.Pop(4 * sizeof(uint64_t)), nullptr);
    a.deallocate(one, 1);
    EXPECT_EQ(c.Pop(sizeof(uint64_t)), one);
    ::operator delete(one);

    Wide* x = w.allocate(1); // over-aligned: not cached
    EXPECT_EQ(reinterpret_cast<uintptr_t>(x) % alignof(Wide), 0u);
    w.deallocate(x, 1);
    EXPECT_EQ(c.Pop(sizeof(Wide)), nullptr);
}

// HM-23: threads Pop and Push one cache at once; every block ends up either
// cached (freed by ~NodeCache) or deleted by its thread. TSAN: no race;
// ASAN: no leak or double free.
TEST(NodeCacheTest, ConcurrentPushPop)
{
    using ibmw::selfdev::concurrent::detail::NodeCache;
    constexpr int kThreads = 8;
    constexpr int kIters = 20000;
    NodeCache c;
    std::atomic<int> reused{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; ++t) {
        ts.emplace_back([&c, &reused] {
            for (int i = 0; i < kIters; ++i) {
                void* p = c.Pop(24);
                if (p != nullptr) {
                    reused.fetch_add(1, std::memory_order_relaxed);
                } else {
                    p = ::operator new(24);
                }
                static_cast<volatile char*>(p)[0] = 1; // the block is this thread's now
                if (!c.Push(p, 24)) {
                    ::operator delete(p);
                }
            }
        });
    }
    for (auto& th : ts) {
        th.join();
    }
    EXPECT_GT(reused.load(), 0);
}

// HM-24: Clear's dropped map returns its nodes to the shard's cache, which
// the next inserts reuse and the map's destructor frees; Erase, Take and
// InsertOrAssign keep working across reuse. ASAN/LSAN: no leak.
TEST(ConcurrentHashMapTest, NodeReuse)
{
    ConcurrentHashMap<uint32_t, std::string> m(1);
    for (int round = 0; round < 3; ++round) {
        for (uint32_t k = 0; k < 4; ++k) {
            ASSERT_TRUE(m.Emplace(k, std::string(40, static_cast<char>('a' + k))));
        }
        EXPECT_EQ(m.Take(0).value_or(""), std::string(40, 'a'));
        EXPECT_TRUE(m.Erase(1));
        EXPECT_FALSE(m.InsertOrAssign(2, std::string(40, 'z')));
        EXPECT_TRUE(m.Emplace(9, "nine"));
        EXPECT_EQ(m.Get(2).value_or(""), std::string(40, 'z'));
        EXPECT_EQ(m.Get(9).value_or(""), "nine");
        EXPECT_EQ(m.Size(), 3u);
        m.Clear();
        EXPECT_TRUE(m.Empty());
    }
    ASSERT_TRUE(m.Emplace(5, "left for the destructor"));
}

} // namespace concurrent_hash_map_test
