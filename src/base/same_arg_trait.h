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

#include <concepts>
#include <tuple>

namespace ibmw::common::util {
template <typename T>
struct function_args;

template <typename R, typename... Args>
struct function_args<R(Args...)> {
    using type = std::tuple<Args...>;
};

template <typename R, typename C, typename... Args>
struct function_args<R (C::*)(Args...)> {
    using type = std::tuple<Args...>;
};

template <typename R, typename C, typename... Args>
struct function_args<R (C::*)(Args...) const> {
    using type = std::tuple<Args...>;
};

template <typename F>
struct function_args {
    using type = typename function_args<decltype(&F::operator())>::type;
};

template <typename F>
using function_args_t = typename function_args<F>::type;

template <typename F1, typename F2>
concept SameArguments = std::same_as<function_args_t<F1>, function_args_t<F2>>;

} // namespace ibmw::common::util
