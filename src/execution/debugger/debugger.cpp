#include "execution/debugger/debugger.hpp"
#include "execution/debugger/instruction_ids.hpp"

#include <llvm/ADT/SmallString.h>
#include <llvm/IR/AssemblyAnnotationWriter.h>
#include <llvm/IR/DIBuilder.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/FormattedStream.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <functional>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace db7 {

namespace {
// Lines longer than this don't push the ID column further right; they get their ID after
// a single space instead.
constexpr unsigned kMaxIdColumn = 72;

// Prints `; id=N` at the end of each instruction line that has an ID, all starting in the
// same column so they read as a separate column next to the code.
class IdComments final : public llvm::AssemblyAnnotationWriter {
private:
  const std::unordered_map<const llvm::Value *, uint64_t> &ids_;
  unsigned column_;

public:
  IdComments(const std::unordered_map<const llvm::Value *, uint64_t> &ids, unsigned column)
      : ids_(ids), column_(column) {}

  void printInfoComment(const llvm::Value &v, llvm::formatted_raw_ostream &os) override {
    auto it = ids_.find(&v);
    if (it == ids_.end()) return;
    os.PadToColumn(column_); // a single space if the line is already past the column
    os << "; id=" << it->second;
  }
};

// The ID column: two spaces past the longest instruction line, at most kMaxIdColumn.
// Instruction lines are the ones indented by two spaces.
unsigned IdColumn(std::string_view ir) {
  size_t longest = 0;
  for (size_t pos = 0; pos < ir.size();) {
    size_t end = ir.find('\n', pos);
    if (end == std::string_view::npos) end = ir.size();
    std::string_view line = ir.substr(pos, end - pos);
    if (line.size() > 2 && line[0] == ' ' && line[1] == ' ' && line.size() <= kMaxIdColumn)
      longest = std::max(longest, line.size());
    pos = end + 1;
  }
  return static_cast<unsigned>(longest + 2);
}
} // namespace

