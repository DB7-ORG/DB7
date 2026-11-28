#include "execution/codegen/operations/sql_ops.hpp"
#include "shared/types/type_defs.hpp"

namespace db7::execution {

std::optional<Value<bool>> Operators::OrNull(const std::optional<Value<bool>> &a,
                                             const std::optional<Value<bool>> &b) {
  if (a && b) return *a | *b; // both can be NULL: emit one `or`
  if (a) return a;            // only a can be NULL: reuse a's flag, no code
  if (b) return b;            // only b can be NULL: reuse b's flag, no code
  return std::nullopt;        // neither can be NULL: result can't be either
}

SqlValue Operators::Arith(Codegen &cg, ArithOp op, const SqlValue &a, const SqlValue &b,
                          const SqlType &result) {
  DB7_ASSERT(SqlType::SameType(a.Type(), b.Type()), "binder must insert casts");
  CodeBuilder &cb = cg.CodeBuilder();

  IRValue r = VisitPhysical(a.Type(), [&]<class T>() -> IRValue {
    if constexpr (Number<T>) {
      Value<T> l = a.As<T>(cb), rr = b.As<T>(cb);
      switch (op) {
      case ArithOp::Add: return (l + rr).ir();
      case ArithOp::Sub: return (l - rr).ir();
      case ArithOp::Mul: return (l * rr).ir();
      case ArithOp::Div: return (l / rr).ir();
      case ArithOp::Mod: {
        if constexpr (Integer<T>)
          return (l % rr).ir();
        else
          break;
      }
      }
    } else
      DB7_UNREACHABLE(); // strings take their own path
  });

  return SqlValue(result, r, OrNull(a.Null(), b.Null()));
}

// SqlValue Operators::Negate(Codegen &cg, const SqlValue &a) {}

SqlValue Operators::Not(Codegen &cg, const SqlValue &a) {
  DB7_ASSERT(a.Type().ToPhysical() == PhysicalType::BOOL, "binder must insert casts");
  CodeBuilder &cb = cg.CodeBuilder();
  Value<bool> l = a.As<bool>(cb);
  IRValue r = (!l).ir();
  return SqlValue(a.Type(), r, a.Null());
}

} // namespace db7::execution