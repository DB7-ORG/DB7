#pragma once

#include <string_view>

namespace db7::execution {
// Debug builds: every module gets .ll line info and variables, is verified, and is loaded
// through ORC so gdb/lldb can step through it. Release builds: none of that.
#ifdef NDB7DEBUG
inline constexpr bool kJitDebug = false;
#else
inline constexpr bool kJitDebug = true;
#endif

// Where debug builds write the .ll files, relative to the working directory.
inline constexpr std::string_view kJitDebugDir = ".jit";
} // namespace db7::execution