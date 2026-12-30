#include "binder/binder_sherpa.hpp"
#include "binder/constant_conversion.hpp"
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

void BinderSherpa::ResolveParameter(const Parameter expr, const SqlType &type) {
  const auto value = GetValue(expr);
  if (value->GetReturnValueType().id == SqlTypeId::Unknown)
    ConstantConversion::Convert(value, type);
  BindParameter(expr);
}

} // namespace db7::binder
