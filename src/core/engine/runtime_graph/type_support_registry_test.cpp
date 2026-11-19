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

#include "engine/runtime_graph/type_support_registry.h"

#include <dlfcn.h>
#include <filesystem>
#include <future>
#include <gtest/gtest.h>

namespace ibmw::runtime::core::runtime_graph {
namespace {
using namespace std::chrono_literals;

class TypeSupportRegistryTest : public testing::Test {
protected:
    void SetUp() override
    {
        library_ = ::dlopen(TYPE_SUPPORT_V1_FIXTURE_PATH, RTLD_NOW | RTLD_LOCAL);
        ASSERT_NE(library_, nullptr);
        set_hook_ = reinterpret_cast<SetHook>(::dlsym(library_, "SetTypeSupportLoadHook"));
        count_ = reinterpret_cast<unsigned (*)()>(::dlsym(library_, "TypeSupportLoadCount"));
        ASSERT_NE(set_hook_, nullptr);
        ASSERT_NE(count_, nullptr);
        set_hook_(nullptr, nullptr);
        std::string path = (std::filesystem::temp_directory_path() / "ibmw-typesupport-registry-XXXXXX").string();
        ASSERT_NE(::mkdtemp(path.data()), nullptr);
        directory_ = path;
    }
    void TearDown() override
    {
        if (set_hook_) {
            set_hook_(nullptr, nullptr);
        }
        if (library_) {
            ::dlclose(library_);
        }
        if (!directory_.empty()) {
            std::filesystem::remove_all(directory_);
        }
    }
    using SetHook = void (*)(void (*)(void*), void*);
    void* library_ = nullptr;
    SetHook set_hook_ = nullptr;
    unsigned (*count_)() = nullptr;
    std::filesystem::path directory_;
};

TEST_F(TypeSupportRegistryTest, RepeatedDiscoveryLoadsCanonicalPackageOnlyOnce)
{
    TypeSupportRegistry registry;
    const auto alias = directory_ / "alias.so";
    std::filesystem::create_symlink(TYPE_SUPPORT_V1_FIXTURE_PATH, alias);
    constexpr unsigned repeatCount = 20;
    for (unsigned i = 0; i < repeatCount; ++i) {
        registry.Load(TYPE_SUPPORT_V1_FIXTURE_PATH);
        EXPECT_TRUE(registry.TryLoad(alias.string()));
        registry.Load((directory_ / "." / "alias.so").string());
    }
    EXPECT_EQ(count_(), 1u);
    EXPECT_TRUE(registry.Find("json:fixture.Message"));
    EXPECT_TRUE(registry.FindSchema("json:fixture.Message", "json"));
    EXPECT_EQ(registry.PackagePath("json:fixture.Message"),
              std::filesystem::canonical(TYPE_SUPPORT_V1_FIXTURE_PATH).string());
    EXPECT_FALSE(registry.TryLoad((directory_ / "missing.so").string()));
}

TEST_F(TypeSupportRegistryTest, ExistingLookupsProceedWhileAnotherPackageLoads)
{
    TypeSupportRegistry registry;
    registry.Load(TYPE_SUPPORT_V1_FIXTURE_PATH);
    // A separate DSO holds a second package load at a known point, without
    // requiring the build directory and /tmp to share a filesystem.
    const auto second = directory_ / "second.so";
    std::filesystem::copy_file(TYPE_SUPPORT_V1_FIXTURE_PATH, second);
    const auto closeLibrary = [](void* handle) { ::dlclose(handle); };
    std::unique_ptr<void, decltype(closeLibrary)> secondLibrary(::dlopen(second.c_str(), RTLD_NOW | RTLD_LOCAL),
                                                                closeLibrary);
    ASSERT_NE(secondLibrary, nullptr);
    const auto setSecondHook = reinterpret_cast<SetHook>(::dlsym(secondLibrary.get(), "SetTypeSupportLoadHook"));
    const auto secondCount = reinterpret_cast<unsigned (*)()>(::dlsym(secondLibrary.get(), "TypeSupportLoadCount"));
    ASSERT_NE(setSecondHook, nullptr);
    ASSERT_NE(secondCount, nullptr);
    struct Gate {
        std::promise<void> entered;
        std::promise<void> release;
        std::shared_future<void> released = release.get_future().share();
    } gate;
    auto entered = gate.entered.get_future();
    setSecondHook(
        [](void* context) {
            auto& gate = *static_cast<Gate*>(context);
            gate.entered.set_value();
            gate.released.wait();
        },
        &gate);
    auto loading = std::async(std::launch::async, [&registry, &second] { registry.Load(second.string()); });
    const auto started = entered.wait_for(2s);
    auto lookup = std::async(std::launch::async, [&registry] {
        return static_cast<bool>(registry.Find("json:fixture.Message")) &&
               registry.FindSchema("json:fixture.Message", "json").has_value();
    });
    const auto ready = lookup.wait_for(500ms);
    gate.release.set_value();
    loading.get();
    EXPECT_EQ(secondCount(), 1u);
    setSecondHook(nullptr, nullptr);
    EXPECT_EQ(started, std::future_status::ready);
    EXPECT_EQ(ready, std::future_status::ready);
    EXPECT_TRUE(lookup.get());
    EXPECT_EQ(count_(), 1u);
}

// COMM-032: a package rejected half way leaves no entry behind; its library
// is already unloaded when the error is reported.
TEST_F(TypeSupportRegistryTest, RejectedPackageLeavesNoEntries)
{
    TypeSupportRegistry registry;
    EXPECT_ANY_THROW(registry.Load(TYPE_SUPPORT_DUPLICATE_TYPE_V1_FIXTURE_PATH));
    const auto rejected = std::filesystem::canonical(TYPE_SUPPORT_DUPLICATE_TYPE_V1_FIXTURE_PATH).string();
    EXPECT_FALSE(registry.Find("json:fixture.Message"));
    EXPECT_FALSE(registry.Find("json:fixture.Message", rejected));
    EXPECT_FALSE(registry.FindSchema("json:fixture.Message", "json"));
    EXPECT_ANY_THROW(registry.Load(TYPE_SUPPORT_DUPLICATE_TYPE_V1_FIXTURE_PATH));

    registry.Load(TYPE_SUPPORT_V1_FIXTURE_PATH);
    EXPECT_TRUE(registry.Find("json:fixture.Message"));
    EXPECT_EQ(registry.PackagePath("json:fixture.Message"),
              std::filesystem::canonical(TYPE_SUPPORT_V1_FIXTURE_PATH).string());
    EXPECT_TRUE(registry.FindSchema("json:fixture.Message", "json"));
}
} // namespace
} // namespace ibmw::runtime::core::runtime_graph
