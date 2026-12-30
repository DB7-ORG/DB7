#include "binder/type_coercion.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/constant_conversion.hpp"
#include "parser/expressions/comparison_expression.hpp"
#include "parser/expressions/parameter_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/expressions/type_cast_expression.hpp"
#include "parser/select_statement.hpp"
#include "shared/error/error_code.hpp"
#include "shared/error/exception.hpp"

#include <algorithm>
#include <fmt/format.h>
#include <utility>

namespace db7::binder {
namespace {

using Expr = TypeCoercion::Expr;
using parser::ExpressionType;

// NULL, and an IN (SELECT ...), which is not a value of its own.
bool HasNoType(const Expr expr) { return expr->GetReturnValueType().id == SqlTypeId::Invalid; }

// '18' and a text parameter have no fixed type yet: they take the type of the other operands.
bool IsQuoted(const Expr expr) {
  return expr->GetReturnValueType().id == SqlTypeId::Varchar &&
         (expr->GetExpressionType() == ExpressionType::VALUE_CONSTANT ||
          expr->GetExpressionType() == ExpressionType::VALUE_PARAMETER);
}

bool NeedsConversion(const SqlType &from, const SqlType &to) {
  if (from.id != to.id) return true;
  return to.id == SqlTypeId::Decimal && (from.precision != to.precision || from.scale != to.scale);
}

constexpr int kMaxDecimalPrecision = 18;

// Decimal digits needed to the left of the point.
int IntegerDigits(const SqlType &t) {
  switch (t.id) {
  case SqlTypeId::TinyInt: return 3;
  case SqlTypeId::SmallInt: return 5;
  case SqlTypeId::Integer: return 10;
  case SqlTypeId::BigInt: return 19;
  case SqlTypeId::Decimal: return t.precision - t.scale;
  default: return 0;
  }
}

// Smallest DECIMAL(p, s) that holds every value of both l and r.
SqlType CommonDecimal(const SqlType &l, const SqlType &r) {
  const int scale =
      std::max(l.id == SqlTypeId::Decimal ? l.scale : 0, r.id == SqlTypeId::Decimal ? r.scale : 0);
  const int precision = std::max(IntegerDigits(l), IntegerDigits(r)) + scale;
  if (precision > kMaxDecimalPrecision) {
    throw BINDER_EXCEPTION(
        fmt::format(
            "comparing {} with {} needs DECIMAL({}, {}); precision above {} is not supported yet",
            SqlTypeName(l), SqlTypeName(r), precision, scale, kMaxDecimalPrecision),
        ErrorCode::ERRCODE_FEATURE_NOT_SUPPORTED);
  }
  SqlType t(SqlTypeId::Decimal);
  t.precision = precision;
  t.scale = scale;
  return t;
}

} // namespace

std::optional<SqlType> TypeCoercion::CommonComparisonType(const SqlType &l, const SqlType &r) {
  if (l.id == SqlTypeId::Invalid || r.id == SqlTypeId::Invalid) return std::nullopt;

  if (l.id == r.id) {
    // Two decimals compare as scaled integers, so precision and scale must match too.
    if (l.id == SqlTypeId::Decimal && (l.precision != r.precision || l.scale != r.scale)) {
      return CommonDecimal(l, r);
    }
    return l;
  }

  if (IsNumeric(l.id) && IsNumeric(r.id)) {
    if (l.id == SqlTypeId::Double || r.id == SqlTypeId::Double) return SqlType(SqlTypeId::Double);
    if (l.id == SqlTypeId::Decimal || r.id == SqlTypeId::Decimal) return CommonDecimal(l, r);
    return SqlType(NumericRank(l.id) > NumericRank(r.id) ? l.id : r.id);
  }

  const auto is_datetime = [](SqlTypeId id) {
    return id == SqlTypeId::Date || id == SqlTypeId::Timestamp;
  };
  if (is_datetime(l.id) && is_datetime(r.id)) return SqlType(SqlTypeId::Timestamp);

  return std::nullopt; // e.g. Integer vs Varchar, Boolean vs Integer
}

std::optional<SqlType> TypeCoercion::CommonType(const std::vector<Expr> &operands) {
  std::optional<SqlType> common;
  bool has_quoted = false;
  for (const auto &operand : operands) {
    if (HasNoType(operand)) continue;
    if (IsQuoted(operand)) {
      has_quoted = true;
      continue;
    }
    const SqlType type = operand->GetReturnValueType();
    if (!common.has_value()) {
      common = type;
      continue;
    }
    const auto next = TypeCoercion::CommonComparisonType(*common, type);
    if (!next.has_value()) {
      throw BINDER_EXCEPTION(
          fmt::format("cannot combine {} with {}", SqlTypeName(*common), SqlTypeName(type)),
          ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    common = next;
  }
  if (!common.has_value() && has_quoted) return SqlType(SqlTypeId::Varchar);
  return common;
}

std::unique_ptr<parser::AbstractExpression>
TypeCoercion::Coerce(const Expr operand, const SqlType &target, BinderSherpa &sherpa) {
  switch (operand->GetExpressionType()) {
  case ExpressionType::ROW_SUBQUERY: return nullptr; // a cast would copy the whole subquery
  case ExpressionType::VALUE_CONSTANT:
    ConstantConversion::Convert(operand.CastManagedPointerTo<parser::ConstantValueExpression>(),
                                target);
    return nullptr;
  case ExpressionType::VALUE_PARAMETER: {
    const auto parameter = operand.CastManagedPointerTo<parser::ParameterValueExpression>();
    if (HasNoType(operand) || IsQuoted(operand)) {
      sherpa.ConvertParameter(parameter, target);
      return nullptr;
    }
    sherpa.FixParameterType(parameter);
    break;
  }
  default: break;
  }

  if (HasNoType(operand)) return nullptr; // no type known: nothing to convert from
  if (!NeedsConversion(operand->GetReturnValueType(), target)) return nullptr;

  std::vector<std::unique_ptr<parser::AbstractExpression>> children;
  children.push_back(operand->Copy());
  return std::make_unique<parser::TypeCastExpression>(target, std::move(children));
}

void TypeCoercion::CoerceToBoolean(const Expr expr, const char *where, BinderSherpa &sherpa) {
  if (HasNoType(expr) || IsQuoted(expr)) Coerce(expr, SqlType(SqlTypeId::Boolean), sherpa);

  if (expr->GetReturnValueType().id != SqlTypeId::Boolean) {
    throw BINDER_EXCEPTION(fmt::format("argument of {} must be type boolean", where),
                           ErrorCode::ERRCODE_DATATYPE_MISMATCH);
  }
}

void TypeCoercion::NullsToText(const std::vector<Expr> &operands) {
  for (const auto &operand : operands) {
    if (operand->GetExpressionType() != ExpressionType::VALUE_CONSTANT) continue;
    ConstantConversion::Convert(operand.CastManagedPointerTo<parser::ConstantValueExpression>(),
                                SqlType(SqlTypeId::Varchar));
  }
}

void TypeCoercion::CheckInSubqueryTypes(const ManagedPointer<parser::ComparisonExpression> expr) {
  const auto lhs = expr->GetChild(0);
  const auto select =
      expr->GetChild(1).CastManagedPointerTo<parser::SubqueryExpression>()->GetSubselect();
  const auto &columns = select->GetSelectColumns();

  const bool is_row = lhs->GetExpressionType() == ExpressionType::OPERATOR_ROW;
  const size_t left = is_row ? lhs->GetChildrenSize() : 1;
  if (left != columns.size()) {
    throw BINDER_EXCEPTION(columns.size() > left ? "subquery has too many columns"
                                                 : "subquery has too few columns",
                           ErrorCode::ERRCODE_SYNTAX_ERROR);
  }

  for (size_t i = 0; i < left; i++) {
    const Expr field = is_row ? lhs->GetChild(i) : lhs;
    if (HasNoType(field) || HasNoType(columns[i])) continue; // untyped NULL
    const SqlType l = field->GetReturnValueType();
    const SqlType r = columns[i]->GetReturnValueType();
    if (!TypeCoercion::CommonComparisonType(l, r).has_value()) {
      throw BINDER_EXCEPTION(
          fmt::format("cannot compare {} with {}", SqlTypeName(l), SqlTypeName(r)),
          ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
  }
}

} // namespace db7::binder
