#include "execution/compilers/compiler.hpp"
#include "execution/codegen/runtime/raise.hpp" // TODO: the header that declares db7_raise / db7_debug
#include "execution/compilers/debugger.hpp"
#include "execution/operators/print_operator.hpp"

#include <tpde-llvm/LLVMCompiler.hpp>

#include <llvm/Config/llvm-config.h>
#include <llvm/ExecutionEngine/Orc/CompileUtils.h>
#include <llvm/ExecutionEngine/Orc/Debugging/DebuggerSupport.h>
#include <llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <span>
#include <string_view>

namespace db7::execution {

namespace orc = llvm::orc;

namespace {

// ------------------------------------------------------------------ runtime symbols
// Every C++ function generated code may call. Both backends resolve from this one list.
struct RuntimeSymbol {
  std::string_view name;
  void *address;
};

std::span<const RuntimeSymbol> RuntimeSymbols() {
  static const RuntimeSymbol symbols[] = {
      {"db7_raise", reinterpret_cast<void *>(&db7_raise)},
      {"db7_debug", reinterpret_cast<void *>(&db7_debug)},
  };
  return symbols;
}

void *FindRuntimeSymbol(std::string_view name) {
  for (const RuntimeSymbol &s : RuntimeSymbols())
    if (s.name == name) return s.address;
  return nullptr;
}

// ------------------------------------------------------------------ llvm::Error -> exceptions
[[noreturn]] void Fail(std::string_view what, llvm::Error err) {
  throw std::runtime_error(std::string(what) + ": " + llvm::toString(std::move(err)));
}

void Check(llvm::Error err, std::string_view what) {
  if (err) Fail(what, std::move(err));
}

template <class T>
T Unwrap(llvm::Expected<T> value, std::string_view what) {
  if (!value) Fail(what, value.takeError());
  if constexpr (std::is_reference_v<T>)
    return *value;
  else
    return std::move(*value);
}

void InitNativeTarget() {
  static std::once_flag once;
  std::call_once(once, [] {
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
  });
}

// ------------------------------------------------------------------ shared module prep
// Runs before either backend: debug info first (it re-prints the module), then the verifier,
// which also checks the debug info.
void PrepareModule(llvm::Module &m, const JitOptions &o) {
  if (o.debug) LlvmIrDebugger::AttachIRSourceLines(m, o.debug_dir);
  if (o.verify) {
    std::string msg;
    llvm::raw_string_ostream os(msg);
    if (llvm::verifyModule(m, &os)) {
      os.flush();
      throw std::runtime_error("JIT: invalid module:\n" + msg);
    }
  }
}

void SetTargetTriple(llvm::Module &m, const llvm::Triple &triple) {
#if LLVM_VERSION_MAJOR >= 21
  m.setTargetTriple(triple);
#else
  m.setTargetTriple(triple.str());
#endif
}

void Optimize(llvm::Module &m, llvm::TargetMachine &tm, OptLevel level) {
  if (level == OptLevel::O0) return;
  // Declaration order matters: destroyed in reverse.
  llvm::LoopAnalysisManager lam;
  llvm::FunctionAnalysisManager fam;
  llvm::CGSCCAnalysisManager cgam;
  llvm::ModuleAnalysisManager mam;
  llvm::PassBuilder pb(&tm);
  pb.registerModuleAnalyses(mam);
  pb.registerCGSCCAnalyses(cgam);
  pb.registerFunctionAnalyses(fam);
  pb.registerLoopAnalyses(lam);
  pb.crossRegisterProxies(lam, fam, cgam, mam);
  pb.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2).run(m, mam);
}

// ------------------------------------------------------------------ TPDE fast path
class TpdeModule final : public CompiledModule {
private:
  tpde_llvm::JITMapper mapper_; // owns the machine code
  std::unordered_map<std::string, void *> functions_;

public:
  TpdeModule(tpde_llvm::JITMapper mapper, std::unordered_map<std::string, void *> functions)
      : mapper_(std::move(mapper)), functions_(std::move(functions)) {}

  void *Lookup(std::string_view name) override {
    auto it = functions_.find(std::string(name));
    if (it == functions_.end() || !it->second)
      throw std::runtime_error("JIT: no function " + std::string(name));
    return it->second;
  }
};

} // namespace

// ------------------------------------------------------------------ ORC loader
// One LLJIT per Compiler. Each compiled module gets its own JITDylib, so modules can reuse
// function names (expr_0, ...) and dropping a module frees its code.
class OrcLoader : public std::enable_shared_from_this<OrcLoader> {
private:
  std::unique_ptr<orc::LLJIT> jit_;
  std::atomic<uint64_t> next_id_{0};

  class OrcModule final : public CompiledModule {
  private:
    std::shared_ptr<OrcLoader> loader_; // keeps the JIT alive as long as the code
    orc::JITDylib &jd_;

  public:
    OrcModule(std::shared_ptr<OrcLoader> loader, orc::JITDylib &jd)
        : loader_(std::move(loader)), jd_(jd) {}

    ~OrcModule() override {
      if (llvm::Error err = loader_->jit_->getExecutionSession().removeJITDylib(jd_))
        llvm::consumeError(std::move(err)); // nothing sensible to do in a destructor
    }

