#pragma once

#include "execution/codegen/code_builder.hpp"
#include "shared/macro_helper.hpp"
#include "shared/types/sql_type_defs.hpp"
#include "shared/types/type_defs.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace db7::execution {

// ------------------------------------------------------------------ concepts
template <class T>
concept Integer =
    (std::is_integral_v<T> && !std::is_same_v<T, bool>) || std::is_same_v<T, __int128>;

template <class T>
concept Float = std::is_floating_point_v<T>;

template <class T>
concept Number = Integer<T> || Float<T>;

template <class T>
concept Bits = Integer<T> || std::is_same_v<T, bool>; // & | ^

template <class T>
concept Scalar = Number<T> || std::is_same_v<T, bool>; // can be a literal operand

template <class T>
concept Pointer = std::is_pointer_v<T>;

template <class T>
concept Equatable = Scalar<T> || Pointer<T>; // == !=

// std::is_signed_v<__int128> is false in strict -std=c++XX mode, so use our own.
template <class T>
inline constexpr bool kSigned = std::is_signed_v<T> || std::is_same_v<T, __int128>;

// --------------------------------------------------------------------- Value
template <class T>
class Value {
private:
  CodeBuilder *cb_; // pointer, not reference, so Value stays assignable
  IRValue ir_;

public:
  using Type = T;

  Value(CodeBuilder &cb, IRValue ir) : cb_(&cb), ir_(ir) {}

  // Constant. A template so that a literal `0` picks this, not the IRValue
  // constructor (0 is also a null pointer constant).
  template <class U>
    requires Scalar<T> && Scalar<U>
  Value(CodeBuilder &cb, U c) : cb_(&cb), ir_(cb.Const<T>(static_cast<T>(c))) {}

  Value(CodeBuilder &cb, std::nullptr_t)
    requires Pointer<T>
      : cb_(&cb), ir_(cb.Null()) {}

  CodeBuilder &cb() const { return *cb_; }
  IRValue ir() const { return ir_; }

  // p[i]: load element i
  template <Integer I>
  Value<std::remove_pointer_t<T>> operator[](Value<I> i) const
    requires Pointer<T> && (!std::is_void_v<std::remove_pointer_t<T>>)
  {
    using E = std::remove_pointer_t<T>;
    IRValue addr = cb_->GEP(cb_->Type<E>(), ir_, i.ir());
    return {*cb_, cb_->Load(cb_->Type<E>(), addr)};
  }

  Value<std::remove_pointer_t<T>> operator[](int64_t i) const
    requires Pointer<T> && (!std::is_void_v<std::remove_pointer_t<T>>)
  {
    return (*this)[Value<int64_t>(*cb_, i)];
  }
};

// ------------------------------------------------------ binary operator macro
//
// DB7_BINARY(op, concept, result, expr) generates three overloads:
//   Value<T> op Value<T>
//   Value<T> op literal      (literal converts to T)
//   literal  op Value<T>
// Inside `expr`: `cb` is the builder, `l` / `r` are the operands' IRValues.
// Ternaries on constexpr bools pick the instruction; only one is emitted.

#define DB7_BINARY(OP, CONCEPT, RESULT, EXPR)                                                      \
  template <CONCEPT T>                                                                             \
  RESULT operator OP(Value<T> a, Value<T> b) {                                                     \
    DB7_ASSERT(&a.cb() == &b.cb(), "operands come from different CodeBuilders");                   \
    CodeBuilder &cb = a.cb();                                                                      \
    IRValue l = a.ir();                                                                            \
    IRValue r = b.ir();                                                                            \
    return RESULT(cb, EXPR);                                                                       \
  }                                                                                                \
  template <CONCEPT T>                                                                             \
    requires Scalar<T>                                                                             \
  RESULT operator OP(Value<T> a, std::type_identity_t<T> b) {                                      \
    return a OP Value<T>(a.cb(), b);                                                               \
  }                                                                                                \
  template <CONCEPT T>                                                                             \
    requires Scalar<T>                                                                             \
  RESULT operator OP(std::type_identity_t<T> a, Value<T> b) {                                      \
    return Value<T>(b.cb(), a) OP b;                                                               \
  }

// clang-format off

// arithmetic
DB7_BINARY(+, Number,  Value<T>, Float<T> ? cb.FAdd(l, r) : cb.Add(l, r))
DB7_BINARY(-, Number,  Value<T>, Float<T> ? cb.FSub(l, r) : cb.Sub(l, r))
DB7_BINARY(*, Number,  Value<T>, Float<T> ? cb.FMul(l, r) : cb.Mul(l, r))
DB7_BINARY(/, Number,  Value<T>, Float<T> ? cb.FDiv(l, r) : kSigned<T> ? cb.SDiv(l, r) : cb.UDiv(l, r))
DB7_BINARY(%, Integer, Value<T>, kSigned<T> ? cb.SRem(l, r) : cb.URem(l, r))

