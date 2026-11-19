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

#include <cassert>
#include <cstddef>
#include <functional>
#include <new>
#include <type_traits>
#include <utility>

#include "c/util/function_base.h"

namespace ibmw::util {

template <typename>
class Function;

template <typename>
struct InvokerTraitsHelper;

template <typename R, typename... Args>
struct InvokerTraitsHelper<R (*)(void*, Args...)> {
    static constexpr size_t kArgCount = sizeof...(Args);
    using ReturnType = R;
    using ArgsTuple = std::tuple<Args...>;
};

template <typename T>
concept DecayedType = std::is_same_v<std::decay_t<T>, T>;

// Note: invoker parameter types are expected to be plain C-style types (no references, STL
// containers, etc.) because NativeHandle() is passed across the C ABI; this is not enforced yet.
template <typename T>
concept FunctionCStyleOps = std::is_same_v<void (*)(void*, void*), decltype(T::relocator)> &&
                            std::is_same_v<void (*)(void*), decltype(T::destroyer)> &&
                            DecayedType<typename InvokerTraitsHelper<decltype(T::invoker)>::ReturnType>;

/**
 * @brief Function
 * @note Constructed with predefined C-style type operations (ops), it enables direct cross-language interaction with C
 * via the NativeHandle
 *
 * @tparam Ops
 */
template <FunctionCStyleOps Ops>
class Function<Ops> {
public:
    using OpsType = Ops;
    using InvokerType = decltype(OpsType::invoker);

private:
    using InvokerTypeHelper = InvokerTraitsHelper<decltype(OpsType::invoker)>;
    using R = typename InvokerTypeHelper::ReturnType;
    using ArgsTuple = typename InvokerTypeHelper::ArgsTuple;
    using Indices = std::make_index_sequence<InvokerTypeHelper::kArgCount>;

public:
    Function() { base_.ops = nullptr; }
    Function(std::nullptr_t) { base_.ops = nullptr; }

    ~Function()
    {
        if (base_.ops) {
            static_cast<const OpsType*>(base_.ops)->destroyer(&(base_.object_buf));
        }
    }

    Function(Function&& function) noexcept
    {
        base_.ops = std::exchange(function.base_.ops, nullptr);
        if (base_.ops) {
            static_cast<const OpsType*>(base_.ops)->relocator(&(function.base_.object_buf), &(base_.object_buf));
        }
    }

    Function(ibmw_function_base_t* function_base)
    {
        if (function_base == nullptr) [[unlikely]] {
            base_.ops = nullptr;
            return;
        }

        base_.ops = std::exchange(function_base->ops, nullptr);
        if (base_.ops) {
            static_cast<const OpsType*>(base_.ops)->relocator(&(function_base->object_buf), &(base_.object_buf));
        }
    }

    Function& operator=(Function&& function) noexcept
    {
        if (&function != this) {
            this->~Function();
            new (this) Function(std::move(function));
        }
        return *this;
    }

    template <class T, size_t... Idx>
    static constexpr bool CheckImplicitlyConvertible(std::index_sequence<Idx...>)
    {
        return std::is_invocable_r_v<R, T, std::tuple_element_t<Idx, ArgsTuple>...> &&
               !std::is_same_v<std::decay_t<T>, Function>;
    }

    template <class T, class = std::enable_if_t<CheckImplicitlyConvertible<T>(Indices{})>>
    Function(T&& action)
    {
        if constexpr (std::is_assignable_v<std::decay_t<T>&, std::nullptr_t>) {
            if (action == nullptr) {
                base_.ops = nullptr;
                return;
            }
        }

        ConstructorImpl<T>(std::forward<T>(action), Indices{});
    }

    template <class T, class = std::enable_if_t<CheckImplicitlyConvertible<T>(Indices{})>>
    Function& operator=(T&& action)
    {
        // Reset first so that a throwing construction leaves *this empty
        // (destroy + placement-new of the whole object left a dangling ops on throw).
        *this = nullptr;
        if constexpr (std::is_assignable_v<std::decay_t<T>&, std::nullptr_t>) {
            if (action == nullptr) {
                return *this;
            }
        }
        ConstructorImpl<T>(std::forward<T>(action), Indices{});
        return *this;
    }

    Function& operator=(std::nullptr_t)
    {
        if (const auto* ops = std::exchange(base_.ops, nullptr)) {
            static_cast<const OpsType*>(ops)->destroyer(&(base_.object_buf));
        }
        return *this;
    }

