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
  // decimals
  Double,
  Decimal,
  // time
  Date,
  Timestamp,
  // varlen
  Varchar,
  Varbinary,
  // NULL, '18' and a $1 without a declared type. The binder replaces it: later stages never see it
  Unknown,
  // not a value, like a row or the subquery of IN, or not set yet
  Invalid
};

struct SqlType {
  SqlTypeId id;
  u8 precision = 0, scale = 0;

  SqlType() : id(SqlTypeId::Invalid) {}

  SqlType(SqlTypeId id) : id(id) {}

  SqlType(SqlTypeId id, u8 prec, u8 scale) : id(id), precision(prec), scale(scale) {}

  SqlTypeId GetTypeId() const { return id; }

  PhysicalType ToPhysical() const {
    switch (id) {
    case SqlTypeId::Boolean: return PhysicalType::BOOL;
    case SqlTypeId::TinyInt: return PhysicalType::I8;
    case SqlTypeId::SmallInt: return PhysicalType::I16;
    case SqlTypeId::Integer: return PhysicalType::I32;
    case SqlTypeId::BigInt: return PhysicalType::I64;
    case SqlTypeId::Double: return PhysicalType::F64;
    case SqlTypeId::Decimal: return precision <= 18 ? PhysicalType::I64 : PhysicalType::I128;
    case SqlTypeId::Date: return PhysicalType::I32;      // days since epoch
    case SqlTypeId::Timestamp: return PhysicalType::I64; // microseconds since epoch
    case SqlTypeId::Varchar:
    case SqlTypeId::Varbinary: return PhysicalType::STRING;
    case SqlTypeId::Unknown:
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
  case SqlTypeId::Double: return "DOUBLE";
  case SqlTypeId::Decimal: return "DECIMAL";
  case SqlTypeId::Date: return "DATE";
  case SqlTypeId::Timestamp: return "TIMESTAMP";
  case SqlTypeId::Varchar: return "VARCHAR";
  case SqlTypeId::Varbinary: return "VARBINARY";
  case SqlTypeId::Unknown: return "UNKNOWN";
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
  case SqlTypeId::BigInt: return true;
  default: return false;
  }
}

inline std::string SqlTypeToString(SqlType t) {
  if (t.id == SqlTypeId::Decimal) return fmt::format("DECIMAL({},{})", t.precision, t.scale);
  return std::string(SqlTypeIdToString(t.id));
}

// Rank of a numeric operand type: the wider type wins. Matches the order the
// old type_id enum relied on (signed < unsigned < DOUBLE), with DECIMAL just
// below DOUBLE. -1 for types arithmetic doesn't accept.
// TODO: the binder should own these rules (and insert casts); this only gives
// the parse tree a best-effort type.
inline int NumericRank(SqlTypeId id) {
  switch (id) {
  case SqlTypeId::Boolean: return 0;
  case SqlTypeId::TinyInt: return 1;
  case SqlTypeId::SmallInt: return 2;
  case SqlTypeId::Integer: return 3;
  case SqlTypeId::BigInt: return 4;
  case SqlTypeId::Decimal: return 9;
  case SqlTypeId::Double: return 10;
  case SqlTypeId::Date:
  case SqlTypeId::Timestamp:
  case SqlTypeId::Varchar:
  case SqlTypeId::Varbinary:
  case SqlTypeId::Unknown:
  case SqlTypeId::Invalid: return -1;
  }
  return -1;
}

inline bool IsNumeric(const SqlTypeId id) {
  return id != SqlTypeId::Boolean && NumericRank(id) >= 0;
}

} // namespace db7