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

  SqlType(SqlTypeId id, bool null, u8 prec, u8 scale)
      : id(id), nullable(null), precision(prec), scale(scale) {}

  SqlTypeId GetTypeId() const { return id; }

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

  friend bool operator==(SqlType a, SqlType b) {
    if (a.id != b.id) return false;
    if (a.id == SqlTypeId::Decimal) return a.precision == b.precision && a.scale == b.scale;
    return true;
  }
  friend bool operator!=(SqlType a, SqlType b) { return !(a == b); }

  static bool SameType(SqlType t1, SqlType t2) { return t1 == t2; }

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

inline std::string_view SqlTypeIdToString(SqlTypeId id) {
  switch (id) {
  case SqlTypeId::Boolean: return "BOOLEAN";
  case SqlTypeId::TinyInt: return "TINYINT";
  case SqlTypeId::SmallInt: return "SMALLINT";
  case SqlTypeId::Integer: return "INTEGER";
  case SqlTypeId::BigInt: return "BIGINT";
  case SqlTypeId::UTinyInt: return "UTINYINT";
  case SqlTypeId::USmallInt: return "USMALLINT";
  case SqlTypeId::UInteger: return "UINTEGER";
  case SqlTypeId::UBigInt: return "UBIGINT";
  case SqlTypeId::Double: return "DOUBLE";
  case SqlTypeId::Decimal: return "DECIMAL";
  case SqlTypeId::Date: return "DATE";
  case SqlTypeId::Timestamp: return "TIMESTAMP";
  case SqlTypeId::Varchar: return "VARCHAR";
  case SqlTypeId::Varbinary: return "VARBINARY";
  case SqlTypeId::Invalid: return "INVALID";
  }
  DB7_UNREACHABLE();
}

inline std::string SqlTypeName(const SqlType &t) {
  if (t.id == SqlTypeId::Decimal) return fmt::format("numeric({},{})", t.precision, t.scale);
  return std::string(SqlTypeIdToString(t.id));
}

inline constexpr bool IsIntegral(SqlTypeId id) {
  switch (id) {
  case SqlTypeId::TinyInt:
  case SqlTypeId::SmallInt:
  case SqlTypeId::Integer:
  case SqlTypeId::BigInt:
  case SqlTypeId::UTinyInt:
  case SqlTypeId::USmallInt:
  case SqlTypeId::UInteger:
  case SqlTypeId::UBigInt: return true;
  default: return false;
  }
}

inline std::string SqlTypeToString(SqlType t) {
  if (t.id == SqlTypeId::Decimal) return fmt::format("DECIMAL({},{})", t.precision, t.scale);
  return std::string(SqlTypeIdToString(t.id));
}

} // namespace db7