#!/bin/sh
# Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Compiler launcher for the OHOS IBMW build: silences two clang-only diagnostics
# in IBMW core headers (runtime_graph_subsystem.h -Winconsistent-missing-override;
# ibmw_discovery_provider.h -Wreturn-type-c-linkage) that -Werror turns fatal.
exec "$@" -Wno-inconsistent-missing-override -Wno-return-type-c-linkage
