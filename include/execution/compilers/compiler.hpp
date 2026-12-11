#pragma once

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>

namespace llvm {
class Module;
class TargetMachine;
} // namespace llvm

namespace tpde_llvm {
class LLVMCompiler;
} // namespace tpde_llvm

namespace db7::execution {

enum class Backend { Tpde, Llvm };
enum class OptLevel { O0, O2 };

// Runtime switches, so a release binary can be debugged without rebuilding:
//   DB7_JIT_BACKEND=llvm DB7_JIT_DEBUG=1 gdb --args ./db7 ...
struct JitOptions {
  Backend backend = Backend::Tpde;

  // Writes each module as a .ll file into `debug_dir`, points DWARF line info at it and
  // registers the code with gdb/lldb. Costs compile time; off by default.
  bool debug = false;
  // Relative to the working directory (your launch.json sets cwd to the workspace), made
  // absolute before it goes into the debug info.
  std::string debug_dir = ".jit";

#ifdef NDB7DEBUG
  bool verify = false; // run the LLVM verifier on every module before compiling
#else
  bool verify = true;
#endif

  OptLevel opt = OptLevel::O0; // LLVM backend only; TPDE does not optimize

  // DB7_JIT_BACKEND=tpde|llvm, DB7_JIT_DEBUG=0|1, DB7_JIT_DEBUG_DIR=<dir>,
  // DB7_JIT_VERIFY=0|1, DB7_JIT_OPT=0|2. Unset variables keep the defaults above.
  static JitOptions FromEnv();
};

// Machine code for one module. Function pointers taken from it are valid only while it
// is alive. It may outlive the Compiler that produced it.
class CompiledModule {
public:
  virtual ~CompiledModule() = default;

  // Address of a function defined in the compiled module; throws if there is none.
  virtual void *Lookup(std::string_view name) = 0;

  template <class Fn>
    requires std::is_pointer_v<Fn> && std::is_function_v<std::remove_pointer_t<Fn>>
  Fn Get(std::string_view name) {
    return reinterpret_cast<Fn>(Lookup(name));
  }
};

class Compiler {
public:
  virtual ~Compiler() = default;

  // Compiles every function defined in `m`. May modify `m`; `m` and its LLVMContext can
  // be destroyed afterwards. Not thread-safe: use one Compiler per thread.
  virtual std::unique_ptr<CompiledModule> Compile(llvm::Module &m) = 0;

  virtual std::string_view Name() const = 0;
};

std::unique_ptr<Compiler> MakeCompiler(const JitOptions &options = JitOptions::FromEnv());

// Loads object files with LLVM's ORC JIT; the only loader that can register code with a
// debugger. Defined in compiler.cpp.
class OrcLoader;

// Fast path: TPDE compiles and maps in one step. With `debug` on it emits an ELF object
// instead and loads it through ORC, so gdb/lldb see the code (function names and
// backtraces always; .ll line stepping only if your TPDE emits DWARF line tables).
class TpdeCompiler final : public Compiler {
private:
  JitOptions options_;
  std::unique_ptr<tpde_llvm::LLVMCompiler> tpde_;
  std::shared_ptr<OrcLoader> loader_; // only with options_.debug

public:
  explicit TpdeCompiler(JitOptions options);
  ~TpdeCompiler() override;

  std::unique_ptr<CompiledModule> Compile(llvm::Module &m) override;
  std::string_view Name() const override { return "tpde"; }
};

// LLVM's own backend: IR -> object file -> ORC. Slower to compile than TPDE, but always
// emits DWARF, so with `debug` on you step through the .ll file in gdb/lldb/VS Code.
class LlvmCompiler final : public Compiler {
private:
  JitOptions options_;
  std::unique_ptr<llvm::TargetMachine> tm_;
  std::shared_ptr<OrcLoader> loader_;

public:
  explicit LlvmCompiler(JitOptions options);
  ~LlvmCompiler() override;

  std::unique_ptr<CompiledModule> Compile(llvm::Module &m) override;
  std::string_view Name() const override { return "llvm"; }
};

} // namespace db7::execution