// bitwise (also logical, non-short-circuit, on bool)
DB7_BINARY(&,  Bits,    Value<T>, cb.And(l, r))
DB7_BINARY(|,  Bits,    Value<T>, cb.Or(l, r))
DB7_BINARY(^,  Bits,    Value<T>, cb.Xor(l, r))
DB7_BINARY(<<, Integer, Value<T>, cb.Shl(l, r))
DB7_BINARY(>>, Integer, Value<T>, kSigned<T> ? cb.AShr(l, r) : cb.LShr(l, r))

// comparison
DB7_BINARY(==, Equatable, Value<bool>, Float<T> ? cb.FCmpOEQ(l, r) : cb.ICmpEQ(l, r))
DB7_BINARY(!=, Equatable, Value<bool>, Float<T> ? cb.FCmpUNE(l, r) : cb.ICmpNE(l, r))
DB7_BINARY(<,  Number, Value<bool>, Float<T> ? cb.FCmpOLT(l, r) : kSigned<T> ? cb.ICmpSLT(l, r) : cb.ICmpULT(l, r))
DB7_BINARY(<=, Number, Value<bool>, Float<T> ? cb.FCmpOLE(l, r) : kSigned<T> ? cb.ICmpSLE(l, r) : cb.ICmpULE(l, r))
DB7_BINARY(>,  Number, Value<bool>, Float<T> ? cb.FCmpOGT(l, r) : kSigned<T> ? cb.ICmpSGT(l, r) : cb.ICmpUGT(l, r))
DB7_BINARY(>=, Number, Value<bool>, Float<T> ? cb.FCmpOGE(l, r) : kSigned<T> ? cb.ICmpSGE(l, r) : cb.ICmpUGE(l, r))

// clang-format on

#undef DB7_BINARY

// p == nullptr, p != nullptr
template <Pointer T>
Value<bool> operator==(Value<T> p, std::nullptr_t) {
  return p == Value<T>(p.cb(), nullptr);
}
template <Pointer T>
Value<bool> operator!=(Value<T> p, std::nullptr_t) {
  return p != Value<T>(p.cb(), nullptr);
}

// -------------------------------------------------------------------- unary
template <Number T>
Value<T> operator-(Value<T> a) {
  CodeBuilder &cb = a.cb();
  return {cb, Float<T> ? cb.FNeg(a.ir()) : cb.Neg(a.ir())};
}

template <Integer T>
Value<T> operator~(Value<T> a) {
  return {a.cb(), a.cb().Not(a.ir())};
}

inline Value<bool> operator!(Value<bool> a) { return {a.cb(), a.cb().Not(a.ir())}; }

// && and || are deliberately not overloaded: overloads can't short-circuit.
// Use & and | (both sides evaluated, branch-free), or an explicit control-flow helper.

// ------------------------------------------------------- compound assignment
// Value is SSA: `a += b` rebinds `a` to a new value; it does not mutate memory.

#define DB7_COMPOUND(OP)                                                                           \
  template <class T, class U>                                                                      \
    requires requires(Value<T> x, U y) { x OP y; }                                                 \
  Value<T> &operator OP## = (Value<T> & a, const U &b) {                                           \
    a = a OP b;                                                                                    \
    return a;                                                                                      \
  }

DB7_COMPOUND(+)
DB7_COMPOUND(-)
DB7_COMPOUND(*)
DB7_COMPOUND(/)
DB7_COMPOUND(%)
DB7_COMPOUND(&)
DB7_COMPOUND(|)
DB7_COMPOUND(^)
DB7_COMPOUND(<<)
DB7_COMPOUND(>>)

#undef DB7_COMPOUND

// ------------------------------------------------------- pointer arithmetic
template <Pointer T, Integer I>
  requires(!std::is_void_v<std::remove_pointer_t<T>>)
Value<T> operator+(Value<T> p, Value<I> i) {
  CodeBuilder &cb = p.cb();
  return {cb, cb.GEP(cb.Type<std::remove_pointer_t<T>>(), p.ir(), i.ir())};
}

template <Pointer T>
  requires(!std::is_void_v<std::remove_pointer_t<T>>)
Value<T> operator+(Value<T> p, int64_t i) {
  return p + Value<int64_t>(p.cb(), i);
}

template <Pointer T>
  requires(!std::is_void_v<std::remove_pointer_t<T>>)
Value<T> operator-(Value<T> p, int64_t i) {
  return p + Value<int64_t>(p.cb(), -i);
}

