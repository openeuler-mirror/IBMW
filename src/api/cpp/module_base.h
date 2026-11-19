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

#pragma once

#include <cstdio>
#include <optional>
#include <string_view>

#include "c/driver_slot.h"
#include "c/module_base.h"
#include "cpp/core.h"
#include "cpp/util/string.h"

namespace ibmw {

/**
 * @brief All modules need inherit this interface class
 *
 */
class Module {
public:
    Module() : base_(GenBase(this)) {}
    virtual ~Module() = default;

    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;

    /**
     * @brief Get module info
     *
     * @return module info
     */
    virtual ModuleDescriptor Info() const = 0;

    /**
     * @brief Called when the module is loaded by the framework
     *
     * @param rt Runtime handle providing access to framework services
     * @return load result
     */
    virtual bool Setup(Runtime rt) = 0;

    /**
     * @brief Called when the framework starts running
     *
     * @return start result
     */
    virtual bool Run() = 0;

    /**
     * @brief Called when the framework stops running
     *
     */
    virtual void Stop() = 0;

    /**
     * @brief OPTIONAL hook called by the framework after Engine::Initialize
     *        and before Engine::Start, once per (this module, broadcast
     *        transport driver). Typed-slot dispatch lets a module receive
     *        a typed pointer to a transport driver implementation when it
     *        needs direct driver access for zero-copy loan APIs.
     *
     * Default implementation is a no-op. Modules opt in via the
     * `IBMW_USE_DRIVER(DriverT, member_ptr)` macro (single-driver) or
     * `IBMW_USE_DRIVERS(...)` (multi-driver), which generate an override
     * that compares the broadcast slot id against `DriverT::kStableDriverId`
     * (typed at compile time, no string comparison) and stores the typed
     * pointer into the supplied member.
     *
     * Direct user overrides of this hook are discouraged: cast of `void*`
     * to a transport-specific concrete type couples user code to a
     * transport plugin and is policed by the R7 red-line in
     * check_red_lines.sh. Prefer the typed transport-agnostic APIs
     * (`ibmw::transport::SenderAccess<T>`, `ReceiverAccess<T>`,
     * `LoanedSample<T>`, `LoanedSubscriber<T>`); use the macros above
     * only for legitimate direct-driver-access needs (e.g. perf benches),
     * which are audited as transport-coupled by design (R10).
     *
     * @param slotId    Stable 64-bit driver slot id (FNV-1a of stable id).
     * @param driverPtr Type-erased driver pointer; user macro casts to
     *                   the concrete DriverT*.
     */
    virtual void SetDriverSlot(ibmw_driver_slot_t slotId, void* driverPtr)
    {
        (void)slotId;
        (void)driverPtr;
    }

