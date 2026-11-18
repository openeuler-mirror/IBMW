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

set_namespace()

add_subdirectory(extension_api)
add_subdirectory(engine)
# The host CLI is not part of the target runtime. Its reporter host ABI link
# uses a generator expression unsupported by the OHOS cross-linker.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "OHOS")
  add_subdirectory(main)
endif()