    // Preconditions (not checked in release builds, this is the per-callback hot path):
    // - *this is non-empty (check with operator bool when it may be empty);
    // - the stored callable does not throw: the invoker crosses the C ABI and is noexcept,
    //   so an escaping exception calls std::terminate.
    template <typename... Args>
    R operator()(Args... args) const noexcept
    {
        assert(base_.ops != nullptr && "calling an empty ibmw::util::Function");
        return static_cast<const OpsType*>(base_.ops)->invoker(&(base_.object_buf), args...);
    }

    explicit operator bool() const { return (base_.ops != nullptr); }

    ibmw_function_base_t* NativeHandle() { return &base_; }

private:
    template <class T, size_t... Idx>
    void ConstructorImpl(T&& action, std::index_sequence<Idx...>)
    {
        using Decayed = std::decay_t<T>;

        // object_buf sits at offset 0, so it is aligned like the whole struct.
        // Inline placement is deliberately not restricted to nothrow-movable
        // closures: e.g. a captured `const std::string` has a potentially-throwing
        // move, and moving such closures to the heap would cost an allocation per
        // task. A throw during relocation terminates (in practice: only on OOM).
        if constexpr (sizeof(Decayed) <= sizeof(base_.object_buf) &&
                      alignof(Decayed) <= alignof(ibmw_function_base_t)) {
            static constexpr OpsType kOps = {
                .invoker = [](void* object, std::tuple_element_t<Idx, ArgsTuple>... args) noexcept -> R {
                    if constexpr (std::is_void_v<R>) {
                        std::invoke(*static_cast<Decayed*>(object), args...);
                    } else {
                        return std::invoke(*static_cast<Decayed*>(object), args...);
                    }
                },
                .relocator =
                    [](void* from, void* to) noexcept {
                        new (to) Decayed(std::move(*static_cast<Decayed*>(from)));
                        static_cast<Decayed*>(from)->~Decayed();
                    },
                .destroyer = [](void* object) noexcept { static_cast<Decayed*>(object)->~Decayed(); }};

            new (&(base_.object_buf)) Decayed(std::forward<T>(action));
            base_.ops = &kOps;
        } else {
            using Stored = Decayed*;

            static constexpr OpsType kOps = {
                .invoker = [](void* object, std::tuple_element_t<Idx, ArgsTuple>... args) noexcept -> R {
                    if constexpr (std::is_void_v<R>) {
                        std::invoke(**static_cast<Stored*>(object), args...);
                    } else {
                        return std::invoke(**static_cast<Stored*>(object), args...);
                    }
                },
                .relocator =
                    [](void* from, void* to) noexcept {
                        new (to) Stored(std::exchange(*static_cast<Stored*>(from), nullptr));
                    },
                .destroyer = [](void* object) noexcept { delete *static_cast<Stored*>(object); }};

            new (&(base_.object_buf)) Stored(new Decayed(std::forward<T>(action)));
            base_.ops = &kOps;
        }
    }

private:
    mutable ibmw_function_base_t base_;
};

static_assert(offsetof(ibmw_function_base_t, object_buf) == 0);

namespace details {

template <class>
struct FunctionTypeDeducer;

template <class T>
using FunctionSignature = typename FunctionTypeDeducer<T>::Type;

template <class R, class Class, class... Args>
struct FunctionTypeDeducer<R (Class::*)(Args...)> {
    using Type = R(Args...);
};

template <class R, class Class, class... Args>
struct FunctionTypeDeducer<R (Class::*)(Args...)&> {
    using Type = R(Args...);
};

template <class R, class Class, class... Args>
struct FunctionTypeDeducer<R (Class::*)(Args...) const> {
    using Type = R(Args...);
};

template <class R, class Class, class... Args>
struct FunctionTypeDeducer<R (Class::*)(Args...) const&> {
    using Type = R(Args...);
};

} // namespace details

template <class R, class... Args>
Function(R (*)(Args...)) -> Function<R(Args...)>;

template <class F, class Signature = details::FunctionSignature<decltype(&F::operator())>>
Function(F) -> Function<Signature>;

template <class T>
bool operator==(const Function<T>& f, std::nullptr_t)
{
    return !f;
}

template <class T>
bool operator==(std::nullptr_t, const Function<T>& f)
{
    return !f;
}

template <class T>
bool operator!=(const Function<T>& f, std::nullptr_t)
{
    return !(f == nullptr);
}

template <class T>
bool operator!=(std::nullptr_t, const Function<T>& f)
{
    return !(f == nullptr);
}

} // namespace ibmw::util