    // The first lookup links the object (and registers it with the debugger).
    void *Lookup(std::string_view name) override {
      auto addr = loader_->jit_->lookup(jd_, llvm::StringRef(name.data(), name.size()));
      if (!addr) Fail("JIT: lookup of " + std::string(name), addr.takeError());
      return addr->toPtr<void *>();
    }
  };

public:
  explicit OrcLoader(bool debugger) {
    InitNativeTarget();
    jit_ = Unwrap(orc::LLJITBuilder().create(), "JIT: creating LLJIT");
    if (debugger) Check(orc::enableDebuggerSupport(*jit_), "JIT: enabling debugger support");

    auto &es = jit_->getExecutionSession();
    orc::SymbolMap symbols;
    for (const RuntimeSymbol &s : RuntimeSymbols())
      symbols[es.intern(llvm::StringRef(s.name.data(), s.name.size()))] = {
          orc::ExecutorAddr::fromPtr(s.address),
          llvm::JITSymbolFlags::Exported | llvm::JITSymbolFlags::Callable};
    Check(jit_->getMainJITDylib().define(orc::absoluteSymbols(std::move(symbols))),
          "JIT: defining runtime symbols");
  }

  std::unique_ptr<CompiledModule> Load(std::unique_ptr<llvm::MemoryBuffer> object) {
    const std::string name = "db7_module_" + std::to_string(next_id_++);
    orc::JITDylib &jd = Unwrap(jit_->createJITDylib(name), "JIT: creating JITDylib");
    jd.addToLinkOrder(jit_->getMainJITDylib()); // runtime symbols live there
    Check(jit_->addObjectFile(jd, std::move(object)), "JIT: adding object file");
    return std::make_unique<OrcModule>(shared_from_this(), jd);
  }
};

// ------------------------------------------------------------------ options
JitOptions JitOptions::FromEnv() {
  JitOptions o;
  auto env = [](const char *key) -> std::string_view {
    const char *v = std::getenv(key);
    return v ? v : "";
  };
  if (auto v = env("DB7_JIT_BACKEND"); !v.empty()) {
    if (v == "llvm")
      o.backend = Backend::Llvm;
    else if (v == "tpde")
      o.backend = Backend::Tpde;
    else
      throw std::runtime_error("DB7_JIT_BACKEND must be tpde or llvm, got " + std::string(v));
  }
  if (auto v = env("DB7_JIT_DEBUG"); !v.empty()) o.debug = v != "0";
  if (auto v = env("DB7_JIT_DEBUG_DIR"); !v.empty()) o.debug_dir = v;
  if (auto v = env("DB7_JIT_VERIFY"); !v.empty()) o.verify = v != "0";
  if (auto v = env("DB7_JIT_OPT"); !v.empty()) o.opt = v == "0" ? OptLevel::O0 : OptLevel::O2;
  return o;
}

std::unique_ptr<Compiler> MakeCompiler(const JitOptions &options) {
  switch (options.backend) {
  case Backend::Tpde: return std::make_unique<TpdeCompiler>(options);
  case Backend::Llvm: return std::make_unique<LlvmCompiler>(options);
  }
  throw std::logic_error("MakeCompiler: unknown backend");
}

// ------------------------------------------------------------------ TpdeCompiler
TpdeCompiler::TpdeCompiler(JitOptions options) : options_(std::move(options)) {
  tpde_ = tpde_llvm::LLVMCompiler::create(llvm::Triple(llvm::sys::getProcessTriple()));
  if (!tpde_) throw std::runtime_error("TPDE: unsupported target");
  if (options_.debug) loader_ = std::make_shared<OrcLoader>(/*debugger=*/true);
}

TpdeCompiler::~TpdeCompiler() = default;

std::unique_ptr<CompiledModule> TpdeCompiler::Compile(llvm::Module &m) {
  PrepareModule(m, options_);

  if (loader_) { // debug: go through an object file so the debugger can be told about it
    std::vector<uint8_t> object;
    if (!tpde_->compile_to_elf(m, object)) throw std::runtime_error("TPDE: compilation failed");
    llvm::StringRef bytes(reinterpret_cast<const char *>(object.data()), object.size());
    return loader_->Load(llvm::MemoryBuffer::getMemBufferCopy(bytes, m.getModuleIdentifier()));
  }

  auto mapper = tpde_->compile_and_map(m, [](std::string_view name) -> void * {
    return FindRuntimeSymbol(name); // nullptr = unknown symbol, TPDE fails the compile
  });
  if (!mapper) throw std::runtime_error("TPDE: compilation failed");

  std::unordered_map<std::string, void *> functions;
  for (llvm::Function &f : m)
    if (!f.isDeclaration()) functions.emplace(f.getName().str(), mapper.lookup_global(&f));
  return std::make_unique<TpdeModule>(std::move(mapper), std::move(functions));
}

// ------------------------------------------------------------------ LlvmCompiler
LlvmCompiler::LlvmCompiler(JitOptions options) : options_(std::move(options)) {
  InitNativeTarget();
  auto jtmb = Unwrap(orc::JITTargetMachineBuilder::detectHost(), "LLVM: detecting host");
  jtmb.setCodeGenOptLevel(options_.opt == OptLevel::O0 ? llvm::CodeGenOptLevel::None
                                                       : llvm::CodeGenOptLevel::Default);
  jtmb.setRelocationModel(llvm::Reloc::PIC_);
  tm_ = Unwrap(jtmb.createTargetMachine(), "LLVM: creating target machine");
  loader_ = std::make_shared<OrcLoader>(/*debugger=*/options_.debug);
}

LlvmCompiler::~LlvmCompiler() = default;

std::unique_ptr<CompiledModule> LlvmCompiler::Compile(llvm::Module &m) {
  m.setDataLayout(tm_->createDataLayout());
  SetTargetTriple(m, tm_->getTargetTriple());
  PrepareModule(m, options_); // before optimizing, so the locations follow the instructions
  Optimize(m, *tm_, options_.opt);

  orc::SimpleCompiler compile(*tm_); // IR -> in-memory ELF object
  return loader_->Load(Unwrap(compile(m), "LLVM: code generation"));
}

} // namespace db7::execution