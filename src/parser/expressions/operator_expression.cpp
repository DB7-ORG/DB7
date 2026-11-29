#include "parser/expressions/operator_expression.hpp"

#include <algorithm>
#include <cassert>

namespace db7::parser {

std::unique_ptr<AbstractExpression> OperatorExpression::Copy() const {
  std::vector<std::unique_ptr<AbstractExpression>> children;
  for (const auto &child : GetChildren()) { children.emplace_back(child->Copy()); }
  return CopyWithChildren(std::move(children));
}

std::unique_ptr<AbstractExpression> OperatorExpression::CopyWithChildren(
    std::vector<std::unique_ptr<AbstractExpression>> &&children) const {
  auto expr = std::make_unique<OperatorExpression>(GetExpressionType(), GetReturnValueType(),
                                                   std::move(children));
  expr->SetMutableStateForCopy(*this);
  return expr;
}

// Rank of a numeric operand type: the wider type wins. Matches the order the
// old type_id enum relied on (signed < unsigned < DOUBLE), with DECIMAL just
// below DOUBLE. -1 for types arithmetic doesn't accept.
// TODO: the binder should own these rules (and insert casts); this only gives
// the parse tree a best-effort type.
static int NumericRank(SqlTypeId id) {
  switch (id) {
  case SqlTypeId::Boolean: return 0;
  case SqlTypeId::TinyInt: return 1;
  case SqlTypeId::SmallInt: return 2;
  case SqlTypeId::Integer: return 3;
  case SqlTypeId::BigInt: return 4;
  case SqlTypeId::UTinyInt: return 5;
  case SqlTypeId::USmallInt: return 6;
  case SqlTypeId::UInteger: return 7;
  case SqlTypeId::UBigInt: return 8;
  case SqlTypeId::Decimal: return 9;
  case SqlTypeId::Double: return 10;
  case SqlTypeId::Date:
  case SqlTypeId::Timestamp:
  case SqlTypeId::Varchar:
  case SqlTypeId::Varbinary:
  case SqlTypeId::Invalid: return -1;
  }
  return -1;
}

void OperatorExpression::DeriveReturnValueType() {
  // NOT, IS [NOT] NULL and EXISTS are boolean; IS [NOT] NULL and EXISTS are
  // never NULL themselves
  switch (this->GetExpressionType()) {
  case ExpressionType::OPERATOR_NOT: this->SetReturnValueType(SqlType(SqlTypeId::Boolean)); return;
  case ExpressionType::OPERATOR_IS_NULL:
  case ExpressionType::OPERATOR_IS_NOT_NULL:
  case ExpressionType::OPERATOR_EXISTS:
    this->SetReturnValueType(SqlType(SqlTypeId::Boolean, false));
    return;
  case ExpressionType::OPERATOR_NULL_IF: {
    // NULLIF(a, b) has a's type, and is NULL when a = b
    SqlType type = this->GetChild(0)->GetReturnValueType();
    type.nullable = true;
    this->SetReturnValueType(type);
    return;
  }
  case ExpressionType::OPERATOR_COALESCE: {
    // first argument's type (the binder casts the rest to it); NULL only if
    // every argument can be NULL
    const auto &children = this->GetChildren();
    SqlType type = children.front()->GetReturnValueType();
    type.nullable = std::all_of(children.begin(), children.end(),
                                [](const auto &c) { return c->GetReturnValueType().nullable; });
    this->SetReturnValueType(type);
    return;
  }
  default: break;
  }

  // arithmetic: the widest operand type
  const auto &children = this->GetChildren();
  const auto &max_type_child =
      std::max_element(children.begin(), children.end(), [](const auto &t1, const auto &t2) {
        return NumericRank(t1->GetReturnValueType().id) < NumericRank(t2->GetReturnValueType().id);
      });
  SqlType type = (*max_type_child)->GetReturnValueType();
  assert(NumericRank(type.id) >= 0 && "Invalid operand type in Operator Expression.");

  // NULL if any operand can be NULL
  type.nullable = std::any_of(children.begin(), children.end(),
                              [](const auto &c) { return c->GetReturnValueType().nullable; });
  this->SetReturnValueType(type);
}

void OperatorExpression::Accept(ManagedPointer<binder::SqlNodeVisitor> v) {
  v->Visit(ManagedPointer(this));
}

DEFINE_JSON_BODY_DECLARATIONS(OperatorExpression);

} // namespace db7::parser
