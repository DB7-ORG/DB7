#include "binder/type_coercion.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/constant_conversion.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/parameter_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/expressions/type_cast_expression.hpp"
#include "parser/select_statement.hpp"
#include "shared/error/error_code.hpp"
#include "shared/error/exception.hpp"

#include <algorithm>
#include <fmt/format.h>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace db7::binder {
namespace {

using Expr = TypeCoercion::Expr;
using parser::ExpressionType;

bool IsConstant(const Expr e) { return e->GetExpressionType() == ExpressionType::VALUE_CONSTANT; }
bool IsParameter(const Expr e) { return e->GetExpressionType() == ExpressionType::VALUE_PARAMETER; }

// NULL, and an IN (SELECT ...), which is not a value of its own.
bool HasNoType(const Expr e) { return e->GetReturnValueType().id == SqlTypeId::Invalid; }

// '18' and a text $1
bool IsQuoted(const Expr e) {
  return (IsConstant(e) || IsParameter(e)) && e->GetReturnValueType().id == SqlTypeId::Varchar;
}

// NULL, '18' and a text $1 take the type of whatever they are used with.
bool IsUntyped(const Expr e) { return HasNoType(e) || IsQuoted(e); }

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

std::optional<SqlType> CommonComparisonType(const SqlType &l, const SqlType &r) {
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

SqlType CommonTypeOrThrow(const SqlType &l, const SqlType &r) {
  const auto common = CommonComparisonType(l, r);
  if (!common.has_value()) {
    throw BINDER_EXCEPTION(fmt::format("cannot combine {} with {}", SqlTypeName(l), SqlTypeName(r)),
                           ErrorCode::ERRCODE_DATATYPE_MISMATCH);
  }
  return *common;
}

void CheckComparable(const SqlType &l, const SqlType &r) {
  if (CommonComparisonType(l, r).has_value()) return;
  throw BINDER_EXCEPTION(fmt::format("cannot compare {} with {}", SqlTypeName(l), SqlTypeName(r)),
                         ErrorCode::ERRCODE_DATATYPE_MISMATCH);
}

void CheckColumnCount(const size_t expected, const size_t actual) {
  if (actual == expected) return;
  throw BINDER_EXCEPTION(actual > expected ? "subquery has too many columns"
                                           : "subquery has too few columns",
                         ErrorCode::ERRCODE_SYNTAX_ERROR);
}

/** Adds cast above the constant or parameter if its valid */
void ConvertInPlace(const Expr expr, const SqlType &type, BinderSherpa &sherpa) {
  if (IsConstant(expr)) {
    ConstantConversion::Convert(expr.CastManagedPointerTo<parser::ConstantValueExpression>(), type);
  } else if (IsParameter(expr)) {
    sherpa.ConvertParameter(expr.CastManagedPointerTo<parser::ParameterValueExpression>(), type);
  }
}

void WrapInCast(std::unique_ptr<parser::AbstractExpression> &expr, const SqlType &type) {
  std::vector<std::unique_ptr<parser::AbstractExpression>> children;
  children.push_back(std::move(expr));
  expr = std::make_unique<parser::TypeCastExpression>(type, std::move(children));
}

// The a and b of (a, b) IN (SELECT ...), or just the x of x IN (SELECT ...).
std::vector<Expr> GetFields(const Expr lhs) {
  if (lhs->GetExpressionType() == ExpressionType::OPERATOR_ROW) return lhs->GetChildren();
  return {lhs};
}

} // namespace

std::optional<SqlType> TypeCoercion::CommonType(const std::vector<Expr> &operands) {
  std::optional<SqlType> common;
  for (const auto &operand : operands) {
    if (IsUntyped(operand)) continue;
    const SqlType type = operand->GetReturnValueType();
    common = common.has_value() ? CommonTypeOrThrow(*common, type) : type;
  }
  if (common.has_value()) return common;

  // Nothing has a type: '1' = '2' compares text, and NULL = NULL has no type at all.
  if (std::any_of(operands.begin(), operands.end(), IsQuoted)) return SqlType(SqlTypeId::Varchar);
  return std::nullopt;
}

void TypeCoercion::Coerce(std::unique_ptr<parser::AbstractExpression> &operand,
                          const SqlType &target, BinderSherpa &sherpa) {
  const Expr expr(operand);
  if (IsConstant(expr) || IsUntyped(expr)) return ConvertInPlace(expr, target, sherpa);
  if (IsParameter(expr)) {
    sherpa.FixParameterType(expr.CastManagedPointerTo<parser::ParameterValueExpression>());
  }
  if (expr->GetReturnValueType() != target) WrapInCast(operand, target);
}

void TypeCoercion::CoerceInSubquery(const Expr lhs,
                                    const ManagedPointer<parser::SubqueryExpression> subquery,
                                    BinderSherpa &sherpa) {
  const auto fields = GetFields(lhs);
  const auto &columns = subquery->GetSubselect()->GetSelectColumns();
  CheckColumnCount(fields.size(), columns.size());

  for (size_t i = 0; i < fields.size(); i++) {
    if (HasNoType(columns[i])) continue; // SELECT $1 with a NULL parameter
    const SqlType type = columns[i]->GetReturnValueType();
    if (IsUntyped(fields[i])) ConvertInPlace(fields[i], type, sherpa);
    CheckComparable(fields[i]->GetReturnValueType(), type);
  }
}

void TypeCoercion::NullsToText(const std::vector<Expr> &operands) {
  for (const auto &operand : operands) {
    if (!IsConstant(operand)) continue;
    ConstantConversion::Convert(operand.CastManagedPointerTo<parser::ConstantValueExpression>(),
                                SqlType(SqlTypeId::Varchar));
  }
}

} // namespace db7::binder
