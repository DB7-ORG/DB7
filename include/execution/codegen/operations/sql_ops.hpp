#pragma once

#include "execution/codegen/codegen.hpp"
#include "execution/codegen/values/sql_value.hpp"
#include "storage/varlen_entry.hpp"

#include <cstdint>
#include <utility>

namespace db7::execution {

class Operators {
private:
  template <class F>
  static decltype(auto) VisitPhysical(PhysicalType t, F &&f) {
    switch (t) {
    case PhysicalType::BOOL: return f.template operator()<bool>();
    case PhysicalType::I8: return f.template operator()<int8_t>();
    case PhysicalType::I16: return f.template operator()<int16_t>();
    case PhysicalType::I32: return f.template operator()<int32_t>();
    case PhysicalType::I64: return f.template operator()<int64_t>();
    case PhysicalType::I128: return f.template operator()<__int128>();
    case PhysicalType::U8: return f.template operator()<uint8_t>();
    case PhysicalType::U16: return f.template operator()<uint16_t>();
    case PhysicalType::U32: return f.template operator()<uint32_t>();
    case PhysicalType::U64: return f.template operator()<uint64_t>();
    case PhysicalType::F64: return f.template operator()<double>();
    case PhysicalType::STRING: return f.template operator()<storage::VarlenEntry>();
    case PhysicalType::INVALID: break;
    }
    DB7_UNREACHABLE();
  }

  template <class F>
  static decltype(auto) VisitPhysical(const SqlType &t, F &&f) {
    return VisitPhysical(t.ToPhysical(), std::forward<F>(f));
  }

  static std::optional<Value<bool>> OrNull(const std::optional<Value<bool>> &a,
                                           const std::optional<Value<bool>> &b);

  static Value<bool> CompareBool(CmpOp op, Value<bool> l, Value<bool> r);

  template <Integer T>
  static Value<bool> CompareInt(CmpOp op, Value<T> l, Value<T> r);

  template <Float T>
  static Value<bool> CompareFloat(CmpOp op, Value<T> l, Value<T> r);

  template <Integer From, Integer To>
  static IRValue CastInt(Codegen &cg, Value<From> v, const std::optional<Value<bool>> &null);

  template <Float From, Integer To>
  static IRValue CastFloatToInt(Codegen &cg, Value<From> v, const std::optional<Value<bool>> &null);

  template <Float T>
  static Value<T> RoundEven(Value<T> x);

  template <Integer W>
  static Value<W> Rescale(Codegen &cg, Value<W> v, int from_scale, int to_scale,
                          const std::optional<Value<bool>> &null);

  static IRValue CastDecimal(Codegen &cg, const SqlValue &v, const SqlType &to);

public:
  // result type always comes from the bound expression, never recomputed here
  static SqlValue Arith(Codegen &cg, ArithOp op, const SqlValue &a, const SqlValue &b,
                        const SqlType &result);
  static SqlValue Negate(Codegen &cg, const SqlValue &a);
  static SqlValue Compare(Codegen &cg, CmpOp op, const SqlValue &a, const SqlValue &b);

  static SqlValue Cast(Codegen &cg, const SqlValue &v, const SqlType &to);

  // special NULL handling
  static SqlValue And(Codegen &cg, const SqlValue &a, const SqlValue &b); // three-valued logic
  static SqlValue Or(Codegen &cg, const SqlValue &a, const SqlValue &b);

  // sql_ops.hpp, in Operators (public)
  // Condition context (WHERE / ON / HAVING / CASE WHEN): true iff the SQL result is TRUE.
  // NULL and FALSE both give false, so the result is never NULL.
  static SqlValue AndCond(Codegen &cg, const SqlValue &a, const SqlValue &b);
  static SqlValue OrCond(Codegen &cg, const SqlValue &a, const SqlValue &b);

  static SqlValue Not(Codegen &cg, const SqlValue &a);
  static SqlValue IsNull(Codegen &cg, const SqlValue &a); // never NULL itself
  static SqlValue Coalesce(Codegen &cg, std::span<const SqlValue> args, const SqlType &result);

  // bridge to machine-level control flow (WHERE semantics: NULL -> false)
  static Value<bool> IsTrue(CodeBuilder &cb, const SqlValue &v);
};
} // namespace db7::execution