    /**
     * @brief Get native handle
     *
     * @return Native handle
     */
    const ibmw_module_base_t* NativeHandle() const { return &base_; }

private:
    static ibmw_module_base_t GenBase(void* ctx)
    {
        return ibmw_module_base_t{
            .info = [](void* ctx) -> ibmw_module_info_t {
                try {
                    auto moduleInfo = static_cast<Module*>(ctx)->Info();
                    return ibmw_module_info_t{.module_name = ibmw::util::ToIbmwStringView(moduleInfo.module_name),
                                              .major_version = moduleInfo.major_version,
                                              .minor_version = moduleInfo.minor_version,
                                              .patch_version = moduleInfo.patch_version,
                                              .build_version = moduleInfo.build_version,
                                              .author = ibmw::util::ToIbmwStringView(moduleInfo.author),
                                              .description = ibmw::util::ToIbmwStringView(moduleInfo.description)};
                } catch (...) {
                    return ibmw_module_info_t{};
                }
            },
            .setup = [](void* ctx, const ibmw_core_base_t* corePtr) -> bool {
                auto* modulePtr = static_cast<Module*>(ctx);

                // An incompatible core fails this module's setup; there is no
                // logger to report through yet.
                std::optional<Runtime> runtime;
                try {
                    runtime.emplace(corePtr);
                } catch (const std::exception& e) {
                    // Best effort: a failed write to stderr is not reported further.
                    static_cast<void>(
                        std::fprintf(stderr, "[IBMW ERROR] Module setup rejected the core: %s\n", e.what()));
                    return false;
                }
                modulePtr->core_ptr_ = corePtr;

                try {
                    return modulePtr->Setup(*runtime);
                } catch (const std::exception& e) {
                    MW_LOG(Runtime(modulePtr->core_ptr_).GetLogger(), ibmw::common::util::kLogLevelError,
                           "Setup module get exception: {}", e.what());
                    return false;
                } catch (...) {
                    MW_LOG(Runtime(modulePtr->core_ptr_).GetLogger(), ibmw::common::util::kLogLevelError,
                           "Setup module get unknown exception.");
                    return false;
                }
            },
            .run = [](void* ctx) -> bool {
                auto* modulePtr = static_cast<Module*>(ctx);

                try {
                    return modulePtr->Run();
                } catch (const std::exception& e) {
                    MW_LOG(Runtime(modulePtr->core_ptr_).GetLogger(), ibmw::common::util::kLogLevelError,
                           "Run module get exception: {}", e.what());
                    return false;
                } catch (...) {
                    MW_LOG(Runtime(modulePtr->core_ptr_).GetLogger(), ibmw::common::util::kLogLevelError,
                           "Run module get unknown exception.");
                    return false;
                }
            },
            .stop =
                [](void* ctx) {
                    auto* modulePtr = static_cast<Module*>(ctx);

                    try {
                        modulePtr->Stop();
                    } catch (const std::exception& e) {
                        MW_LOG(Runtime(modulePtr->core_ptr_).GetLogger(), ibmw::common::util::kLogLevelError,
                               "Stop module get exception: {}", e.what());
                    } catch (...) {
                        MW_LOG(Runtime(modulePtr->core_ptr_).GetLogger(), ibmw::common::util::kLogLevelError,
                               "Stop module get unknown exception.");
                    }
                },
            .set_driver_slot =
                [](void* ctx, ibmw_driver_slot_t slotId, void* driverPtr) {
                    try {
                        static_cast<Module*>(ctx)->SetDriverSlot(slotId, driverPtr);
                    } catch (...) {
                        // Exceptions must not cross the C ABI; the slot simply stays unset.
                    }
                },
            .ctx = ctx};
    }

private:
    const ibmw_module_base_t base_;
    const ibmw_core_base_t* core_ptr_ = nullptr;
};

} // namespace ibmw

// ---------------------------------------------------------------------------
// IBMW_USE_DRIVER — typed-slot driver opt-in (single-driver case).
// Generates an override of `ibmw::Module::SetDriverSlot` that compares the
// broadcast slot id against `DriverT::kStableDriverId` (typed at compile
// time, no string comparison) and, on match, stores a `DriverT*` into the
// supplied member pointer.
// Usage (inside `class MyModule : public ibmw::Module { ... };`):
//   class MyModule : public ibmw::Module {
//    public:
//     // ... Setup / Run / Stop / Info ...
//    private:
//     ibmw::runtime::core::transport::IceoryxTransportDriver* iox_drv_ = nullptr;
//     IBMW_USE_DRIVER(ibmw::runtime::core::transport::IceoryxTransportDriver,
//                     iox_drv_)
//   };
// Constraints:
//   - DriverT must publish a `static constexpr ibmw_driver_slot_t
//     kStableDriverId` constant (provided automatically by the
//     `IBMW_DECLARE_DRIVER_SLOT` macro on the driver header).
//   - Single-driver opt-in only. For modules needing more than one
//     transport driver, use `IBMW_USE_DRIVERS(...)` below.
// ---------------------------------------------------------------------------
#define IBMW_USE_DRIVER(DriverT, member_ptr)                                \
public:                                                                     \
    void SetDriverSlot(ibmw_driver_slot_t slotId, void* driverPtr) override \
    {                                                                       \
        if (slotId == IBMW_DRIVER_ID(DriverT)) {                            \
            (member_ptr) = static_cast<DriverT*>(driverPtr);                \
        }                                                                   \
    }                                                                       \
                                                                            \
