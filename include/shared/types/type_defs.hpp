#pragma once

#include "common.hpp"
#include "shared/macro_helper.hpp"

namespace db7 {

enum class PhysicalType : u8 {
  BOOL,
  I8,
  I16,
  I32,
  I64,
  I128,
  U8,
  U16,
  U32,
  U64,
  F64,
  STRING,
  INVALID
};

constexpr bool IsVarlen(PhysicalType type) { return type == PhysicalType::STRING; }

constexpr u8 SizeOf(PhysicalType t) {
  switch (t) {
  case PhysicalType::BOOL:
  case PhysicalType::I8:
  case PhysicalType::U8: return 1;
  case PhysicalType::I16:
  case PhysicalType::U16: return 2;
  case PhysicalType::I32:
  case PhysicalType::U32: return 4;
  case PhysicalType::I64:
  case PhysicalType::U64:
  case PhysicalType::F64: return 8;
  case PhysicalType::I128: return 16;
  case PhysicalType::STRING: return 16; // VarlenEntry size
  case PhysicalType::INVALID: break;
  }
  DB7_UNREACHABLE();
}

} // namespace db7