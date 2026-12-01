#pragma once

#include "execution/codegen/codegen.hpp"
#include "execution/codegen/operations/sql_ops.hpp"
#include "execution/codegen/values/sql_value.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "shared/macro_helper.hpp"

namespace db7::execution {

class ColumnBindings {
public:
  virtual ~ColumnBindings() = default;

  // Asked first for every node. Return a value if this operator already
  // computed the expression (an aggregate result, a GROUP BY key).
  // std::nullopt means "compile it normally".
  virtual std::optional<SqlValue> Lookup(const parser::AbstractExpression &) {
    return std::nullopt;
  }

  virtual SqlValue LoadColumn(const parser::AbstractExpression &column_value) = 0;
};
class ExpressionCompiler {
private:
  Codegen &cg_;
  ColumnBindings &cols_; // the interface instead of void*

  ArithOp MapAbstractTypeArith(parser::ExpressionType type) {
    switch (type) {
    case parser::ExpressionType::OPERATOR_PLUS: return ArithOp::Add;
    case parser::ExpressionType::OPERATOR_MINUS: return ArithOp::Sub;
    case parser::ExpressionType::OPERATOR_MULTIPLY: return ArithOp::Mul;
    case parser::ExpressionType::OPERATOR_DIVIDE: return ArithOp::Div;
    case parser::ExpressionType::OPERATOR_MOD: return ArithOp::Mod;
    default: break;
    }
    DB7_UNREACHABLE();
  }

  CmpOp MapAbstractTypeCmp(parser::ExpressionType type) {
    using ET = parser::ExpressionType;
    switch (type) {
    case ET::COMPARE_EQUAL: return CmpOp::Eq;
    case ET::COMPARE_NOT_EQUAL: return CmpOp::Ne;
    case ET::COMPARE_LESS_THAN: return CmpOp::Lt;
    case ET::COMPARE_GREATER_THAN: return CmpOp::Gt;
    case ET::COMPARE_LESS_THAN_OR_EQUAL_TO: return CmpOp::Le;
    case ET::COMPARE_GREATER_THAN_OR_EQUAL_TO: return CmpOp::Ge;
    default: break;
    }
    DB7_UNREACHABLE();
  }

  IRValue ConstantPayload(const parser::ConstantValueExpression &c, const SqlType &type) const {
    CodeBuilder &cb = cg_.Builder();
    const PhysicalType phys = type.ToPhysical();

    if (type.id == SqlTypeId::Decimal) { // DecimalVal variant, not Integer
      switch (phys) {
      case PhysicalType::I32: return cb.Const(c.Peek<parser::Decimal32>());
      case PhysicalType::I64: return cb.Const(c.Peek<parser::Decimal64>());
      case PhysicalType::I128: return cb.Const(c.Peek<parser::Decimal128>());
      default: DB7_UNREACHABLE();
      }
    }

    switch (phys) {
    case PhysicalType::BOOL: return cb.Const(c.Peek<bool>());
    case PhysicalType::I8: return cb.Const(c.Peek<int8_t>());
    case PhysicalType::I16: return cb.Const(c.Peek<int16_t>());
    case PhysicalType::I32: return cb.Const(c.Peek<int32_t>());
    case PhysicalType::I64: return cb.Const(c.Peek<int64_t>());
    // no unsigned Peek<>; same bits, LLVM ints are signless
    case PhysicalType::U8: return cb.Const(static_cast<uint8_t>(c.Peek<int8_t>()));
    case PhysicalType::U16: return cb.Const(static_cast<uint16_t>(c.Peek<int16_t>()));
    case PhysicalType::U32: return cb.Const(static_cast<uint32_t>(c.Peek<int32_t>()));
    case PhysicalType::U64: return cb.Const(static_cast<uint64_t>(c.Peek<int64_t>()));
    case PhysicalType::F64: return cb.Const(c.Peek<double>());
    case PhysicalType::STRING: DB7_UNIMPLEMENTED();
    case PhysicalType::I128:
    case PhysicalType::INVALID: break;
    }
    DB7_UNREACHABLE();
  }

public:
  ExpressionCompiler(Codegen &cg, ColumnBindings &cols) : cg_(cg), cols_(cols) {}

