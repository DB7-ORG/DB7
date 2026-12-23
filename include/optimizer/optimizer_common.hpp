#pragma once

namespace db7::optimizer {

#ifdef DB7_ENABLE_OPTIMIZER_TRACE
#define OPTIMIZER_LOG_TRACE(...)                                                                   \
  ::fmt::print(stderr, "[optimizer] {}\n", ::fmt::format(__VA_ARGS__))
#else
#define OPTIMIZER_LOG_TRACE(...)                                                                   \
  do {                                                                                             \
    if (false) { (void)::fmt::format(__VA_ARGS__); }                                               \
  } while (0)
#endif

} // namespace db7::optimizer