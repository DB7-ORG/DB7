#pragma once

#include <cassert>
#include <fmt/core.h>

/**
 * Disables copy constructor because of hidden copies that can occur in c++.
 * Must use default move because when u disable copy ctor compiler doesnt
 * generate move. For now not aware of better way to do this.
 */
#define DB7_DISALLOW_COPY(ClassName)                                                               \
  ClassName(const ClassName &) = delete;                                                           \
  ClassName &operator=(const ClassName &) = delete;                                                \
  ClassName(ClassName &&) = default;                                                               \
  ClassName &operator=(ClassName &&) = default;

#define DB7_ASSERT(expr, ...) assert((expr) && "" __VA_ARGS__)

#define DB7_ASSERT_FMT(cond, fmt_str, ...)                                                         \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      fmt::print(stderr, "{}:{}: assertion failed: " fmt_str "\n", __FILE__, __LINE__,             \
                 __VA_ARGS__);                                                                     \
      std::abort();                                                                                \
    }                                                                                              \
  } while (0)

#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define LIKELY(x) __builtin_expect(!!(x), 1)

#ifdef DB7DEBUG
#define DB7_UNREACHABLE()                                                                          \
  do {                                                                                             \
    DB7_ASSERT(false, "unreachable");                                                              \
    std::abort();                                                                                  \
  } while (0)
#else
#define DB7_UNREACHABLE() __builtin_trap()
#endif

#define DB7_UNIMPLEMENTED() throw std::logic_error("Not implemented")

#define DB7_MAYBE_UNUSED [[maybe_unused]]

template <class T>
inline void DoNotOptimize(T const &value) {
  asm volatile("" : : "r,m"(value) : "memory");
}