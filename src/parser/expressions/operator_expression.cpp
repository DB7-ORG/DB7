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

void OperatorExpression::DeriveReturnValueType() {
  // NOT, IS [NOT] NULL and EXISTS are boolean; IS [NOT] NULL and EXISTS are
  // never NULL themselves
  switch (this->GetExpressionType()) {
  case ExpressionType::OPERATOR_ROW: return;
  case ExpressionType::OPERATOR_NOT: this->SetReturnValueType(SqlType(SqlTypeId::Boolean)); return;
  case ExpressionType::OPERATOR_IS_NULL:
  case ExpressionType::OPERATOR_IS_NOT_NULL:
  case ExpressionType::OPERATOR_EXISTS:
    this->SetReturnValueType(SqlType(SqlTypeId::Boolean));
    return;
  case ExpressionType::OPERATOR_CONCAT:
    this->SetReturnValueType(SqlType(SqlTypeId::Varchar));
    return;
  case ExpressionType::OPERATOR_NULL_IF: {
    // NULLIF(a, b) has a's type, and is NULL when a = b
    SqlType type = this->GetChild(0)->GetReturnValueType();
    this->SetReturnValueType(type);
    return;
  }
  case ExpressionType::OPERATOR_COALESCE: {
    // first argument's type (the binder casts the rest to it); NULL only if
    // every argument can be NULL
    const auto &children = this->GetChildren();
    SqlType type = children.front()->GetReturnValueType();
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
  DB7_ASSERT(IsNumeric(type.id), "Invalid operand type in Operator Expression.");

  this->SetReturnValueType(type);
}

void OperatorExpression::Accept(ManagedPointer<binder::SqlNodeVisitor> v) {
  v->Visit(ManagedPointer(this));
}

DEFINE_JSON_BODY_DECLARATIONS(OperatorExpression);

} // namespace db7::parser
