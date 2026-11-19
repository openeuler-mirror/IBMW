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

#include <string>

#include "engine/module/package_loader.h"

namespace ibmw::runtime::core::module {
namespace {

int LiveModules(PackageLoader& loader)
{
    auto* live = reinterpret_cast<int (*)()>(loader.GetDynamicLib().GetSymbol("IbmwPkgFixtureLiveModules"));
    return live == nullptr ? -1 : live();
}

std::string LoadError(PackageLoader& loader, const char* path, const std::vector<std::string>& enable_modules = {})
{
    try {
        loader.LoadPkg(path, {}, enable_modules);
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

// CORE-023: a module failing the name check destroys the ones created before.
TEST(PackageLoaderTest, FailedLoadDestroysModulesCreatedBefore)
{
    PackageLoader loader;
    EXPECT_NE(LoadError(loader, PKG_FIXTURE_PATH).find("renamed"), std::string::npos);
    EXPECT_EQ(LiveModules(loader), 0);
    EXPECT_TRUE(loader.GetLoadedModuleNameList().empty());
    EXPECT_EQ(loader.GetModule("m0"), nullptr);
}

TEST(PackageLoaderTest, ModulesOutsideTheFailureStayLoaded)
{
    PackageLoader loader;
    EXPECT_EQ(LoadError(loader, PKG_FIXTURE_PATH, {"m0", "m1"}), "");
    EXPECT_EQ(LiveModules(loader), 2);
    EXPECT_NE(loader.GetModule("m1"), nullptr);
    loader.UnLoadPkg(); // the fixture's module count is process wide
}

// CORE-021: the module count of a package is bounded before its name list is read.
TEST(PackageLoaderTest, ModuleCountIsBounded)
{
    PackageLoader loader;
    EXPECT_NE(LoadError(loader, PKG_TOO_MANY_FIXTURE_PATH).find("modules"), std::string::npos);
    EXPECT_EQ(LiveModules(loader), 0);
}

// CORE-021: only the versioned package entry is accepted; nothing of a
// rejected library's modules is created.
TEST(PackageLoaderTest, UnversionedEntryAsksForRebuild)
{
    PackageLoader loader;
    const auto error = LoadError(loader, PKG_LEGACY_FIXTURE_PATH);
    EXPECT_NE(error.find("older IBMW package ABI"), std::string::npos) << error;
    EXPECT_EQ(LiveModules(loader), 0);
}

TEST(PackageLoaderTest, WrongVersionOrShortEntryIsRejected)
{
    for (const char* path : {PKG_BAD_VERSION_FIXTURE_PATH, PKG_SHORT_FIXTURE_PATH}) {
        PackageLoader loader;
        const auto error = LoadError(loader, path);
        EXPECT_NE(error.find("package ABI version"), std::string::npos) << path << ": " << error;
        EXPECT_EQ(LiveModules(loader), 0) << path;
    }
}

} // namespace
} // namespace ibmw::runtime::core::module
