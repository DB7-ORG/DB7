#include "binder/binder_sherpa.hpp"

namespace db7::binder {
void BinderSherpa::SetDesiredTypePair(const ManagedPointer<parser::AbstractExpression> left,
                                      const ManagedPointer<parser::AbstractExpression> right) {
  SqlType left_type = SqlType();
  SqlType right_type = SqlType();
  bool has_constraints = false;

  // Check if the left type has been constrained.
  auto it = desired_expr_types_.find(reinterpret_cast<uintptr_t>(left.Get()));
  if (it != desired_expr_types_.end()) {
    left_type = it->second;
    has_constraints = true;
  }

  // Check if the right type has been constrained.
  it = desired_expr_types_.find(reinterpret_cast<uintptr_t>(right.Get()));
  if (it != desired_expr_types_.end()) {
    right_type = it->second;
    has_constraints = true;
  }

  // If neither the left nor the right type has been constrained, operate off the return value type.
  if (!has_constraints) {
    left_type = left->GetReturnValueType();
    right_type = right->GetReturnValueType();
  }

  // If the types are mismatched, try to convert types accordingly.
  if (left_type != right_type) {
    /*
     * The way we use libpg_query has the following quirks.
     * - NULL comes in with SqlType::Invalid.
     * - Dates and timestamps can potentially come in as VARCHAR.
     * - All small-enough integers come in as INTEGER.
     *   Too-big integers will come in as BIGINT.
     */

    auto is_left_maybe_null = left_type.GetTypeId() == SqlTypeId::Invalid;
    auto is_left_varchar = left_type.GetTypeId() == SqlTypeId::Varchar;
    auto is_left_integer = left_type.GetTypeId() == SqlTypeId::Integer;

    if (right_type != SqlTypeId::Invalid &&
        (is_left_maybe_null || is_left_varchar || is_left_integer)) {
      SetDesiredType(left, right_type);
    }

    auto is_right_maybe_null = right_type == SqlTypeId::Invalid;
    auto is_right_varchar = right_type == SqlTypeId::Varchar;
    auto is_right_integer = right_type == SqlTypeId::Integer;

    if (left_type != SqlTypeId::Invalid &&
        (is_right_maybe_null || is_right_varchar || is_right_integer)) {
      SetDesiredType(right, left_type);
    }
  }
}

void BinderSherpa::CheckDesiredType(const ManagedPointer<parser::AbstractExpression> expr) const {
  const auto it = desired_expr_types_.find(reinterpret_cast<uintptr_t>(expr.Get()));
  if (it != desired_expr_types_.end() && it->second != expr->GetReturnValueType()) {
    // There was a constraint and the expression did not satisfy it. Blow up.
    throw BINDER_EXCEPTION(
        fmt::format("BinderSherpa expected expr to have a different type. Expected: {}, Expression "
                    "type: {}",
                    SqlTypeToString(it->second), SqlTypeToString(expr->GetReturnValueType())),
        shared::ErrorCode::ERRCODE_SYNTAX_ERROR);
  }
}
} // namespace db7::binder