private:

// ---------------------------------------------------------------------------
// IBMW_USE_DRIVERS — typed-slot driver opt-in (multi-driver case).
// Variadic counterpart of IBMW_USE_DRIVER above. Generates an override of
// `ibmw::Module::SetDriverSlot` that dispatches the broadcast slot id to one
// of N driver entries, each declared via the IBMW_DRIVER_ENTRY(DriverT,
// member_ptr) helper. Each entry contributes a constexpr slot id check + a
// typed pointer assignment; on first match the dispatch returns. On no
// match the override is a no-op (matches the base-class default).
// Implementation notes:
//   - Uses C++17 fold expression over a parameter pack of zero-argument
//     lambdas, each wrapping one (DriverT, member) pair. The fold short
//     circuits on the first lambda that returns true (a slot match).
//   - Compile-time guarantee: each entry references DriverT::kStableDriverId
//     directly, so a typo in the driver name fails at compile time.
//   - All pointer casts go through static_cast<DriverT*>; no reinterpret.
//   - Inserted as `public: ... private:` to match the IBMW_USE_DRIVER
//     surface; class default access is restored after the macro.
// Constraints:
//   - Each DriverT must publish `static constexpr const char* kStableDriverId`
//     (provided automatically by IBMW_DECLARE_DRIVER_SLOT in the driver
//     header).
//   - Members must be assignable from DriverT* (typically T* member fields).
//   - At least one IBMW_DRIVER_ENTRY argument is required; the macro is not
//     valid with zero entries (use the base-class no-op default for that).
// Usage:
//   class MultiDriverModule : public ibmw::Module {
//    public:
//     // ... Setup / Run / Stop / Info ...
//    private:
//     ibmw::runtime::core::transport::DdsTransportDriver*    dds_drv_ = nullptr;
//     ibmw::runtime::core::transport::IceoryxTransportDriver* iox_drv_ = nullptr;
//     IBMW_USE_DRIVERS(
//         IBMW_DRIVER_ENTRY(ibmw::runtime::core::transport::DdsTransportDriver,
//                           dds_drv_),
//         IBMW_DRIVER_ENTRY(ibmw::runtime::core::transport::IceoryxTransportDriver,
//                           iox_drv_))
//   };
// ---------------------------------------------------------------------------

// Each IBMW_DRIVER_ENTRY expands to an immediately-invoked lambda
// expression (IIFE) that evaluates to a `bool`: `true` on slot match
// (after storing the typed pointer into the member) or `false` on miss.
// The lambda captures `slotId` and `driverPtr` from the enclosing
// SetDriverSlot override scope by reference (and `this` for the member).
// Because each entry is already a `bool` value (not a callable), the
// IBMW_USE_DRIVERS macro folds them via a braced-init array
// `bool results[] = { __VA_ARGS__ };`. This dodges the comma-operator
// pitfall that would otherwise reduce a `(entry1, entry2)()` form to a
// single invocation of `entry2()`.
#define IBMW_DRIVER_ENTRY(DriverT, member_ptr)               \
    ([this, &slotId, &driverPtr]() -> bool {                 \
        if (slotId == IBMW_DRIVER_ID(DriverT)) {             \
            (member_ptr) = static_cast<DriverT*>(driverPtr); \
            return true;                                     \
        }                                                    \
        return false;                                        \
    }())

#define IBMW_USE_DRIVERS(...)                                               \
public:                                                                     \
    void SetDriverSlot(ibmw_driver_slot_t slotId, void* driverPtr) override \
    {                                                                       \
        (void)slotId;                                                       \
        (void)driverPtr;                                                    \
        bool ibmwUseDriversResults[] = {__VA_ARGS__};                       \
        (void)ibmwUseDriversResults;                                        \
    }                                                                       \
                                                                            \
private:
