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

#include <engine/type_support_pkg_loader.h>

#include <cpp/util/schema_support.h>
#include <cpp/util/type_support.h>

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {

// Program name plus the sidecar path.
constexpr int EXPECTED_ARGC = 2;

void Require(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << "installed TypeSupport failure: " << message << '\n';
    std::exit(1);
  }
}

}  // namespace

int main(int argc, char** argv) {
  Require(argc == EXPECTED_ARGC, "expected the installed sidecar path");
  ibmw::runtime::core::util::TypeSupportPkgLoader loader;
  loader.LoadTypeSupportPkg(argv[1]);

  const auto types = loader.GetTypeSupportArray();
  Require(types.size() == 1, "unexpected TypeSupport entry count");
  const ibmw::util::TypeSupportRef type(types.front());
  Require(type.TypeName() == "json:installed_typesupport.Record",
          "unexpected type name");
  Require(type.DefaultSerializationType() == "json",
          "unexpected serialization type");
  void* value = type.Create();
  Require(value != nullptr, "create callback returned null");
  type.Destroy(value);

  const auto schemas = loader.GetSchemaSupportArray();
  Require(schemas.size() == 1, "unexpected SchemaSupport entry count");
  const ibmw::util::SchemaSupportRef schema(schemas.front());
  Require(schema.TypeName() == type.TypeName(),
          "TypeSupport and SchemaSupport type names differ");
  Require(schema.SerializationType() == "json",
          "unexpected schema serialization type");
  Require(schema.SchemaName() == "installed_typesupport.Record",
          "unexpected schema name");
  Require(schema.SchemaEncoding() == "jsonschema",
          "unexpected schema encoding");
  Require(!schema.SchemaData().empty(), "schema data is empty");
  Require(schema.SchemaHash() ==
              ibmw::util::ComputeSchemaHash(schema.SchemaData()),
          "schema hash does not match schema data");
  std::cout << "PASS installed TypeSupport and SchemaSupport\n";
}
