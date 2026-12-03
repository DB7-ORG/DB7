#pragma once

#include "execution/codegen/codegen.hpp"
#include "execution/codegen/values/sql_value.hpp"
#include "execution/codegen/values/value.hpp"
#include "execution/operators/operator_base.hpp"
#include "parser/expressions/abstract_expression.hpp"

#include <bit>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>

namespace db7::execution {

// ---------------------------------------------------------------- debug print
// Called from generated code: prints one value on its own line.
// `inline` because this is a header; the resolver needs its address:
//   if (name == "db7_debug") return reinterpret_cast<void *>(&execution::db7_debug);
extern "C" inline void db7_debug(int64_t bits, uint8_t is_null, int32_t type_id, int32_t scale) {
  if (is_null) {
    std::cout << "NULL\n";
    return;
  }
  switch (static_cast<SqlTypeId>(type_id)) {
  case SqlTypeId::Boolean: std::cout << (bits ? "true" : "false"); break;
  case SqlTypeId::Double: std::cout << std::bit_cast<double>(bits); break;
  case SqlTypeId::UTinyInt:
  case SqlTypeId::USmallInt:
  case SqlTypeId::UInteger:
  case SqlTypeId::UBigInt: std::cout << static_cast<uint64_t>(bits); break;
  case SqlTypeId::Decimal: {
    const uint64_t mag = bits < 0 ? 0 - static_cast<uint64_t>(bits) : static_cast<uint64_t>(bits);
    uint64_t p10 = 1;
    for (int i = 0; i < scale; i++) p10 *= 10;
    if (bits < 0) std::cout << '-';
    std::cout << mag / p10;
    if (scale > 0) {
      std::string frac = std::to_string(mag % p10);
      std::cout << '.' << std::string(scale - frac.size(), '0') << frac;
    }
    break;
  }
  default: std::cout << bits; // signed integers
  }
  std::cout << '\n';
}

class PrintOperator final : public OperatorBase {
private:
  std::unique_ptr<OperatorBase> child_;
  std::vector<ManagedPointer<parser::AbstractExpression>> proj_exprs_;

  // any value -> 64 bits (doubles as raw bits)
  static IRValue ToSlot(CodeBuilder &cb, const SqlValue &v) {
    IRType i64 = cb.Type<int64_t>();
    switch (v.Type().ToPhysical()) {
    case PhysicalType::BOOL:
    case PhysicalType::U8:
    case PhysicalType::U16:
    case PhysicalType::U32: return cb.ZExt(v.IR(), i64);
    case PhysicalType::F64: return cb.Bitcast(v.IR(), i64);
    case PhysicalType::I64:
    case PhysicalType::U64: return v.IR();
    case PhysicalType::I128: return cb.Trunc(v.IR(), i64); // debug only: low 64 bits
    default: return cb.SExt(v.IR(), i64);                  // I8 / I16 / I32
    }
  }

  // emits: db7_debug(bits, is_null, type_id, scale)
  static void DebugPrint(Codegen &cg, const SqlValue &v) {
    CodeBuilder &cb = cg.Builder();
    Value<bool> null = v.Null() ? *v.Null() : Value<bool>(cb, false);
    auto fn = cg.DeclareExtern<void, int64_t, uint8_t, int32_t, int32_t>("db7_debug");
    cb.Call(fn, {ToSlot(cb, v), execution::Cast<uint8_t>(null).ir(),
                 cb.Const<int32_t>(static_cast<int32_t>(v.Type().id)),
                 cb.Const<int32_t>(v.Type().scale)});
  }

public:
  static constexpr OperatorType kType = PRINT;
  PrintOperator(std::unique_ptr<OperatorBase> child,
                std::vector<ManagedPointer<parser::AbstractExpression>> proj_exprs)
      : OperatorBase(kType), child_(std::move(child)), proj_exprs_(std::move(proj_exprs)) {}

  void Generate(ExecutionContext &context, GenCallback callback) override {
    for (auto e : proj_exprs_) context.AddExpressionColumns(*e);

    child_->Generate(context, [&](ExecutionContext &ctx) {
      for (auto e : proj_exprs_)
        DebugPrint(ctx.Codegen(), ctx.ExprCompiler().Compile(*e, Ctx::Value));
      callback(ctx);
    });
  }
};

} // namespace db7::execution