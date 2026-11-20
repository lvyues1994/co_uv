#pragma once

#include <system_error>
#include <type_traits>
#include <utility>

#include <co2/task.hpp>

#include "uvco/core/co2_compat.hpp"
#include "uvco/core/error.hpp"
#include "uvco/core/result.hpp"

// Bridge co2's three completion channels into uvco's Result/Errc model.
// A Task that finishes as co2 "stopped" is reported as Errc::canceled, never
// as a distinct public state. takeResult() on a stopped Task is a contract
// violation in co2, so every uvco collection path must check isStopped first.

namespace uvco {
namespace detail {

template <class T> struct IsUvcoResult : std::false_type {};
template <class U> struct IsUvcoResult<Result<U>> : std::true_type {};

template <class T> typename std::enable_if<IsUvcoResult<T>::value, T>::type stoppedToUvco() {
    return T{Errc::canceled};
}

template <class T> typename std::enable_if<not IsUvcoResult<T>::value, T>::type stoppedToUvco() {
    throw std::system_error(make_error_code(Errc::canceled));
}

inline void takeUvcoTaskResult(co2::Task<void> &task) {
    if (co2compat::isStopped(task))
        throw std::system_error(make_error_code(Errc::canceled));
    co2compat::TaskAccess::takeResult(task);
}

template <class T> T takeUvcoTaskResult(co2::Task<T> &task) {
    if (co2compat::isStopped(task))
        return stoppedToUvco<T>();
    return co2compat::TaskAccess::takeResult(task);
}

} // namespace detail
} // namespace uvco
