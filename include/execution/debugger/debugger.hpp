#pragma once

#include <cctype>
#include <cstdio>
#include <string>
#include <string_view>

namespace llvm {
class Module;
}

namespace db7 {

class LlvmIrDebugger {
public:
  // Writes `m` as text into `dir` and adds debug info that treats that file as the source:
  //   - every instruction gets a location pointing at its own line, so gdb/lldb step through
  //     the .ll file;
  //   - every IR value becomes a variable: %4 -> _4, %foo.bar -> _foo_bar, arguments
  //     %0, %1, ... -> _0, _1, ... (in gdb: `p _4`; in VS Code: the Variables panel).
  //     Integers show as signed, i1 as bool, ptr as void*. Each value is copied into its own
  //     stack slot so it stays visible for the rest of the function (see `expose`); this adds
  //     an alloca and a store per value, so only use it for debugging.
  //
  // The file name is a hash of the IR, so the same query lands in the same file on every run
  // and breakpoints set in it survive restarts. Returns the file's absolute path.
  //
  // Call after all functions are generated and before any backend sees the module.
  static std::string AttachIRSourceLines(llvm::Module &m, std::string_view dir);
};

} // namespace db7