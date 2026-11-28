#pragma once

#include "common.hpp"
#include "shared/macro_helper.hpp"

namespace db7 {

// TODO type_id seperate logical and physical types
enum class type_id : u8 {
  // Boolean
  BOOLEAN,

  // Integers
  TINYINT,  // int8
  SMALLINT, // int16
  INTEGER,  // int32
  BIGINT,   // int64

  // Unsigned integers
  UTINYINT,  // uint8
  USMALLINT, // uint16
  UINTEGER,  // uint32
  UBIGINT,   // uint64

  DOUBLE,

  VARCHAR,
  VARBINARY,

  INVALID
};

constexpr u8 SizeOf(type_id t) {
  switch (t) {
  case type_id::BOOLEAN:
  case type_id::TINYINT:
  case type_id::UTINYINT: return 1;
  case type_id::SMALLINT:
  case type_id::USMALLINT: return 2;
  case type_id::INTEGER:
  case type_id::UINTEGER: return 4;
  case type_id::BIGINT:
  case type_id::UBIGINT:
  case type_id::DOUBLE: return 8;
  case type_id::VARCHAR:
  case type_id::VARBINARY: return 16; // VarlenEntry size
  default: DB7_UNREACHABLE();
  }
}

constexpr bool IsVarlen(type_id type) {
  return type == type_id::VARBINARY || type == type_id::VARCHAR;
}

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