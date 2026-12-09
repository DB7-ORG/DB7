#pragma once

#include "parser/expressions/abstract_expression.hpp"
#include "parser/parse_result.hpp"
#include "shared/error/error_code.hpp"
#include "shared/error/exception.hpp"

#include <unordered_set>

namespace db7::binder {
class BinderSherpa {
private:
  const ManagedPointer<parser::ParseResult> parse_result_ = nullptr;
  const ManagedPointer<std::vector<parser::ConstantValueExpression>> parameters_ = nullptr;
  const ManagedPointer<std::vector<SqlType>> desired_parameter_types_ = nullptr;
  std::unordered_map<uintptr_t, SqlType> desired_expr_types_;
  std::unordered_set<std::string> cte_table_names_; // reserved names for cte tables
  parser::alias_oid_t unique_table_alias_serial_num_;

public:
  explicit BinderSherpa(
      const ManagedPointer<parser::ParseResult> parse_result,
      const ManagedPointer<std::vector<parser::ConstantValueExpression>> parameters,
      const ManagedPointer<std::vector<SqlType>> desired_parameter_types)
      : parse_result_(parse_result), parameters_(parameters),
        desired_parameter_types_(desired_parameter_types), unique_table_alias_serial_num_(1) {
    DB7_ASSERT(parse_result != nullptr,
               "We shouldn't be trying to bind something without a ParseResult.");
    DB7_ASSERT((parameters == nullptr && desired_parameter_types == nullptr) ||
                   (parameters != nullptr && desired_parameter_types != nullptr),
               "Either need both the parameters vector and desired types vector, or neither.");
  }

  ManagedPointer<parser::ParseResult> GetParseResult() const { return parse_result_; }

  ManagedPointer<std::vector<parser::ConstantValueExpression>> GetParameters() const {
    return parameters_;
  }

  /**
   * @param expr The expression whose type constraints we want to look up.
   * @return The previously recorded type constraints, or the expression's current return value type
   * if none exist.
   */
  SqlType GetDesiredType(const ManagedPointer<parser::AbstractExpression> expr) const {
    const auto it = desired_expr_types_.find(reinterpret_cast<uintptr_t>(expr.Get()));
    if (it != desired_expr_types_.end()) return it->second;
    return expr->GetReturnValueType();
  }

  /**
   * Set the desired type of expr. The sherpa does not do anything except take note of the request.
   * @param expr The expression whose type we want to constrain.
   * @param type The desired type.
   */
  void SetDesiredType(const ManagedPointer<parser::AbstractExpression> expr, const SqlType type) {
    desired_expr_types_[reinterpret_cast<uintptr_t>(expr.Get())] = type;
  }

  /**
   * Stash the desired parameter type for fast-path binding
   * @param parameter_index offset of the parameter in the statement
   * @param type desired type to cast to on future bindings
   */
  void SetDesiredParameterType(const uint32_t parameter_index, const SqlType type) {
    (*desired_parameter_types_)[parameter_index] = type;
  }

  /**
   * Convenience function. Common case of wanting the left and right children to have compatible
   * types, where one child currently has the correct type and the other child's type must be
   * derived from the correct child.
   *
   * @param left left child of an expression
   * @param right right child of an expression
   */
  void SetDesiredTypePair(ManagedPointer<parser::AbstractExpression> left,
                          ManagedPointer<parser::AbstractExpression> right);

  /**
   * Convenience function. Check that the desired type of the child expression matches previously
   * specified constraints. Throws a BINDER_EXCEPTION if a type constraint fails.
   *
   * @param expr The expression to be checked. If no type constraint was imposed before, then the
   * check will pass.
   */
  void CheckDesiredType(ManagedPointer<parser::AbstractExpression> expr) const;

  /**
   * Adds a CTE table name to the list of table names.
   * @param cte_table_name The name of the CTE table to add
   */
  void AddCTETableName(const std::string &cte_table_name) {
    cte_table_names_.insert(cte_table_name);
  }

  /**
   * Gets the set of available CTE table names.
   * @return Set of available CTE table names
   */
  const std::unordered_set<std::string> &GetCTETableNames() const { return cte_table_names_; }

  /**
   * Determine if the given CTE table name is known to the binder sherpa.
   * @param cte_table_name The name of the CTE tabke
   * @return `true` if the CTE identified by `cte_name` is present, `false` otherwise
   */
  bool HasCTETableName(const std::string &cte_table_name) const {
    return cte_table_names_.count(cte_table_name) > 0;
  }

  /**
   * Get a unique table serial number for this query. This will help ensure that all table aliases
   * are unique.
   * @return unique serial number
   */
  parser::alias_oid_t GetUniqueTableAliasSerialNumber() {
    auto unique_serial_number = unique_table_alias_serial_num_++;
    if (unique_serial_number == 0) {
      throw BINDER_EXCEPTION("Too many table references for the binder to handle",
                             shared::ErrorCode::ERRCODE_STATEMENT_TOO_COMPLEX);
    }
    return unique_serial_number;
  }
};
} // namespace db7::binder