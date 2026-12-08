#pragma once

#include "common.hpp"

#include <limits>
#include <type_traits>

namespace db7 {
class NumberUtil {
public:
  template <class T>
  static constexpr T MinOf() {
    if constexpr (std::is_same_v<T, __int128>)
      return static_cast<__int128>(static_cast<unsigned __int128>(1) << 127);
    else
      return std::numeric_limits<T>::min();
  }

  static i128 Pow10(int n) {
    i128 r = 1;
    while (n-- > 0) r *= 10;
    return r;
  }
};
} // namespace db7