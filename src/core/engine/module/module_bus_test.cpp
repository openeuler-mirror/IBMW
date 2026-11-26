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

#include <gtest/gtest.h>

#include "cpp/module_base.h"
#include "engine/module/module_bus.h"

namespace ibmw::runtime::core::module {
namespace {

// CORE-024: a directly registered module's ctx is never cast to ibmw::Module.

struct CModule {
    ibmw_driver_slot_t slot = 0;
    void* driver = nullptr;
};

ibmw_module_base_t CModuleBase(CModule* module, bool withCallback)
{
    ibmw_module_base_t base{};
    if (withCallback) {
        base.set_driver_slot = [](void* ctx, ibmw_driver_slot_t slotId, void* driverPtr) {
            auto* m = static_cast<CModule*>(ctx);
            m->slot = slotId;
            m->driver = driverPtr;
        };
    }
    base.ctx = module;
    return base;
}

class SlotModule : public ibmw::Module {
public:
    ibmw::ModuleDescriptor Info() const override { return {}; }
    bool Setup(ibmw::Runtime) override { return true; }
    bool Run() override { return true; }
    void Stop() override {}
    void SetDriverSlot(ibmw_driver_slot_t slotId, void* driverPtr) override
    {
        slot = slotId;
        driver = driverPtr;
    }

    ibmw_driver_slot_t slot = 0;
    void* driver = nullptr;
};

TEST(ModuleBusDriverSlot, ReachesEachModuleThroughItsOwnCallback)
{
    int driver = 0;
    CModule withCallback;
    // Holds bytes that would be read as a vtable if ctx were cast to ibmw::Module.
    CModule withoutCallback{0x5a5a5a5a5a5a5a5aULL, reinterpret_cast<void*>(0x5a5a5a5a5a5a5a5aULL)};
    const ibmw_module_base_t cBase = CModuleBase(&withCallback, true);
    const ibmw_module_base_t noCallbackBase = CModuleBase(&withoutCallback, false);
    SlotModule cppModule;

    ModuleBus bus;
    bus.RegisterModule(&cBase);
    bus.RegisterModule(&noCallbackBase);
    bus.RegisterModule(cppModule.NativeHandle());
    bus.BroadcastDriverSlot(42, &driver);

    EXPECT_EQ(withCallback.slot, 42u);
    EXPECT_EQ(withCallback.driver, &driver);
    EXPECT_EQ(withoutCallback.slot, 0x5a5a5a5a5a5a5a5aULL);
    EXPECT_EQ(cppModule.slot, 42u);
    EXPECT_EQ(cppModule.driver, &driver);
}

} // namespace
} // namespace ibmw::runtime::core::module