std::string LlvmIrDebugger::AttachIRSourceLines(llvm::Module &m, std::string_view dir) {
  // Old debug info would print as `!dbg` suffixes and `#dbg_value` lines and break the
  // line counting below.
  llvm::StripDebugInfo(m);

  // Instruction IDs (instruction_ids.hpp) move from metadata, which would print as
  // `, !db7.id !7`, into `; id=N` comments at the end of each line.
  std::unordered_map<const llvm::Value *, uint64_t> ids;
  for (llvm::Function &f : m)
    for (llvm::BasicBlock &bb : f)
      for (llvm::Instruction &inst : bb)
        if (auto id = execution::InstructionId(inst)) {
          ids.emplace(&inst, *id);
          inst.setMetadata(execution::kInstructionIdKind, nullptr);
        }

  // The file name is a hash of the IR *without* the IDs: IDs come from a process-wide
  // counter and shift when other queries compile first, while the IR stays the same.
  // The comments do not add lines, so breakpoints stay valid either way.
  std::string without_ids;
  {
    llvm::raw_string_ostream os(without_ids);
    m.print(os, nullptr);
  }
  std::string text;
  {
    IdComments annotate(ids, IdColumn(without_ids));
    llvm::raw_string_ostream os(text);
    m.print(os, &annotate);
  }

  // ------------------------------------------------------------------ write the file
  llvm::SmallString<256> path(dir);
  if (std::error_code ec = llvm::sys::fs::make_absolute(path))
    throw std::runtime_error("JIT debug: bad directory " + path.str().str() + ": " + ec.message());
  if (std::error_code ec = llvm::sys::fs::create_directories(path))
    throw std::runtime_error("JIT debug: cannot create " + path.str().str() + ": " + ec.message());
  if (!llvm::sys::fs::is_directory(path))
    throw std::runtime_error("JIT debug: " + path.str().str() +
                             " exists but is not a directory (delete it)");
  char name[32];
  std::snprintf(name, sizeof name, "q_%016zx.ll", std::hash<std::string>{}(without_ids));
  llvm::sys::path::append(path, name);
  {
    std::error_code ec;
    llvm::raw_fd_ostream os(path, ec, llvm::sys::fs::OF_Text);
    if (ec)
      throw std::runtime_error("JIT debug: cannot write " + path.str().str() + ": " + ec.message());
    os << text;
  }

  std::vector<std::string_view> lines;
  for (size_t pos = 0; pos < text.size();) {
    size_t end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    lines.emplace_back(text.data() + pos, end - pos);
    pos = end + 1;
  }

  // ------------------------------------------------------------------ debug info setup
  llvm::LLVMContext &ctx = m.getContext();
  llvm::DIBuilder dib(m);
  // Full absolute path as the name: the debugger needs no directory lookup to find the file.
  llvm::DIFile *file = dib.createFile(path.str(), llvm::sys::path::parent_path(path));
  dib.createCompileUnit(llvm::dwarf::DW_LANG_C, file, "db7", /*isOptimized=*/false, "", 0);
  auto *fn_type = dib.createSubroutineType(dib.getOrCreateTypeArray({}));

  // DWARF type for an IR type; nullptr = no variable (structs, vectors, ...).
  std::unordered_map<llvm::Type *, llvm::DIType *> types;
  auto di_type = [&](llvm::Type *t) -> llvm::DIType * {
    if (auto it = types.find(t); it != types.end()) return it->second;
    llvm::DIType *d = nullptr;
    if (t->isIntegerTy(1))
      d = dib.createBasicType("bool", 8, llvm::dwarf::DW_ATE_boolean);
    else if (t->isIntegerTy())
      d = dib.createBasicType("i" + std::to_string(t->getIntegerBitWidth()),
                              t->getIntegerBitWidth(), llvm::dwarf::DW_ATE_signed);
    else if (t->isDoubleTy())
      d = dib.createBasicType("double", 64, llvm::dwarf::DW_ATE_float);
    else if (t->isFloatTy())
      d = dib.createBasicType("float", 32, llvm::dwarf::DW_ATE_float);
    else if (t->isPointerTy())
      d = dib.createPointerType(nullptr, 64, 0, std::nullopt, "ptr");
    return types[t] = d;
  };

  // %4 -> _4, %foo.bar -> _foo_bar (a name gdb accepts in expressions)
  auto var_name = [](std::string_view ir_name) {
    std::string s = "_";
    for (char c : ir_name) s += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    return s;
  };

  // "  %name = ..." -> "name"
  auto defined_name = [](std::string_view l) -> std::optional<std::string_view> {
    if (!l.starts_with("  %")) return std::nullopt;
    size_t eq = l.find(" = ");
    if (eq == std::string_view::npos) return std::nullopt;
    return l.substr(3, eq - 3);
  };

  // dbg.declare: "variable `var` lives in memory at `slot`". The insertion-point parameter
  // changed type between LLVM versions; `b` is a template parameter so the branch not
  // taken is never compiled.
  auto insert_declare = [](auto &b, llvm::Value *slot, llvm::DILocalVariable *var,
                           llvm::DILocation *loc, llvm::Instruction *before) {
    if constexpr (requires {
                    b.insertDeclare(slot, var, b.createExpression(), loc, before->getIterator());
                  })
      (void)b.insertDeclare(slot, var, b.createExpression(), loc, before->getIterator());
    else
      (void)b.insertDeclare(slot, var, b.createExpression(), loc, before);
  };

  // Each value gets a stack slot it is copied into right after its definition, and the
  // variable lives in that slot, the way clang -O0 handles locals. A slot stays valid for
  // the whole function; a register is reused right after the value's last use, which made
  // every variable show as <optimized out>. Costs one store per value: debug mode only.
  auto expose = [&](llvm::Value *v, llvm::DILocalVariable *var, llvm::DISubprogram *sp,
                    unsigned line, unsigned def_line, llvm::Instruction *store_before) {
    llvm::Function *f = store_before->getFunction();
    llvm::IRBuilder<> entry(&f->getEntryBlock(), f->getEntryBlock().begin());
    entry.SetCurrentDebugLocation(llvm::DILocation::get(ctx, def_line, 1, sp));
    llvm::AllocaInst *slot = entry.CreateAlloca(v->getType(), nullptr, var->getName() + ".dbg");

    llvm::DILocation *loc = llvm::DILocation::get(ctx, line, 1, sp);
    llvm::IRBuilder<> b(store_before->getParent(), store_before->getIterator());
    b.SetCurrentDebugLocation(loc);
    b.CreateStore(v, slot);
    insert_declare(dib, slot, var, loc, store_before);
  };

  // The IR printer indents instructions by two spaces; labels, `define` and `}` start at
  // column 0. Functions, blocks and instructions are printed in iteration order, so one
  // cursor walks the text and the module together.
  auto is_instr = [](std::string_view l) { return l.size() > 2 && l[0] == ' ' && l[1] == ' '; };

  size_t ln = 0;
  for (llvm::Function &f : m) {
    if (f.isDeclaration()) continue;

    const std::string fname = f.getName().str();
    const std::string plain = "@" + fname + "(";
    const std::string quoted = "@\"" + fname + "\"(";
    auto is_define = [&](std::string_view l) {
      return l.starts_with("define") &&
             (l.find(plain) != std::string_view::npos || l.find(quoted) != std::string_view::npos);
    };
    while (ln < lines.size() && !is_define(lines[ln])) ++ln;
    if (ln == lines.size())
      throw std::runtime_error("JIT debug: no `define` line found for @" + fname);

    const unsigned def_line = ln + 1;
    llvm::DISubprogram *sp =
        dib.createFunction(file, f.getName(), f.getName(), file, def_line, fn_type, def_line,
                           llvm::DINode::FlagZero, llvm::DISubprogram::SPFlagDefinition);
    f.setSubprogram(sp);

    // Pass 1: line locations, and remember which values to expose. Nothing is inserted
    // yet, so the walk over the module stays in step with the text.
    std::vector<std::tuple<llvm::Instruction *, unsigned, std::string>> values;
    for (llvm::BasicBlock &bb : f)
      for (llvm::Instruction &inst : bb) {
        do ++ln;
        while (ln < lines.size() && !is_instr(lines[ln]));
        if (ln >= lines.size())
          throw std::runtime_error("JIT debug: IR text and module out of sync in @" + fname);
        const unsigned line = ln + 1;
        inst.setDebugLoc(llvm::DILocation::get(ctx, line, 1, sp));
        if (!inst.getType()->isVoidTy() && !inst.isTerminator())
          if (auto n = defined_name(lines[ln])) values.emplace_back(&inst, line, std::string(*n));
      }

    // Pass 2: arguments. Unnamed arguments take the first slot numbers: %0, %1, ...
    llvm::Instruction *entry_pt = &*f.getEntryBlock().getFirstInsertionPt();
    unsigned slot = 0;
    for (llvm::Argument &a : f.args()) {
      const std::string ir = a.hasName() ? a.getName().str() : std::to_string(slot++);
      if (llvm::DIType *t = di_type(a.getType())) {
        auto *var =
            dib.createParameterVariable(sp, var_name(ir), a.getArgNo() + 1, file, def_line, t,
                                        /*AlwaysPreserve=*/true);
        expose(&a, var, sp, def_line, def_line, entry_pt);
      }
    }

    // Pass 3: one variable per value, valid from the instruction after its definition.
    for (auto &[inst, line, ir] : values) {
      llvm::DIType *t = di_type(inst->getType());
      if (!t) continue;
      llvm::Instruction *before = llvm::isa<llvm::PHINode>(inst)
                                      ? &*inst->getParent()->getFirstNonPHIIt()
                                      : inst->getNextNode();
      auto *var = dib.createAutoVariable(sp, var_name(ir), file, line, t, /*AlwaysPreserve=*/true);
      expose(inst, var, sp, line, def_line, before);
    }
  }
  dib.finalize();

  if (!m.getModuleFlag("Debug Info Version"))
    m.addModuleFlag(llvm::Module::Warning, "Debug Info Version", llvm::DEBUG_METADATA_VERSION);
  if (!m.getModuleFlag("Dwarf Version")) m.addModuleFlag(llvm::Module::Warning, "Dwarf Version", 4);

  return path.str().str();
}
} // namespace db7