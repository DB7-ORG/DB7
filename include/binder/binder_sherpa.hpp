#pragma once

#include "parser/expressions/constant_value_expression.hpp"
#include "parser/parse_result.hpp"
#include "shared/error/error_code.hpp"
#include "shared/error/exception.hpp"
#include "shared/managed_pointer.hpp"
#include "shared/types/sql_type_defs.hpp"

#include <vector>

namespace db7::parser {
class ParameterValueExpression;
}

namespace db7::binder {

/** What the binder knows about the whole statement, as opposed to one query in it. */
class BinderSherpa {
private:
  using Parameter = ManagedPointer<parser::ParameterValueExpression>;

  const ManagedPointer<parser::ParseResult> parse_result_ = nullptr;
  const ManagedPointer<std::vector<parser::ConstantValueExpression>> parameters_ = nullptr;
  const ManagedPointer<std::vector<SqlType>> desired_parameter_types_ = nullptr;
  std::vector<ManagedPointer<parser::AbstractExpression>> unknowns_; // see RememberUnknown
  identifier_set_t cte_table_names_; // reserved names for cte tables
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

  /**
   * Gives the expression the current type of its parameter, and stores that type for the fast path.
   * Throws if there is no such parameter.
   */
  void BindParameter(Parameter expr);

  /**
   * Gives a parameter a type and converts its value, if it has no type yet. A query can use $1 many
   * times, but it has only one value: the first use that needs a type decides.
   */
  void ResolveParameter(Parameter expr, const SqlType &type);

  /**
   * Remembers a constant or parameter if its type is Unknown. If nothing it's used with gives it a
   * type, like in '5' IS NULL, it becomes text at the end.
   */
  void RememberUnknown(ManagedPointer<parser::AbstractExpression> expr) {
    if (expr->GetReturnValueType().id == SqlTypeId::Unknown) unknowns_.push_back(expr);
  }

  /** @return everything that RememberUnknown kept. Most of them have a type by now. */
  const std::vector<ManagedPointer<parser::AbstractExpression>> &GetUnknowns() const {
    return unknowns_;
  }

  /**
   * Adds a CTE table name to the list of table names.
   * @param cte_table_name The name of the CTE table to add
   */
  void AddCTETableName(const Identifier &cte_table_name) {
    cte_table_names_.insert(cte_table_name);
  }

  /**
   * Gets the set of available CTE table names.
   * @return Set of available CTE table names
   */
  const identifier_set_t &GetCTETableNames() const { return cte_table_names_; }

  /**
   * Determine if the given CTE table name is known to the binder sherpa.
   * @param cte_table_name The name of the CTE tabke
   * @return `true` if the CTE identified by `cte_name` is present, `false` otherwise
   */
  bool HasCTETableName(const Identifier &cte_table_name) const {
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
                             ErrorCode::ERRCODE_STATEMENT_TOO_COMPLEX);
    }
    return unique_serial_number;
  }

private:
  ManagedPointer<parser::ConstantValueExpression> GetValue(Parameter expr) const;
};
} // namespace db7::binder
