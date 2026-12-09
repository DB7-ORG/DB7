#include "execution/codegen/operations/sql_ops.hpp"
#include "execution/codegen/code_builder.hpp"
#include "execution/codegen/values/value.hpp"
#include "shared/macro_helper.hpp"
#include "shared/number_util.hpp"
#include "shared/types/sql_type_defs.hpp"
#include "shared/types/type_defs.hpp"

#include <cmath>
#include <optional>
#include <span>

namespace db7::execution {

std::optional<Value<bool>> Operators::OrNull(const std::optional<Value<bool>> &a,
                                             const std::optional<Value<bool>> &b) {
  if (a && b) return *a | *b; // both can be NULL: emit one `or`
  if (a) return a;            // only a can be NULL: reuse a's flag, no code
  if (b) return b;            // only b can be NULL: reuse b's flag, no code
  return std::nullopt;        // neither can be NULL: result can't be either
}

Value<bool> OrNot(Value<bool> x, Value<bool> y) { return {x.cb(), x.cb().ICmpUGE(x.ir(), y.ir())}; }

// x & !y in one instruction: on bits, (x > y) is true only for x = 1, y = 0
Value<bool> AndNot(Value<bool> x, Value<bool> y) {
  return {x.cb(), x.cb().ICmpUGT(x.ir(), y.ir())};
}

void RaiseIfNotNull(Codegen &cg, Value<bool> cond, const std::optional<Value<bool>> &null,
                    std::string_view message, shared::ErrorCode code) {
  cg.RaiseIfNotNull(cond, null, message, code);
}

template <Integer T>
static IRValue RaiseOnOverflow(Codegen &cg, Checked<T> c, const std::optional<Value<bool>> &null) {
  RaiseIfNotNull(cg, c.overflow, null, "integer out of range",
                 shared::ErrorCode::ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE);
  return c.value.ir();
}

// Integer / and %. Never executes a trapping division: x86 faults on x / 0 and
// MIN / -1, and a NULL row's divisor may hold 0. Such divisors are replaced by 1.
template <Integer T>
static IRValue DivMod(Codegen &cg, ArithOp op, Value<T> l, Value<T> r,
                      const std::optional<Value<bool>> &null) {
  CodeBuilder &cb = l.cb();

  Value<bool> zero = r == T(0);
  RaiseIfNotNull(cg, zero, null, "division by zero", shared::ErrorCode::ERRCODE_DIVISION_BY_ZERO);

  std::optional<Value<bool>> unsafe = null;
  if constexpr (kSigned<T>) {
    Value<bool> minByMinusOne = (l == NumberUtil::MinOf<T>()) & (r == T(-1));
    if (op == ArithOp::Div) {
      RaiseIfNotNull(cg, minByMinusOne, null, "integer out of range",
                     shared::ErrorCode::ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE); // MIN / -1 doesn't fit
    } else if (op == ArithOp::Mod) {
      unsafe = unsafe ? (*unsafe | minByMinusOne) : minByMinusOne; // MIN % -1 = 0 = MIN % 1
    }
  }

  Value<T> divisor = unsafe ? Select(*unsafe, Value<T>(cb, T(1)), r) : r;
  return op == ArithOp::Div ? (l / divisor).ir() : (l % divisor).ir();
}

SqlValue Operators::Arith(Codegen &cg, ArithOp op, const SqlValue &a, const SqlValue &b,
                          const SqlType &result) {
  PhysicalType p = result.ToPhysical();
  DB7_ASSERT(a.Type().ToPhysical() == p && b.Type().ToPhysical() == p,
             "binder must cast operands to the result's physical type");
  CodeBuilder &cb = cg.Builder();
  auto null = OrNull(a.Null(), b.Null());

  IRValue r = VisitPhysical(p, [&]<class T>() -> IRValue {
    if constexpr (Float<T>) {
      Value<T> l = a.As<T>(cb), rr = b.As<T>(cb);
      switch (op) {
      case ArithOp::Add: return (l + rr).ir();
      case ArithOp::Sub: return (l - rr).ir();
      case ArithOp::Mul: return (l * rr).ir();
      case ArithOp::Div: return (l / rr).ir(); // IEEE: x / 0.0 = ±inf / NaN
      case ArithOp::Mod: break;                // binder rejects DOUBLE % DOUBLE
      }
    } else if constexpr (Integer<T>) {
      Value<T> l = a.As<T>(cb), rr = b.As<T>(cb);
      switch (op) {
      case ArithOp::Add:
        return RaiseOnOverflow(cg, WithOverflow(&CodeBuilder::AddWithOverflow, l, rr), null);
      case ArithOp::Sub:
        return RaiseOnOverflow(cg, WithOverflow(&CodeBuilder::SubWithOverflow, l, rr), null);
      case ArithOp::Mul:
        return RaiseOnOverflow(cg, WithOverflow(&CodeBuilder::MulWithOverflow, l, rr), null);
      case ArithOp::Div:
      case ArithOp::Mod: return DivMod(cg, op, l, rr, null);
      }
    }
    DB7_UNREACHABLE(); // bool, strings
  });

  return SqlValue(result, r, null);
}

SqlValue Operators::Negate(Codegen &cg, const SqlValue &a) {
  CodeBuilder &cb = cg.Builder();

  IRValue r = VisitPhysical(a.Type(), [&]<class T>() -> IRValue {
    if constexpr (Number<T> && kSigned<T>) {
      Value<T> v = a.As<T>(cb);
      if constexpr (Integer<T>) // -MIN doesn't fit, e.g. -(-2147483648) for INTEGER
        RaiseIfNotNull(cg, v == NumberUtil::MinOf<T>(), a.Null(), "integer out of range",
                       shared::ErrorCode::ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE);
      return (-v).ir();
    } else {
      DB7_UNREACHABLE(); // bool, unsigned, strings: binder rejects unary minus
    }
  });

  return SqlValue(a.Type(), r, a.Null());
}

// BOOLEAN ordering: false < true (as in Postgres and DuckDB).
Value<bool> Operators::CompareBool(CmpOp op, Value<bool> l, Value<bool> r) {
  switch (op) {
  case CmpOp::Eq: return l == r;
  case CmpOp::Ne: return l != r;
  case CmpOp::Lt: return (!l) & r;
  case CmpOp::Gt: return l & (!r);
  case CmpOp::Le: return (!l) | r;
  case CmpOp::Ge: return l | (!r);
  }
  DB7_UNREACHABLE();
}

// Integers, decimals (same scale), DATE, TIMESTAMP. Value<T> picks signed/unsigned.
template <Integer T>
Value<bool> Operators::CompareInt(CmpOp op, Value<T> l, Value<T> r) {
  switch (op) {
  case CmpOp::Eq: return l == r;
  case CmpOp::Ne: return l != r;
  case CmpOp::Lt: return l < r;
  case CmpOp::Le: return l <= r;
  case CmpOp::Gt: return l > r;
  case CmpOp::Ge: return l >= r;
  }
  DB7_UNREACHABLE();
}

// SQL float semantics (Postgres, DuckDB): NaN = NaN, and NaN is greater than
// every other value. Plain IEEE comparisons would make every NaN comparison false.
template <Float T>
Value<bool> Operators::CompareFloat(CmpOp op, Value<T> l, Value<T> r) {
  Value<bool> ln = l != l; // true only for NaN
  Value<bool> rn = r != r;
  Value<bool> eq = (l == r) | (ln & rn);
  switch (op) {
  case CmpOp::Eq: return eq;
  case CmpOp::Ne: return !eq;
  case CmpOp::Gt: return (!rn) & (ln | (l > r));
  case CmpOp::Le: return !((!rn) & (ln | (l > r)));
  case CmpOp::Lt: return (!ln) & (rn | (l < r));
  case CmpOp::Ge: return !((!ln) & (rn | (l < r)));
  }
  DB7_UNREACHABLE();
}

SqlValue Operators::Compare(Codegen &cg, CmpOp op, const SqlValue &a, const SqlValue &b) {
  DB7_ASSERT(SqlType::SameType(a.Type(), b.Type()), "binder must cast both sides to a common type");
  CodeBuilder &cb = cg.Builder();
  auto null = OrNull(a.Null(), b.Null());

  Value<bool> r = VisitPhysical(a.Type(), [&]<class T>() -> Value<bool> {
    if constexpr (std::is_same_v<T, bool>)
      return CompareBool(op, a.As<bool>(cb), b.As<bool>(cb));
    else if constexpr (Integer<T>)
      return CompareInt(op, a.As<T>(cb), b.As<T>(cb));
    else if constexpr (Float<T>)
      return CompareFloat(op, a.As<T>(cb), b.As<T>(cb));
    // TODO else if constexpr (String<T>) {}
    else
      DB7_UNREACHABLE(); // strings: separate CompareStrings (runtime call), not done yet
  });

  return SqlValue(SqlType{SqlTypeId::Boolean, null.has_value()}, r.ir(), null);
}

SqlValue Operators::And(Codegen &cg, const SqlValue &a, const SqlValue &b) {
  DB7_ASSERT(a.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  DB7_ASSERT(b.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  CodeBuilder &cb = cg.Builder();
  Value<bool> l = a.As<bool>(cb);
  Value<bool> r = b.As<bool>(cb);
  auto res = (l & r).ir();

  const auto &an = a.Null();
  const auto &bn = b.Null();
  std::optional<Value<bool>> null;
  if (an && bn) {
    null = (*an | *bn) & (*an | l) & (*bn | r);
  } else if (an) {
    null = *an & r;
  } else if (bn) {
    null = *bn & l;
  }

  return SqlValue(SqlType{SqlTypeId::Boolean, null.has_value()}, res, null);
}

SqlValue Operators::Or(Codegen &cg, const SqlValue &a, const SqlValue &b) {
  DB7_ASSERT(a.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  DB7_ASSERT(b.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  CodeBuilder &cb = cg.Builder();
  Value<bool> l = a.As<bool>(cb);
  Value<bool> r = b.As<bool>(cb);
  auto res = (l | r).ir();

  const auto &an = a.Null();
  const auto &bn = b.Null();
  std::optional<Value<bool>> null;
  if (an && bn) {
    null = (*an | *bn) & OrNot(*an, l) & OrNot(*bn, r); // NULL unless some side is a definite TRUE
  } else if (an) {
    null = AndNot(*an, r); // NULL OR FALSE = NULL, NULL OR TRUE = TRUE
  } else if (bn) {
    null = AndNot(*bn, l);
  }

  return SqlValue(SqlType{SqlTypeId::Boolean, null.has_value()}, res, null);
}

// TRUE iff both are TRUE: (a & b) and neither side is NULL.
SqlValue Operators::AndCond(Codegen &cg, const SqlValue &a, const SqlValue &b) {
  DB7_ASSERT(a.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  DB7_ASSERT(b.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  CodeBuilder &cb = cg.Builder();
  Value<bool> res = a.As<bool>(cb) & b.As<bool>(cb);
  if (auto null = OrNull(a.Null(), b.Null())) res = res & !*null;
  return SqlValue(SqlType{SqlTypeId::Boolean, false}, res.ir(), std::nullopt);
}

// TRUE iff either is a definite TRUE.
SqlValue Operators::OrCond(Codegen &cg, const SqlValue &a, const SqlValue &b) {
  DB7_ASSERT(a.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  DB7_ASSERT(b.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  CodeBuilder &cb = cg.Builder();
  Value<bool> res = IsTrue(cb, a) | IsTrue(cb, b);
  return SqlValue(SqlType{SqlTypeId::Boolean, false}, res.ir(), std::nullopt);
}

SqlValue Operators::Not(Codegen &cg, const SqlValue &a) {
  DB7_ASSERT(a.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  CodeBuilder &cb = cg.Builder();
  Value<bool> l = a.As<bool>(cb);
  IRValue r = (!l).ir();
  return SqlValue(a.Type(), r, a.Null());
}

SqlValue Operators::IsNull(Codegen &cg, const SqlValue &a) {
  CodeBuilder &cb = cg.Builder();
  Value<bool> res = a.Null() ? *a.Null() : Value<bool>(cb, false);
  return SqlValue(SqlType{SqlTypeId::Boolean, false}, res.ir(), std::nullopt);
}

// COALESCE(x0, x1, ..., xn): first non-NULL argument. The binder has cast all
// arguments to the common result type.
SqlValue Operators::Coalesce(Codegen &cg, std::span<const SqlValue> args, const SqlType &result) {
  DB7_ASSERT(!args.empty(), "COALESCE needs at least one argument");
  CodeBuilder &cb = cg.Builder();

  // Running result: the first non-NULL argument seen so far.
  IRValue value = args[0].IR();
  std::optional<Value<bool>> null = args[0].Null();

  // Stop once the running result can't be NULL: later arguments can never win.
  for (size_t i = 1; i < args.size() && null; i++) {
    value = cb.Select(null->ir(), args[i].IR(), value); // all NULL so far ? x_i : keep
    if (args[i].Null())
      null = *null & *args[i].Null(); // still NULL only if x_i is NULL too
    else
      null = std::nullopt; // x_i is never NULL: result never is
  }

  SqlType type = result;
  type.nullable = null.has_value();
  return SqlValue(type, value, null);
}

Value<bool> Operators::IsTrue(CodeBuilder &cb, const SqlValue &v) {
  DB7_ASSERT(v.Type().id == SqlTypeId::Boolean, "IsTrue requires a BOOLEAN");
  Value<bool> b = v.As<bool>(cb);
  return v.Null() ? (b & (!*v.Null())) : b;
}

/**
 * CASTS
 */

// TODO execution date, timestamp, decimals and string
SqlValue Operators::Cast(Codegen &cg, const SqlValue &v, const SqlType &to) {
  SqlType out = to;

  /* Same type case just return same value w null type field adjusted */
  out.nullable = v.Null().has_value();
  if (SqlType::SameType(v.Type(), to)) { return SqlValue(out, v.IR(), v.Null()); }

  // DECIMAL(10,2) -> DECIMAL(12,4) can have the same physical type but still
  // needs rescaling, so decimals get their own path (later).
  if (v.Type().id == SqlTypeId::Decimal || to.id == SqlTypeId::Decimal) {
    return SqlValue(out, CastDecimal(cg, v, to), v.Null());
  }
  if (v.Type().ToPhysical() == PhysicalType::STRING || to.ToPhysical() == PhysicalType::STRING)
    DB7_UNIMPLEMENTED();

  // DATE AND TIMESTAMP
  auto is_temporal = [](const SqlType &t) {
    return t.id == SqlTypeId::Date || t.id == SqlTypeId::Timestamp;
  };
  if (is_temporal(v.Type()) || is_temporal(to)) DB7_UNIMPLEMENTED();

  CodeBuilder &cb = cg.Builder();
  const auto &null = v.Null();

  IRValue r = VisitPhysical(v.Type(), [&]<class From>() -> IRValue {
    return VisitPhysical(to, [&]<class To>() -> IRValue {
      if constexpr (std::is_same_v<From, To>) {
        return v.IR(); // different SQL types, same physical representation (e.g. DATE <-> INTEGER)
      } else if constexpr (Integer<From> && Integer<To>) {
        return CastInt<From, To>(cg, v.As<From>(cb), null);
      } else if constexpr (Integer<From> && Float<To>) {
        return execution::Cast<To>(v.As<From>(cb)).ir(); // sitofp / uitofp, never fails
      } else if constexpr (Float<From> && Integer<To>) {
        return CastFloatToInt<From, To>(cg, v.As<From>(cb), null);
      } else if constexpr (std::is_same_v<From, bool> && Integer<To>) {
        return execution::Cast<To>(v.As<bool>(cb)).ir(); // true -> 1
      } else if constexpr (Integer<From> && std::is_same_v<To, bool>) {
        return execution::Cast<bool>(v.As<From>(cb)).ir(); // x != 0
      } else {
        DB7_UNIMPLEMENTED(); // anything else: the binder shouldn't produce it yet
      }
    });
  });

  return SqlValue(out, r, null);
}

template <class From, class To>
inline constexpr bool kWidening = (kSigned<From> == kSigned<To> && sizeof(To) >= sizeof(From)) ||
                                  (!kSigned<From> && kSigned<To> && sizeof(To) > sizeof(From));

template <Integer From, Integer To>
IRValue Operators::CastInt(Codegen &cg, Value<From> v, const std::optional<Value<bool>> &null) {
  Value<To> r = execution::Cast<To>(v); // sext / zext / trunc / nothing
  if constexpr (!kWidening<From, To>) {
    Value<bool> ok = execution::Cast<From>(r) == v;
    if constexpr (kSigned<From> != kSigned<To>) ok = ok & ((r < To(0)) == (v < From(0)));
    cg.RaiseIfNotNull(!ok, null, "integer out of range",
                      shared::ErrorCode::ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE);
  }
  return r.ir();
}

// Round to nearest, ties to even, without an intrinsic: at 2^52 doubles have no
// fractional bits, so (x + 2^52) - 2^52 forces the hardware to round x.
template <Float T>
Value<T> Operators::RoundEven(Value<T> x) {
  static_assert(std::is_same_v<T, double>, "the 2^52 trick is for double");
  CodeBuilder &cb = x.cb();
  const double big = 4503599627370496.0;                               // 2^52
  Value<T> s = Select(x < 0.0, Value<T>(cb, -big), Value<T>(cb, big)); // same sign as x
  Value<T> t = (x + s) - s;
  return Select((x > -big) & (x < big), t, x); // |x| >= 2^52 is already integral; NaN stays NaN
}

// Postgres: round to nearest (rint), error if NaN, infinite or out of range.
template <Float From, Integer To>
IRValue Operators::CastFloatToInt(Codegen &cg, Value<From> v,
                                  const std::optional<Value<bool>> &null) {
  CodeBuilder &cb = cg.Builder();
  Value<From> rounded = RoundEven(v);

  // Valid range [lo, hi): both are powers of two, so exact as doubles. NaN fails both tests.
  constexpr int bits = sizeof(To) * 8;
  const From hi = std::ldexp(From(1), kSigned<To> ? bits - 1 : bits);
  const From lo = kSigned<To> ? -hi : From(0);
  Value<bool> ok = (rounded >= lo) & (rounded < hi);
  cg.RaiseIfNotNull(!ok, null, "integer out of range",
                    shared::ErrorCode::ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE);

  // fptosi on an out-of-range value is poison in LLVM. Only NULL rows can still
  // get here with one, so give them 0 instead.
  Value<From> safe = null ? Select(ok, rounded, Value<From>(cb, From(0))) : rounded;
  return execution::Cast<To>(safe).ir();
}

template <class T>
constexpr T Pow10(int k) {
  T r = 1;
  while (k-- > 0) r *= 10;
  return r;
}

// Change the scale of a scaled integer. W is wide enough for both types.
template <Integer W>
Value<W> Operators::Rescale(Codegen &cg, Value<W> v, int from_scale, int to_scale,
                            const std::optional<Value<bool>> &null) {
  CodeBuilder &cb = v.cb();
  if (to_scale > from_scale) { // more decimal places: multiply, can overflow
    Value<W> f(cb, Pow10<W>(to_scale - from_scale));
    auto c = WithOverflow(&CodeBuilder::MulWithOverflow, v, f);
    cg.RaiseIfNotNull(c.overflow, null, "numeric field overflow",
                      shared::ErrorCode::ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE);
    return c.value;
  }
  if (to_scale < from_scale) { // fewer: divide, rounding half away from zero
    const W d = Pow10<W>(from_scale - to_scale);
    Value<W> half = Select(v < W(0), Value<W>(cb, -d / 2), Value<W>(cb, d / 2));
    return (v + half) / d; // constant non-zero divisor: can't trap
  }
  return v;
}
template <Integer W>
static void CheckPrecision(Codegen &cg, Value<W> x, int precision,
                           const std::optional<Value<bool>> &null) {
  const W limit = Pow10<W>(precision);
  cg.RaiseIfNotNull(!((x < limit) & (x > -limit)), null, "numeric field overflow",
                    shared::ErrorCode::ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE);
}

template <Integer To>
static IRValue DoubleToDecimal(Codegen &cg, Value<double> v, const SqlType &to,
                               const std::optional<Value<bool>> &null) {
  // TODO implement double to decimal
  (void)cg;
  (void)v;
  (void)to;
  (void)null;
  DB7_UNIMPLEMENTED();
}

// Any cast with a DECIMAL on at least one side. Returns the payload.
IRValue Operators::CastDecimal(Codegen &cg, const SqlValue &v, const SqlType &to) {
  CodeBuilder &cb = cg.Builder();
  const auto &null = v.Null();
  const bool from_dec = v.Type().id == SqlTypeId::Decimal;
  const bool to_dec = to.id == SqlTypeId::Decimal;

  return VisitPhysical(v.Type(), [&]<class From>() -> IRValue {
    return VisitPhysical(to, [&]<class To>() -> IRValue {
      if constexpr (Integer<From>) { // depends only on From: discarded for bool/double
        if constexpr (Integer<To>) {
          if (from_dec && to_dec) { // DECIMAL -> DECIMAL
            using W = std::conditional_t<(sizeof(From) >= sizeof(To)), From, To>;
            Value<W> x = execution::Cast<W>(v.As<From>(cb));
            x = Rescale<W>(cg, x, v.Type().scale, to.scale, null);
            CheckPrecision<W>(cg, x, to.precision, null);
            return execution::Cast<To>(x).ir();
          }
          if (to_dec) { // integer -> DECIMAL
            using Wider = std::conditional_t<(sizeof(From) >= sizeof(To)), From, To>;
            using W = std::conditional_t<kSigned<From>, Wider, __int128>;
            Value<W> x = execution::Cast<W>(v.As<From>(cb));
            x = Rescale<W>(cg, x, 0, to.scale, null);
            CheckPrecision<W>(cg, x, to.precision, null);
            return execution::Cast<To>(x).ir();
          }
          // DECIMAL -> integer
          Value<From> whole = Rescale<From>(cg, v.As<From>(cb), v.Type().scale, 0, null);
          return CastInt<From, To>(cg, whole, null);
        } else if constexpr (Float<To>) { // DECIMAL -> DOUBLE
          Value<To> d = execution::Cast<To>(v.As<From>(cb));
          return (d / Pow10<To>(v.Type().scale)).ir();
        } else {
          DB7_UNIMPLEMENTED(); // DECIMAL -> BOOLEAN / strings
        }
      } else if constexpr (Float<From> && Integer<To>) { // DOUBLE -> DECIMAL
        return DoubleToDecimal<To>(cg, v.As<From>(cb), to, null);
      } else {
        DB7_UNIMPLEMENTED(); // BOOLEAN -> DECIMAL, strings
      }
    });
  });
}

} // namespace db7::execution