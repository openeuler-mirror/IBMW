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

#include <utility>

#include "base/exception.h"

namespace ibmw::runtime::core::runtime_graph {

void TypeSupportRegistry::Load(std::string_view packagePath)
{
    MW_ASSERT(TryLoad(packagePath), "Library '{}' is not a TypeSupport package.", packagePath);
}

bool TypeSupportRegistry::TryLoad(std::string_view packagePath)
{
    std::lock_guard loadLock(load_mutex_);
    std::string requestKey(packagePath);
    // Bare library names retain dlopen's search semantics, even if a file with
    // that name exists in the current directory.
    if (packagePath.find('/') != std::string_view::npos) {
        std::error_code error;
        const auto canonical = std::filesystem::canonical(packagePath, error);
        if (!error) {
            requestKey = canonical.string();
        }
    }
    if (loaded_package_paths_.contains(requestKey)) {
        return true;
    }
    auto loader = std::make_unique<ibmw::extension::TypeSupportPackageLoader>();
    if (!loader->TryLoad(packagePath)) {
        return false;
    }
    const auto resolvedPath = loader->ResolvedPath();
    if (loaded_package_paths_.contains(resolvedPath)) {
        loader->Unload();
        loaded_package_paths_.emplace(requestKey);
        return true;
    }
    {
        std::lock_guard lock(mutex_);
        RegisterLoaded(resolvedPath, std::move(loader));
    }
    loaded_package_paths_.emplace(resolvedPath);
    loaded_package_paths_.emplace(requestKey);
    return true;
}

void TypeSupportRegistry::RegisterLoaded(std::string packagePath,
                                         std::unique_ptr<ibmw::extension::TypeSupportPackageLoader> loader)
{
    // The whole package is checked before any lookup can see it: a rejected
    // package must not leave entries that point into its unloaded library.
    std::vector<std::pair<std::string, TypeSupportEntry>> types;
    std::unordered_map<std::string, TypeSupportEntry> qualified;
    for (const auto* item : loader->TypeSupports()) {
        ibmw::util::TypeSupportRef typeSupport(item);
        std::string typeName(typeSupport.TypeName());
        TypeSupportEntry entry{packagePath, typeSupport};
        auto key = PackageTypeKey(packagePath, typeName);
        MW_ASSERT(!type_support_by_package_name_.contains(key) && qualified.emplace(std::move(key), entry).second,
                  "Duplicate msg type '{}' in TypeSupport package {}.", typeName, packagePath);
        types.emplace_back(std::move(typeName), std::move(entry));
    }
    std::unordered_map<std::string, ibmw::util::SchemaDescriptor> schemas;
    for (const auto* item : loader->SchemaSupports()) {
        auto descriptor = ibmw::util::SchemaSupportRef(item).ToDescriptor();
        ValidateSchema(descriptor);
        auto key = SchemaKey(descriptor.type_name, descriptor.serialization_type);
        if (const auto existing = schemas_.find(key); existing != schemas_.end()) {
            RequireSameSchema(existing->second, descriptor);
        }
        const auto [staged, inserted] = schemas.emplace(std::move(key), descriptor);
        if (!inserted) {
            RequireSameSchema(staged->second, descriptor);
        }
    }

    loaders_.reserve(loaders_.size() + 1);
    type_support_by_package_name_.merge(qualified);
    for (auto& [typeName, entry] : types) {
        // Package-qualified lookup remains available; the first unqualified
        // registration is kept deterministic.
        type_support_by_name_.emplace(std::move(typeName), std::move(entry));
    }
    schemas_.merge(schemas);
    loaders_.emplace_back(std::move(loader));
}

void TypeSupportRegistry::ValidateSchema(const ibmw::util::SchemaDescriptor& descriptor)
{
    MW_ASSERT(!descriptor.type_name.empty(), "Schema type name cannot be empty.");
    MW_ASSERT(!descriptor.serialization_type.empty(), "Schema serialization type cannot be empty for '{}'.",
              descriptor.type_name);
    MW_ASSERT(!descriptor.schema_name.empty(), "Schema name cannot be empty for '{}'.", descriptor.type_name);
    MW_ASSERT(!descriptor.schema_encoding.empty(), "Schema encoding cannot be empty for '{}'.", descriptor.type_name);
    MW_ASSERT(!descriptor.schema_data.empty(), "Schema data cannot be empty for '{}'.", descriptor.type_name);
    MW_ASSERT(!descriptor.schema_hash.empty(), "Schema hash cannot be empty for '{}'.", descriptor.type_name);
    MW_ASSERT(descriptor.schema_hash == ibmw::util::ComputeSchemaHash(descriptor.schema_data),
              "Schema hash mismatch for '{}'.", descriptor.type_name);
}

void TypeSupportRegistry::RequireSameSchema(const ibmw::util::SchemaDescriptor& old,
                                            const ibmw::util::SchemaDescriptor& descriptor)
{
    MW_ASSERT(old.schema_hash == descriptor.schema_hash && old.schema_name == descriptor.schema_name &&
                  old.schema_encoding == descriptor.schema_encoding && old.schema_data == descriptor.schema_data,
              "Conflicting Schema Support for type '{}' and serialization '{}'.", descriptor.type_name,
              descriptor.serialization_type);
}

ibmw::util::TypeSupportRef TypeSupportRegistry::Find(std::string_view msgType, std::string_view packagePath) const
{
    std::lock_guard lock(mutex_);
    if (!packagePath.empty()) {
        const auto exact = type_support_by_package_name_.find(PackageTypeKey(packagePath, msgType));
        if (exact != type_support_by_package_name_.end()) {
            return exact->second.type_support;
        }
    }
    const auto found = type_support_by_name_.find(std::string(msgType));
    return found == type_support_by_name_.end() ? ibmw::util::TypeSupportRef{} : found->second.type_support;
}

std::string TypeSupportRegistry::PackagePath(std::string_view msgType, std::string_view packagePath) const
{
    std::lock_guard lock(mutex_);
    if (!packagePath.empty()) {
        const auto exact = type_support_by_package_name_.find(PackageTypeKey(packagePath, msgType));
        if (exact != type_support_by_package_name_.end()) {
            return exact->second.package_path;
        }
    }
    const auto found = type_support_by_name_.find(std::string(msgType));
    return found == type_support_by_name_.end() ? std::string{} : found->second.package_path;
}

std::optional<ibmw::util::SchemaDescriptor> TypeSupportRegistry::FindSchema(std::string_view msgType,
                                                                            std::string_view serializationType) const
{
    std::lock_guard lock(mutex_);
    const auto found = schemas_.find(SchemaKey(msgType, serializationType));
    return found == schemas_.end() ? std::nullopt : std::optional<ibmw::util::SchemaDescriptor>(found->second);
}

std::string TypeSupportRegistry::PackageTypeKey(std::string_view packagePath, std::string_view msgType)
{
    return std::string(packagePath) + '\0' + std::string(msgType);
}

std::string TypeSupportRegistry::SchemaKey(std::string_view msgType, std::string_view serializationType)
{
    return std::string(msgType) + '\0' + std::string(serializationType);
}

} // namespace ibmw::runtime::core::runtime_graph
