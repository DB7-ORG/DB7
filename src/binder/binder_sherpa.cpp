#include "binder/binder_sherpa.hpp"
#include "binder/constant_conversion.hpp"
#include "binder/type_coercion.hpp"
#include "parser/expressions/parameter_value_expression.hpp"

#include <fmt/format.h>

namespace db7::binder {

ManagedPointer<parser::ConstantValueExpression> BinderSherpa::GetValue(const Parameter expr) const {
  if (parameters_ == nullptr || expr->GetValueIdx() >= parameters_->size()) {
    throw BINDER_EXCEPTION(fmt::format("there is no parameter ${}", expr->GetValueIdx() + 1),
                           ErrorCode::ERRCODE_SYNTAX_ERROR);
  }
  return ManagedPointer(&(*parameters_)[expr->GetValueIdx()]);
}

void BinderSherpa::BindParameter(const Parameter expr) {
  const SqlType type = GetValue(expr)->GetReturnValueType();
  expr->SetReturnValueType(type);
  (*desired_parameter_types_)[expr->GetValueIdx()] = type;
}

void BinderSherpa::ConvertParameter(const Parameter expr, const SqlType &type) {
  const auto value = GetValue(expr);
  const SqlType current = value->GetReturnValueType();
  if (IsParameterTypeFixed(expr) && !SqlType::SameType(current, type)) {
    throw BINDER_EXCEPTION(fmt::format("parameter ${} is used both as {} and as {}",
                                       expr->GetValueIdx() + 1, SqlTypeName(current),
                                       SqlTypeName(type)),
                           ErrorCode::ERRCODE_AMBIGUOUS_PARAMETER);
  }
  ConstantConversion::Convert(value, type);
  FixParameterType(expr);
  BindParameter(expr);
}

void BinderSherpa::FixParameterType(const Parameter expr) {
  fixed_parameters_.insert(expr->GetValueIdx());
}

bool BinderSherpa::IsParameterTypeFixed(const Parameter expr) const {
  return fixed_parameters_.count(expr->GetValueIdx()) > 0;
}

} // namespace db7::binder
