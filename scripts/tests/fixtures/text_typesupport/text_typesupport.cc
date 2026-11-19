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

#include <stdexcept>
#include "Inheritance.hpp"
#include "Names.hpp"

namespace {
// Distinct field values, so a field mixed up by the codec shows up as a mismatch.
constexpr int BASE_VALUE = 4;
constexpr int MIDDLE_VALUE = 5;
constexpr int DERIVED_VALUE = 6;
// Value of the single field a partial JSON object overwrites.
constexpr int UPDATED_BASE_VALUE = 9;
} // namespace

void Check(bool value)
{
    if (!value) {
        throw std::runtime_error("JSON codec regression");
    }
}
int main()
{
    inheritance::Derived original;
    original.base_value(BASE_VALUE);
    original.middle_value(MIDDLE_VALUE);
    original.derived_value(DERIVED_VALUE);
    original.bounded_values({7, 8});
    const auto json = IbmwToJson(original);
    Check(json == ibmw::util::text::Json({{"base_value", BASE_VALUE},
                                          {"middle_value", MIDDLE_VALUE},
                                          {"derived_value", DERIVED_VALUE},
                                          {"bounded_values", {7, 8}}}));
    inheritance::Derived restored;
    IbmwFromJson(json, restored);
    Check(restored == original);
    IbmwFromJson({{"base_value", UPDATED_BASE_VALUE}}, restored);
    Check(restored.base_value() == UPDATED_BASE_VALUE && restored.derived_value() == DERIVED_VALUE);
    bool rejected = false;
    try {
        IbmwFromJson({{"bounded_values", {1, 2, 3}}}, restored);
    } catch (const std::exception&) {
        rejected = true;
    }
    Check(rejected);
    const auto check_struct = [](auto object) {
        IbmwFromJson({{"member_value", 42}}, object);
        Check(IbmwToJson(object).at("member_value") == 42);
    };
    check_struct(::value{});
    check_struct(names::value{});
    check_struct(names::output{});
    check_struct(names::result{});
    enums::value enumeration;
    IbmwFromJson("second", enumeration);
    Check(enumeration == enums::value::second && IbmwToJson(enumeration) == "second");
    enums::output output;
    IbmwFromJson("third", output);
    Check(IbmwToJson(output) == "third");
    enums::result result;
    IbmwFromJson("fifth", result);
    Check(IbmwToJson(result) == "fifth");
}
