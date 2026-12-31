#pragma once

#include <memory>
#include <utility>
#include <vector>

#include "abstract_expression.hpp"
#include "shared/types/sql_type_defs.hpp"

namespace db7::parser {

/**
 * CASE WHEN condition THEN result ... ELSE default END
 *
 * The children are: condition, result, condition, result, ..., default (only if there is an ELSE).
 */
class CaseExpression : public AbstractExpression {
public:
  struct WhenClause {
    std::unique_ptr<AbstractExpression> condition_;
    std::unique_ptr<AbstractExpression> then_;
  };

  /**
   * @param return_value_type return value of the case expression
   * @param when_clauses list of WhenClauses
   * @param default_expr the ELSE expression, or nullptr
   */
  CaseExpression(SqlType return_value_type, std::vector<WhenClause> &&when_clauses,
                 std::unique_ptr<AbstractExpression> default_expr);

  /** Default constructor for deserialization. */
  CaseExpression() = default;

  std::unique_ptr<AbstractExpression> Copy() const override;

  std::unique_ptr<AbstractExpression>
  CopyWithChildren(std::vector<std::unique_ptr<AbstractExpression>> &&children) const override;

  /** @return the number of WHEN clauses */
  size_t GetWhenClauseSize() const { return children_.size() / 2; }

  /** @return the WHEN condition at that index */
  ManagedPointer<AbstractExpression> GetWhenClauseCondition(size_t index) const {
    return GetChild(2 * index);
  }

  /** @return the THEN expression at that index */
  ManagedPointer<AbstractExpression> GetWhenClauseResult(size_t index) const {
    return GetChild(2 * index + 1);
  }

  /** @return the ELSE expression, or nullptr */
  ManagedPointer<AbstractExpression> GetDefaultClause() const {
    return HasDefaultClause() ? GetChild(children_.size() - 1) : nullptr;
  }

  /** @return the THEN expression at that index, so that the binder can put a cast around it */
  std::unique_ptr<AbstractExpression> &MutableWhenClauseResult(size_t index) {
    return children_[2 * index + 1];
  }

  /** @return the ELSE expression, so that the binder can put a cast around it */
  std::unique_ptr<AbstractExpression> &MutableDefaultClause() {
    DB7_ASSERT(HasDefaultClause(), "There is no ELSE.");
    return children_.back();
  }

  void Accept(ManagedPointer<binder::SqlNodeVisitor> v) override;

private:
  /** WHEN and THEN come in pairs, so an odd child is the ELSE */
  bool HasDefaultClause() const { return children_.size() % 2 == 1; }
};

DEFINE_JSON_HEADER_DECLARATIONS(CaseExpression);
} // namespace db7::parser
