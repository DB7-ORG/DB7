#pragma once

#include "execution/codegen/codegen.hpp"
#include "execution/codegen/values/sql_value.hpp"
#include "parser/expressions/abstract_expression.hpp"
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
  Codegen &cg_;
  ColumnBindings &cols_; // the interface instead of void*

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
};
} // namespace db7::execution