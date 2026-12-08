#pragma once

#include "execution/codegen/codegen.hpp"
#include "execution/codegen/operations/sql_ops.hpp"
#include "execution/codegen/values/sql_value.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "shared/macro_helper.hpp"

namespace db7::execution {

enum class Ctx { Value, Condition };

using parser::alias_oid_t;
struct ColumnBinding {
  alias_oid_t table_index;
  column_t column_index;
  bool operator==(const ColumnBinding &) const = default;
};

struct ColumnBindingHash {
  size_t operator()(const ColumnBinding &b) const {
    return HashUtil::CombineHashes(b.table_index, b.column_index);
  }
};

using ColumnsMap = std::unordered_map<ColumnBinding, SqlValue, ColumnBindingHash>;

class ExpressionCompiler {
private:
  Codegen &cg_;
  const ColumnsMap &values_;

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
      case PhysicalType::I32: return cb.Const<int32_t>(c.Peek<parser::Decimal32>());
      case PhysicalType::I64: return cb.Const<int64_t>(c.Peek<parser::Decimal64>());
      case PhysicalType::I128: return cb.Const<__int128>(c.Peek<parser::Decimal128>());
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
  ExpressionCompiler(Codegen &cg, const ColumnsMap &values) : cg_(cg), values_(values) {}

  SqlValue Compile(const parser::AbstractExpression &expr, Ctx ctx = Ctx::Value) {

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
    case ET::CONJUNCTION_OR:
      return ctx == Ctx::Condition ? CompileLogicalConditionsOnly(expr) : CompileLogical(expr);

    case ET::OPERATOR_NOT: return CompileNot(expr);

    case ET::OPERATOR_IS_NULL:
    case ET::OPERATOR_IS_NOT_NULL: return CompileNullCheck(expr);
    case ET::VALUE_CONSTANT: return CompileConstant(expr);
    case ET::COLUMN_VALUE: {
      const auto &col = static_cast<const parser::ColumnValueExpression &>(expr);
      const parser::AliasType &table = col.GetTableAlias();
      DB7_ASSERT(table.IsSerialNoValid(), "Must be valid serial number");
      auto it = values_.find(ColumnBinding{table.GetSerialNo(), col.GetColumnOid()});
      DB7_ASSERT(it != values_.end(), "Must be in the table for this expression");
      return it->second;
    }

    // --- add one at a time, as you get to them ----------------------------
    case ET::OPERATOR_CAST: return CompileCast(expr);
    case ET::OPERATOR_CONCAT:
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
    const auto left = Compile(*expr.GetChild(0));
    const auto right = Compile(*expr.GetChild(1));

    // Cast types beforehand
    const auto cleft = Operators::Cast(cg_, left, expr.GetReturnValueType());
    const auto cright = Operators::Cast(cg_, right, expr.GetReturnValueType());

    ArithOp op = MapAbstractTypeArith(expr.GetExpressionType());
    return Operators::Arith(cg_, op, cleft, cright, expr.GetReturnValueType());
  }

  SqlValue CompileNegate(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildren().size() == 1, "Should have 1 children");
    auto child = Compile(*expr.GetChild(0));
    return Operators::Negate(cg_, child);
  }

  SqlValue CompileLogical(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildrenSize() >= 2, "AND/OR needs at least 2 children");
    bool is_and = expr.GetExpressionType() == parser::ExpressionType::CONJUNCTION_AND;
    SqlValue acc = Compile(*expr.GetChild(0));
    for (size_t i = 1; i < expr.GetChildrenSize(); i++) {
      SqlValue rhs = Compile(*expr.GetChild(i));
      acc = is_and ? Operators::And(cg_, acc, rhs) : Operators::Or(cg_, acc, rhs);
    }
    return acc;
  }

  SqlValue CompileLogicalConditionsOnly(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildrenSize() >= 2, "AND/OR needs at least 2 children");
    bool is_and = expr.GetExpressionType() == parser::ExpressionType::CONJUNCTION_AND;
    SqlValue acc = Compile(*expr.GetChild(0));
    for (size_t i = 1; i < expr.GetChildrenSize(); i++) {
      SqlValue rhs = Compile(*expr.GetChild(i));
      acc = is_and ? Operators::AndCond(cg_, acc, rhs) : Operators::OrCond(cg_, acc, rhs);
    }
    return acc;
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

    // Cast types beforehand //TODO this is wrong
    const auto cleft = Operators::Cast(cg_, left, expr.GetReturnValueType());
    const auto cright = Operators::Cast(cg_, right, expr.GetReturnValueType());

    CmpOp op = MapAbstractTypeCmp(expr.GetExpressionType());
    return Operators::Compare(cg_, op, cleft, cright);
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
      return SqlValue(type, nullptr, Value<bool>(cb, true));
    }

    return SqlValue(type, ConstantPayload(c, type), std::nullopt);
  }

  SqlValue CompileCast(const parser::AbstractExpression &expr) {
    DB7_ASSERT(expr.GetChildrenSize() == 1, "Invalid cast parsing");
    SqlValue child = Compile(*expr.GetChild(0));
    return Operators::Cast(cg_, child, expr.GetReturnValueType());
  }
};
} // namespace db7::execution