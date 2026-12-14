#include "execution/debugger/instruction_ids.hpp"
#include "execution/execution_common.hpp" // kJitDebugDir

#include <llvm/IR/Constants.h>
#include <llvm/IR/Instruction.h>
#include <llvm/IR/Metadata.h>

#include <array>
#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <execinfo.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

// ---- begin debugger hooks (no LLVM below this line, up to "end debugger hooks")

// ---------------------------------------------------------------- emission call stacks
// For every instruction ID, the return addresses of the code generator's call stack at the
// moment the instruction was emitted. gdb reads this table directly (db7_gdb.py, `db7-where`)
// and turns the addresses into function names and file:line, so the program itself needs no
// symbol lookup. Row `id` holds kOriginFrames addresses; unused entries are null.
//
// Nothing in the program reads these, so they are marked `used` to keep the compiler from
// dropping them. The const one also needs its own `extern "C"`: a const global has internal
// linkage even inside an extern "C" { } block, and then the symbol can vanish entirely.
extern "C" {
[[gnu::used]] void **db7_origin_frames = nullptr; // kOriginFrames * db7_origin_count entries
[[gnu::used]] uint64_t db7_origin_count = 0;      // rows; IDs below this have a recorded call stack
// The ID emitted most recently. gdb's breakpoints in the code generator (db7-break-origin)
// check it to know whether the instruction they wait for has been emitted yet.
[[gnu::used]] uint64_t db7_last_emitted_id = 0;
}
extern "C" [[gnu::used]] const uint64_t db7_origin_frames_per_id = db7::execution::kOriginFrames;

namespace {
std::mutex origin_mutex;
std::vector<std::array<void *, db7::execution::kOriginFrames>> origin_rows;

void RecordOrigin(uint64_t id) {
  std::array<void *, db7::execution::kOriginFrames> row{};
  backtrace(row.data(), static_cast<int>(row.size())); // return addresses, innermost first

  std::lock_guard lock(origin_mutex);
  if (origin_rows.size() <= id) origin_rows.resize(id + 1);
  origin_rows[id] = row;
  // Republish after every write: resize may have moved the storage.
  db7_origin_frames = origin_rows.front().data();
  db7_origin_count = origin_rows.size();
}

// ---------------------------------------------------------------- breakpoints in the past
// `db7-break-origin` in gdb writes marks into this file, one per line:
//   "37 <location>"  gdb itself breaks at <location>, the line of the code generator that
//                    made the call which emitted instruction 37 (db7_gdb.py). The program
//                    does nothing for these.
//   "37"             no location known: the program stops itself in db7_emitted (below).
// The path is absolute and fixed at startup, so gdb can read it from db7_break_file.
const std::string break_file =
    (std::filesystem::absolute(std::string(db7::execution::kJitDebugDir)) / "break_on_ids")
        .string();

std::unordered_set<uint64_t> LoadBreakIds() {
  std::unordered_set<uint64_t> ids;
  if (const char *v = std::getenv("DB7_JIT_BREAK_ON_ID")) ids.insert(std::strtoull(v, nullptr, 10));
  std::ifstream in(break_file);
  for (std::string line; std::getline(in, line);) {
    std::istringstream fields(line);
    uint64_t id;
    std::string location;
    if (!(fields >> id)) continue;
    if (fields >> location) continue; // gdb breaks in the code generator for this one
    ids.insert(id);
  }
  return ids;
}

// A trap without a debugger attached would kill the process, so check first.
bool DebuggerAttached() {
  std::ifstream status("/proc/self/status");
  for (std::string line; std::getline(status, line);)
    if (line.rfind("TracerPid:", 0) == 0) return std::strtol(line.c_str() + 10, nullptr, 10) != 0;
  return false;
}
} // namespace

extern "C" [[gnu::used]] const char *const db7_break_file = break_file.c_str();

// Called for every emitted instruction. Stops in the debugger when `id` is one of the IDs
// marked with `db7-break-origin` (or DB7_JIT_BREAK_ON_ID).
extern "C" [[gnu::noinline]] void db7_emitted(uint64_t id) {
  db7_last_emitted_id = id;
  static const std::unordered_set<uint64_t> break_ids = LoadBreakIds();
  if (!break_ids.empty() && break_ids.contains(id)) {
    if (DebuggerAttached()) {
      // You stopped here because of `db7-break-origin`: instruction `id` is being emitted
      // right now. The code generator that emitted it is a few frames down the call stack
      // (gdb: `db7-gen`; VS Code: click it in the Call Stack panel).
#if defined(__x86_64__)
      asm volatile("int3");
#else
      std::raise(SIGTRAP);
#endif
    } else {
      std::fprintf(stderr, "db7: instruction %llu is marked in %s, but no debugger is attached\n",
                   static_cast<unsigned long long>(id), break_file.c_str());
    }
  }
  asm volatile("" ::: "memory"); // keep the call even when nothing is marked
}

// ---- end debugger hooks

namespace db7::execution {

namespace {
std::atomic<uint64_t> next_id{1};
} // namespace

void TagInstruction(llvm::Instruction *inst) {
  const uint64_t id = next_id.fetch_add(1, std::memory_order_relaxed);
  llvm::LLVMContext &ctx = inst->getContext();
  auto *value = llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx), id);
  inst->setMetadata(kInstructionIdKind,
                    llvm::MDNode::get(ctx, llvm::ConstantAsMetadata::get(value)));
  RecordOrigin(id);
  db7_emitted(id);
}

std::optional<uint64_t> InstructionId(const llvm::Instruction &inst) {
  llvm::MDNode *md = inst.getMetadata(kInstructionIdKind);
  if (!md) return std::nullopt;
  return llvm::mdconst::extract<llvm::ConstantInt>(md->getOperand(0))->getZExtValue();
}

} // namespace db7::execution