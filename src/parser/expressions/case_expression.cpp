#include "parser/expressions/case_expression.hpp"

namespace db7::parser {

CaseExpression::CaseExpression(const SqlType return_value_type,
                               std::vector<WhenClause> &&when_clauses,
                               std::unique_ptr<AbstractExpression> default_expr)
    : AbstractExpression(ExpressionType::OPERATOR_CASE_EXPR, return_value_type, {}) {
  for (auto &clause : when_clauses) {
    children_.push_back(std::move(clause.condition_));
    children_.push_back(std::move(clause.then_));
  }
  if (default_expr != nullptr) children_.push_back(std::move(default_expr));
}

std::unique_ptr<AbstractExpression> CaseExpression::Copy() const {
  std::vector<std::unique_ptr<AbstractExpression>> children;
  for (const auto &child : children_) children.push_back(child->Copy());
  return CopyWithChildren(std::move(children));
}

std::unique_ptr<AbstractExpression> CaseExpression::CopyWithChildren(
    std::vector<std::unique_ptr<AbstractExpression>> &&children) const {
  auto expr = std::make_unique<CaseExpression>();
  expr->SetExpressionType(ExpressionType::OPERATOR_CASE_EXPR);
  expr->children_ = std::move(children);
  expr->SetMutableStateForCopy(*this);
  return expr;
}

DEFINE_JSON_BODY_DECLARATIONS(CaseExpression);

void CaseExpression::Accept(ManagedPointer<binder::SqlNodeVisitor> v) {
  v->Visit(ManagedPointer(this));
}

} // namespace db7::parser
