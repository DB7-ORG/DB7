// shared/util/measure.hpp
#pragma once
#include <chrono>
#include <cstdint>
#include <fmt/format.h>
#include <jemalloc/jemalloc.h>

namespace db7 {

inline uint64_t *JeThreadCounter(const char *name) {
  uint64_t *p = nullptr;
  size_t sz = sizeof(p);
  return mallctl(name, &p, &sz, nullptr, 0) == 0 ? p : nullptr;
}

class MeasureScope {
public:
  explicit MeasureScope(const char *label) : label_(label) {
    mallctl("thread.peak.reset", nullptr, nullptr, nullptr, 0);
    a0_ = *alloc_p_;
    d0_ = *dealloc_p_;
    t0_ = std::chrono::steady_clock::now();
  }
  ~MeasureScope() {
    auto t1 = std::chrono::steady_clock::now();
    uint64_t allocated = *alloc_p_ - a0_;
    uint64_t freed = *dealloc_p_ - d0_;
    uint64_t peak = 0;
    size_t sz = sizeof(peak);
    mallctl("thread.peak.read", &peak, &sz, nullptr, 0);
    fmt::print("[{}] {:.3f} us | allocated {} B | freed {} B | net {} B | peak {} B\n", label_,
               std::chrono::duration<double, std::micro>(t1 - t0_).count(), allocated, freed,
               static_cast<int64_t>(allocated - freed), peak);
  }

private:
  const char *label_;
  uint64_t *alloc_p_ = JeThreadCounter("thread.allocatedp");
  uint64_t *dealloc_p_ = JeThreadCounter("thread.deallocatedp");
  uint64_t a0_ = 0, d0_ = 0;
  std::chrono::steady_clock::time_point t0_;
};

} // namespace db7