// *p
template <Pointer T>
  requires(!std::is_void_v<std::remove_pointer_t<T>>)
Value<std::remove_pointer_t<T>> Load(Value<T> p) {
  using E = std::remove_pointer_t<T>;
  CodeBuilder &cb = p.cb();
  return {cb, cb.Load(cb.Type<E>(), p.ir())};
}

// *p = v
template <Pointer T>
void Store(Value<T> p, Value<std::remove_pointer_t<T>> v) {
  p.cb().Store(v.ir(), p.ir());
}

// ------------------------------------------------------------------- select
// cond ? a : b, without a branch
template <class T>
Value<T> Select(Value<bool> cond, Value<T> a, Value<T> b) {
  CodeBuilder &cb = cond.cb();
  return {cb, cb.Select(cond.ir(), a.ir(), b.ir())};
}

// -------------------------------------------------------------------- casts
// Follows C++ static_cast semantics.
template <class To, class From>
Value<To> Cast(Value<From> v) {
  CodeBuilder &cb = v.cb();
  IRValue x = v.ir();
  IRType to = cb.Type<To>();

  if constexpr (std::is_same_v<To, From>) {
    return v;
  } else if constexpr (std::is_same_v<To, bool>) {
    // C++: x != 0, not truncation
    if constexpr (Float<From>)
      return {cb, cb.FCmpUNE(x, cb.Const<From>(0))};
    else if constexpr (Pointer<From>)
      return {cb, cb.ICmpNE(x, cb.Null())};
    else
      return {cb, cb.ICmpNE(x, cb.Const<From>(0))};
  } else if constexpr (Integer<To> && std::is_same_v<From, bool>) {
    return {cb, cb.ZExt(x, to)}; // true -> 1
  } else if constexpr (Integer<To> && Integer<From>) {
    if constexpr (sizeof(To) < sizeof(From))
      return {cb, cb.Trunc(x, to)};
    else if constexpr (sizeof(To) == sizeof(From))
      return {cb, x}; // int32 <-> uint32: same bits, LLVM ints are signless
    else
      return {cb, kSigned<From> ? cb.SExt(x, to) : cb.ZExt(x, to)};
  } else if constexpr (Float<To> && Float<From>) {
    return {cb, sizeof(To) < sizeof(From) ? cb.FPTrunc(x, to) : cb.FPExt(x, to)};
  } else if constexpr (Float<To> && (Integer<From> || std::is_same_v<From, bool>)) {
    return {cb, kSigned<From> ? cb.SIToFP(x, to) : cb.UIToFP(x, to)};
  } else if constexpr (Integer<To> && Float<From>) {
    return {cb, kSigned<To> ? cb.FPToSI(x, to) : cb.FPToUI(x, to)};
  } else if constexpr (Pointer<To> && Pointer<From>) {
    return {cb, x}; // opaque pointers: nothing to emit
  } else if constexpr (Integer<To> && Pointer<From>) {
    return {cb, cb.PtrToInt(x, to)};
  } else if constexpr (Pointer<To> && Integer<From>) {
    return {cb, cb.IntToPtr(x, to)};
  } else {
    static_assert(kAlwaysFalse<To>, "Cast: unsupported conversion");
  }
}
// -------------------------------------------------------------------- overflow
template <Integer T>
struct Checked {
  Value<T> value;
  Value<bool> overflow;
};

using OverflowFn = std::pair<IRValue, IRValue> (CodeBuilder::*)(IRValue, IRValue, bool);

template <Integer T>
Checked<T> WithOverflow(OverflowFn fn, Value<T> a, Value<T> b) {
  CodeBuilder &cb = a.cb();
  auto [v, o] = (cb.*fn)(a.ir(), b.ir(), kSigned<T>);
  return {Value<T>(cb, v), Value<bool>(cb, o)};
}

inline IRType PayloadType(CodeBuilder &cb, const SqlType &t) {
  switch (t.ToPhysical()) {
  case PhysicalType::BOOL: return cb.Type<bool>();
  case PhysicalType::I8:
  case PhysicalType::U8: return cb.Type<int8_t>();
  case PhysicalType::I16:
  case PhysicalType::U16: return cb.Type<int16_t>();
  case PhysicalType::I32:
  case PhysicalType::U32: return cb.Type<int32_t>();
  case PhysicalType::I64:
  case PhysicalType::U64: return cb.Type<int64_t>();
  case PhysicalType::I128: return cb.Type<__int128>();
  case PhysicalType::F64: return cb.Type<double>();
  case PhysicalType::STRING: // depends on the string representation, not decided yet
  case PhysicalType::INVALID: break;
  }
  DB7_UNREACHABLE();
}

} // namespace db7::execution