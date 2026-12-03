#pragma once

#include "common.hpp"
#include "shared/types/type_defs.hpp"

namespace db7 {

enum class SqlTypeId {
  // boolean
  Boolean,
  // signed integers
  TinyInt,
  SmallInt,
  Integer,
  BigInt,
  // unsigned integers
  UTinyInt,
  USmallInt,
  UInteger,
  UBigInt,
  // decimals
  Double,
  Decimal,
  // time
  Date,
  Timestamp,
  // varlen
  Varchar,
  Varbinary,
  // placeholder
  Invalid
};

struct SqlType {
  SqlTypeId id;
  bool nullable;
  u8 precision = 0, scale = 0;

  SqlType() : id(SqlTypeId::Invalid), nullable(false) {}

  SqlType(SqlTypeId id) : id(id) {}

  SqlType(SqlTypeId id, bool null) : id(id), nullable(null) {}

  PhysicalType ToPhysical() const {
    switch (id) {
    case SqlTypeId::Boolean: return PhysicalType::BOOL;
    case SqlTypeId::TinyInt: return PhysicalType::I8;
    case SqlTypeId::SmallInt: return PhysicalType::I16;
    case SqlTypeId::Integer: return PhysicalType::I32;
    case SqlTypeId::BigInt: return PhysicalType::I64;
    case SqlTypeId::UTinyInt: return PhysicalType::U8;
    case SqlTypeId::USmallInt: return PhysicalType::U16;
    case SqlTypeId::UInteger: return PhysicalType::U32;
    case SqlTypeId::UBigInt: return PhysicalType::U64;
    case SqlTypeId::Double: return PhysicalType::F64;
    case SqlTypeId::Decimal: return precision <= 18 ? PhysicalType::I64 : PhysicalType::I128;
    case SqlTypeId::Date: return PhysicalType::I32;      // days since epoch
    case SqlTypeId::Timestamp: return PhysicalType::I64; // microseconds since epoch
    case SqlTypeId::Varchar:
    case SqlTypeId::Varbinary: return PhysicalType::STRING;
    case SqlTypeId::Invalid: break;
    }
    DB7_UNREACHABLE();
  }

  u8 PhysicalSize() const { return SizeOf(ToPhysical()); }

  static bool SameType(SqlType t1, SqlType t2) {
    bool res = t1.id == t2.id;
    if (res && t1.id == SqlTypeId::Decimal) {
      return t1.precision == t2.precision && t1.scale == t2.scale;
    }
    return res;
  }

  inline bool IsUnsigned() const {
    switch (id) {
    case SqlTypeId::UTinyInt:
    case SqlTypeId::USmallInt:
    case SqlTypeId::UInteger:
    case SqlTypeId::UBigInt: return true;
    default: return false;
    }
  }
};

enum class ArithOp { Add, Sub, Mul, Div, Mod };

enum class CmpOp { Eq, Ne, Lt, Le, Gt, Ge };

enum class LogicalOp { And, Or, Not };

} // namespace db7