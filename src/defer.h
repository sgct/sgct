/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__DEFER__H__
#define __SGCT__DEFER__H__

// This header is internal to SGCT and is not installed, so that the `defer` macro does
// not leak into applications

#include <utility>

namespace sgct::internal {

/**
 * Hosts the lambda expression that is executed when the object is destroyed.
 */
template <typename T>
class ScopeExit {
public:
    explicit ScopeExit(T lambda) : _lambda(std::move(lambda)) {}
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit(ScopeExit&&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ScopeExit& operator=(ScopeExit&&) = delete;
    ~ScopeExit() {
        _lambda();
    }

private:
    T _lambda;
};

/**
 * Makes it possible to pass the lambda expression to the ScopeExit without the trailing
 * `)` that a constructor call would require. The choice of operator is arbitrary.
 */
struct ScopeExitHelper {
    template <typename T>
    ScopeExit<T> operator<<(T lambda) const {
        return ScopeExit<T>(std::move(lambda));
    }
};

} // namespace sgct::internal

#define SGCT_DEFER_MERGE(a, b) a##b
#define SGCT_DEFER_LABEL(a) SGCT_DEFER_MERGE(sgctScopeExit_, a)

/**
 * Executes a piece of code at the end of the current scope, also when the scope is left
 * by an exception, for example to guarantee that a resource is released:
 * ```
 * int* i = new int;
 * defer { delete i; };
 * *i = 0;
 * ```
 * The code captures all variables by reference.
 */
#define defer \
    const auto SGCT_DEFER_LABEL(__COUNTER__) = sgct::internal::ScopeExitHelper() << [&]()

#endif // __SGCT__DEFER__H__
