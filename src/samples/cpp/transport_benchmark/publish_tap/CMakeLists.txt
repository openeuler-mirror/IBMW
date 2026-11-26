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

add_executable(ibmw_publish_tap_benchmark publish_tap_benchmark.cpp)
target_compile_features(ibmw_publish_tap_benchmark PRIVATE cxx_std_20)
target_link_libraries(ibmw_publish_tap_benchmark PRIVATE
  ibmw::core::engine
  ibmw_samples_cpp_transport_benchmark_bench_common)
