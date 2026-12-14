#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace llvm {
class Instruction;
} // namespace llvm

// Called once for every instruction the code generator emits while IDs are on (see
// CodeBuilder::TrackInstructionIds). A real, non-inlined function so a debugger can stop
// in it:  break db7_emitted if id == 37
extern "C" void db7_emitted(uint64_t id);

namespace db7::execution {

// Each emitted instruction gets a process-wide unique ID, stored as metadata of this kind.
// The .ll debug file shows it as `; id=N` at the end of the instruction's line.
//
// IDs come from one counter in emission order, so the same queries compiled in the same
// order (single-threaded) get the same IDs on every run.
inline constexpr const char *kInstructionIdKind = "db7.id";

// How many call stack frames are saved per instruction (innermost first). The first few
// are always plumbing (TagInstruction, the IRBuilder callback, LLVM's IRBuilder), so this
// leaves room for a deep generator stack.
inline constexpr size_t kOriginFrames = 32;

// Assigns the next ID to `inst`, saves the current call stack for it (gdb: `db7-where`) and
// calls db7_emitted(id). Only call it while debugging: it costs a stack capture each time.
void TagInstruction(llvm::Instruction *inst);

// The ID of `inst`, if it has one.
std::optional<uint64_t> InstructionId(const llvm::Instruction &inst);

} // namespace db7::execution