  SqlValue Compile(const parser::AbstractExpression &expr) {
    if (auto v = cols_.Lookup(expr)) return *v;

    using ET = parser::ExpressionType;
    switch (expr.GetExpressionType()) {
    // --- compiled here ---------------------------------------------------
    case ET::OPERATOR_PLUS:
    case ET::OPERATOR_MINUS:
    case ET::OPERATOR_MULTIPLY:
    case ET::OPERATOR_DIVIDE:
    case ET::OPERATOR_MOD: return CompileArithmetic(expr);
    case ET::OPERATOR_UNARY_MINUS: return CompileNegate(expr);
    case ET::COMPARE_EQUAL:
    case ET::COMPARE_NOT_EQUAL:
    case ET::COMPARE_LESS_THAN:
    case ET::COMPARE_GREATER_THAN:
    case ET::COMPARE_LESS_THAN_OR_EQUAL_TO:
    case ET::COMPARE_GREATER_THAN_OR_EQUAL_TO: return CompileComparison(expr);

    case ET::CONJUNCTION_AND:
    case ET::CONJUNCTION_OR: return CompileLogical(expr); // short-circuit + 3-valued logic

    case ET::OPERATOR_NOT: return CompileNot(expr);

    case ET::OPERATOR_IS_NULL:
    case ET::OPERATOR_IS_NOT_NULL: return CompileNullCheck(expr);
    case ET::VALUE_CONSTANT: return CompileConstant(expr);
    case ET::COLUMN_VALUE: return cols_.LoadColumn(expr);

    // --- add one at a time, as you get to them ----------------------------
    case ET::OPERATOR_CONCAT:
    case ET::OPERATOR_CAST:
    case ET::COMPARE_LIKE:
    case ET::COMPARE_NOT_LIKE:
    case ET::COMPARE_IN:
    case ET::COMPARE_IS_DISTINCT_FROM:
    case ET::VALUE_NULL:
    case ET::VALUE_PARAMETER:
    case ET::FUNCTION:
    case ET::OPERATOR_CASE_EXPR:
    case ET::OPERATOR_NULL_IF:
    case ET::OPERATOR_COALESCE:
      break; // TODO: "not implemented yet" error

    // --- the operator must have answered these through Lookup ------------
    case ET::AGGREGATE_COUNT:
    case ET::AGGREGATE_SUM:
    case ET::AGGREGATE_MIN:
    case ET::AGGREGATE_MAX:
    case ET::AGGREGATE_AVG:
    case ET::AGGREGATE_TOP_K:
    case ET::AGGREGATE_HISTOGRAM:
    case ET::OPERATOR_EXISTS:
    case ET::ROW_SUBQUERY:
      break; // error: aggregate/subquery in a place no operator provides it

    // --- must not survive binding ----------------------------------------
    case ET::STAR:
    case ET::TABLE_STAR:
    case ET::PLACEHOLDER:
    case ET::COLUMN_REF:
    case ET::FUNCTION_REF:
    case ET::TABLE_REF:
    case ET::VALUE_DEFAULT:
      break; // error: unbound expression reached codegen

    // --- not used --------------------------------------------------------
    case ET::INVALID:
    case ET::VALUE_TUPLE:
    case ET::VALUE_TUPLE_ADDRESS:
    case ET::VALUE_VECTOR:
    case ET::VALUE_SCALAR:
    case ET::HASH_RANGE:
    case ET::NUM_ENUM_ENTRIES: break;
    }
    DB7_UNREACHABLE();
  }

  SqlValue CompileArithmetic(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildren().size() == 2, "Should have 2 children");
    auto left = Compile(*expr.GetChild(0));
    auto right = Compile(*expr.GetChild(1));
    ArithOp op = MapAbstractTypeArith(expr.GetExpressionType());
    return Operators::Arith(cg_, op, left, right, expr.GetReturnValueType());
  }

  SqlValue CompileNegate(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildren().size() == 1, "Should have 1 children");
    auto child = Compile(*expr.GetChild(0));
    return Operators::Negate(cg_, child);
  }

  SqlValue CompileLogical(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildren().size() == 2, "Should have 2 children");
    auto left = Compile(*expr.GetChild(0));
    auto right = Compile(*expr.GetChild(1));
    switch (expr.GetExpressionType()) {
    case parser::ExpressionType::CONJUNCTION_AND: return Operators::And(cg_, left, right);
    case parser::ExpressionType::CONJUNCTION_OR: return Operators::Or(cg_, left, right);
    default: break;
    }
    DB7_UNREACHABLE();
  }

  SqlValue CompileNot(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildren().size() == 1, "Should have 1 child");
    auto child = Compile(*expr.GetChild(0));
    return Operators::Not(cg_, child);
  }

  SqlValue CompileComparison(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildren().size() == 2, "Should have 2 children");
    auto left = Compile(*expr.GetChild(0));
    auto right = Compile(*expr.GetChild(1));
    CmpOp op = MapAbstractTypeCmp(expr.GetExpressionType());
    return Operators::Compare(cg_, op, left, right);
  }

  SqlValue CompileNullCheck(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildren().size() == 1, "Should have 1 child");
    auto child = Compile(*expr.GetChild(0));
    auto val = Operators::IsNull(cg_, child);
    if (expr.GetExpressionType() == parser::ExpressionType::OPERATOR_IS_NOT_NULL)
      val = Operators::Not(cg_, val);
    return val;
  }

  SqlValue CompileConstant(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildrenSize() == 0, "constant has no children");
    const auto &c = static_cast<const parser::ConstantValueExpression &>(expr);
    const SqlType type = c.GetReturnValueType();
    CodeBuilder &cb = cg_.Builder();

    if (c.IsNull()) {
      DB7_ASSERT(type.id != SqlTypeId::Invalid, "untyped NULL reached codegen");
      return SqlValue(type, cb.Zero(PayloadType(type)), Value<bool>(cb, true));
    }

    return SqlValue(type, ConstantPayload(c, type), std::nullopt);
  }
};
} // namespace db7::execution