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

#ifndef DMA_BROKER_TEST_HELPERS_HPP
#define DMA_BROKER_TEST_HELPERS_HPP

#include "dma_broker/roudi/roudi_config.h"

#include <atomic>
#include <cstdint>
#include <string>

#include <sys/mman.h>
#include <unistd.h>

namespace dma_broker::test {

inline std::string UniqueShmName(const char* prefix)
{
    static std::atomic<uint32_t> counter{0U};
    return std::string{"/"} + prefix + "_" + std::to_string(::getpid()) + "_" +
           std::to_string(counter.fetch_add(1U, std::memory_order_relaxed));
}

inline void CleanupShm(const std::string& name)
{
    ::shm_unlink(name.c_str());
}

inline BrokerConfig MakeBrokerConfig()
{
    BrokerConfig cfg;
    PoolSpec pool0;
    pool0.name = "pool0";
    pool0.kind = PayloadPoolKind::GENERAL;
    pool0.kindSet = true;
    pool0.chunkSize = 64U;
    pool0.chunkCount = 4U;
    cfg.pools.push_back(pool0);

    PoolSpec pool1;
    pool1.name = "pool1";
    pool1.kind = PayloadPoolKind::GENERAL;
    pool1.kindSet = true;
    pool1.chunkSize = 128U;
    pool1.chunkCount = 4U;
    cfg.pools.push_back(pool1);
    return cfg;
}

} // namespace dma_broker::test

#endif // DMA_BROKER_TEST_HELPERS_HPP
