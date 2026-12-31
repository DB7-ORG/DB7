#pragma once

#include <memory>
#include <utility>
#include <vector>

#include "abstract_expression.hpp"
#include "parser/select_statement.hpp"

namespace db7::parser {

enum class SubqueryKind { Invalid, Scalar, In, Exists };

/**
 * SubqueryExpression represents an expression which contains a select statement
 * ("sub-select").
 */
class SubqueryExpression : public AbstractExpression {
private:
  /** Sub-select statement. */
  std::unique_ptr<SelectStatement> subselect_;
  SubqueryKind kind_;

public:
  /**
   * Instantiates a new SubqueryExpression with the given sub-select from the
   * parser.
   * @param subselect the sub-select
   */
  explicit SubqueryExpression(std::unique_ptr<parser::SelectStatement> subselect)
      : AbstractExpression(ExpressionType::ROW_SUBQUERY, SqlType(SqlTypeId::Invalid), {}),
        subselect_(std::move(subselect)), kind_(SubqueryKind::Invalid) {}

  /** Default constructor for JSON deserialization. */
  SubqueryExpression() = default;

  /**
   * Copies this SubqueryExpression
   * @returns copy of this
   */
  std::unique_ptr<AbstractExpression> Copy() const override;

  /**
   * Creates a copy of the current AbstractExpression with new children
   * implanted. The children should not be owned by any other
   * AbstractExpression.
   * @param children New children to be owned by the copy
   * @returns copy of this with new children
   */
  std::unique_ptr<AbstractExpression>
  CopyWithChildren(std::vector<std::unique_ptr<AbstractExpression>> &&children) const override {
    assert(children.empty() && "SubqueryExpression should have 0 children");
    (void)children;
    return Copy();
  }

  /** @return managed pointer to the sub-select */
  ManagedPointer<parser::SelectStatement> GetSubselect() { return ManagedPointer(subselect_); }

  SubqueryKind GetKind() const { return kind_; }

  void SetKind(SubqueryKind kind) { kind_ = kind; }

  void DeriveReturnValueType() override {
    // Only a scalar subquery is a value. IN and EXISTS subqueries have no type of their own.
    if (kind_ != SubqueryKind::Scalar) return;
    SetReturnValueType(GetSubselect()->GetSelectColumns()[0]->GetReturnValueType());
  }

  void Accept(ManagedPointer<binder::SqlNodeVisitor> v) override { v->Visit(ManagedPointer(this)); }

  /**
   * TODO(WAN): document the depths, ask Ling
   * @return Derived depth of the expression
   */
  int DeriveDepth() override;

  hash_t Hash() const override;

  bool EqualsIgnoringAlias(const AbstractExpression &rhs) const override {
    if (!AbstractExpression::EqualsIgnoringAlias(rhs)) return false;
    auto const &other = dynamic_cast<const SubqueryExpression &>(rhs);
    return *subselect_ == *(other.subselect_);
  }

  /** @return expression serialized to json */
  nlohmann::json ToJson() const override;

  /** @param j json to deserialize */
  std::vector<std::unique_ptr<AbstractExpression>> FromJson(const nlohmann::json &j) override;
};

DEFINE_JSON_HEADER_DECLARATIONS(SubqueryExpression);

} // namespace db7::parser
