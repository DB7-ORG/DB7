#pragma once

#include <memory>
#include <string_view>
#include <type_traits>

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
private:
  Backend type_;

public:
  Compiler(Backend type) : type_(type) {}
  virtual ~Compiler() = default;

  // Compiles every function defined in `m`. May modify `m`; `m` and its LLVMContext can
  // be destroyed afterwards. Not thread-safe: use one Compiler per thread.
  virtual std::unique_ptr<CompiledModule> Compile(llvm::Module &m, OptLevel opt) = 0;
  virtual std::string_view Name() const = 0;
  Backend GetBackend() const { return type_; }
};

std::unique_ptr<Compiler> MakeCompiler(const Backend backend);

// Loads object files with LLVM's ORC JIT; the only loader that can register code with a
// debugger. Defined in compiler.cpp.
class OrcLoader;

// Fast path: TPDE compiles and maps in one step. With `debug` on it emits an ELF object
// instead and loads it through ORC, so gdb/lldb see the code (function names and
// backtraces always; .ll line stepping only if your TPDE emits DWARF line tables).
class TpdeCompiler final : public Compiler {
private:
  std::unique_ptr<tpde_llvm::LLVMCompiler> tpde_;
  std::shared_ptr<OrcLoader> loader_; // debug builds only; empty in release

public:
  explicit TpdeCompiler();
  ~TpdeCompiler() override;

  std::unique_ptr<CompiledModule> Compile(llvm::Module &m, OptLevel opt) override;
  std::string_view Name() const override { return "tpde"; }
};

// LLVM's own backend: IR -> object file -> ORC. Slower to compile than TPDE, but always
// emits DWARF, so with `debug` on you step through the .ll file in gdb/lldb/VS Code.
class LlvmCompiler final : public Compiler {
private:
  std::unique_ptr<llvm::TargetMachine> tm_;
  std::shared_ptr<OrcLoader> loader_;

public:
  explicit LlvmCompiler();
  ~LlvmCompiler() override;

  std::unique_ptr<CompiledModule> Compile(llvm::Module &m, OptLevel opt) override;
  std::string_view Name() const override { return "llvm"; }
};

} // namespace db7::execution