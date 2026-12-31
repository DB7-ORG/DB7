#pragma once

#include "catalog/catalog_accessor.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "shared/managed_pointer.hpp"

#include <unordered_map>
#include <utility>
#include <vector>

namespace db7 {

namespace parser {
struct ColumnDefinition;
class ColumnValueExpression;
class SelectStatement;
} // namespace parser

namespace catalog {
class CatalogAccessor;
}

namespace binder {

struct NestedColumn {
  Identifier name; // like Postgres, e.g. count for count(*) without an alias
  SqlType type;
};

class BinderContext {
private:
  /**
   * Map table alias to its metadata
   */
  identifier_map_t<ManagedPointer<catalog::TableCatalogEntryBase>> regular_table_alias_map_;

  /**
   * Tracks the order in which tables were entered
   */
  std::vector<Identifier> from_order_;

  /**
   * Parts of from_order_ that can't be used at the moment, as [begin, end). See HideTables.
   */
  std::vector<std::pair<size_t, size_t>> hidden_tables_;

  /**
   * Map the table alias to maps which is from table alias to the value type
   */
  std::unordered_map<Identifier, std::vector<NestedColumn>> nested_table_alias_map_;

  /**
   * Map the table alias name to table AliasType
   */
  identifier_map_t<parser::AliasType> table_alias_name_to_type_map_;

  /**
   * Upper binder context of the current binder context
   */
  ManagedPointer<BinderContext> upper_context_;

  /**
   * depth of the current binder context
   */
  int depth_ = 0;

  /**
   * Columns of the query directly around this one that this query uses
   */
  std::vector<parser::OuterColumn> outer_columns_;

public:
  explicit BinderContext(ManagedPointer<BinderContext> upper_context)
      : upper_context_(upper_context) {
    if (upper_context != nullptr) depth_ = upper_context->depth_ + 1;
  }

  /**
   * Update the table alias map given a table reference (in the from clause)
   * @param accessor Pointer to the catalog accessor object
   * @param table_ref Pointer to the table ref object
   */
  // TODO binder should be added once i have catalog layer that manages multiple databases
  void AddRegularTable(const ManagedPointer<catalog::CatalogAccessor> catalog,
                       ManagedPointer<parser::TableRef> table_ref);

  /**
   * Update the table alias map given a table reference (in the from clause)
   * @param accessor Pointer to the catalog accessor object
   * @param namespace_name Name of the namespace
   * @param table_name Name of the table
   * @param table_alias Alias of the table
   */
  void AddRegularTable(const ManagedPointer<catalog::CatalogAccessor> catalog,
                       const Identifier &namespace_name, const Identifier &table_name,
                       const Identifier &table_alias);

  /**
   * Update the nested table alias map
   * @param table_alias Alias of the table
   * @param select_list List of select columns
   * @param col_aliases Aliases to assign to each column in select_list for the temp nested table
   * schema
   */
  void AddNestedTable(const Identifier &table_alias,
                      const std::vector<ManagedPointer<parser::AbstractExpression>> &select_list,
                      const std::vector<parser::AliasType> &col_aliases);

  /**
   * Adds a Common Table Expression table to the binder. Currently, this adds it to the nested table
   * aliases map.
   * @param table_name Name of the cte table
   * @param select_list List of selected columns that form the query to build the CTE
   * @param col_aliases Aliases for each column (this must be of the same size as the select_list
   * vector)
   */
  void AddCTETable(const Identifier &table_name,
                   const std::vector<ManagedPointer<parser::AbstractExpression>> &select_list,
                   const std::vector<parser::AliasType> &col_aliases);

  /**
   * Update the nested table alias map to create a copy of CTE table's entry for given alias.
   * @param cte_table_name CTE table name
   * @param table_alias Alias of the table
   */
  void AddCTETableAlias(const Identifier &cte_table_name, const Identifier &table_alias);

  /**
   * Add the new table by update the nested table alias map. This is called only in create table
   * statement. We insert the new table information to the nested table alias map because the
   * structure of the attribute matches the information we have about the new table; the name of the
   * attribute might confuse people.
   * @param new_table_name Name of the new table
   * @param new_columns List of column definations of the new table
   */
  void AddNewTable(const Identifier &new_table_name,
                   const std::vector<ManagedPointer<parser::ColumnDefinition>> &new_columns);

  /** @return number of tables in FROM so far */
  size_t GetTableCount() const { return from_order_.size(); }

  /**
   * Until ShowTables, using a column of these tables is an error. They stay in the context, so the
   * calls can be nested.
   * @param begin position of the first table in FROM
   * @param end position after the last one
   */
  void HideTables(size_t begin, size_t end) { hidden_tables_.emplace_back(begin, end); }

  /** Undo the last HideTables */
  void ShowTables() { hidden_tables_.pop_back(); }

  /**
   * Throws if a bound column belongs to a table that is hidden, here or in an outer query.
   */
  void CheckNotHidden(ManagedPointer<parser::ColumnValueExpression> expr);

  /**
   * Check if the current context has any table
   */
  bool HasTables() {
    return (!regular_table_alias_map_.empty() || !nested_table_alias_map_.empty());
  }

  /**
   * Check if the column name is in the schema
   * @param schema Schema object
   * @param col_name Name of the column
   * @return true if the column is in the schema, false otherwise
   */
  static bool ColumnInSchema(const ManagedPointer<catalog::TableCatalogEntryBase> entry,
                             const Identifier &col_name);

  /**
   * Construct the column position tuple given column name and the corresponding column value
   * expression. Note that this is just a helper function and it is independent of the context.
   * @param col_name Name of the column
   * @param table Table object
   * @param expr Column value expression
   */
  static void SetColumnPosTuple(const ManagedPointer<catalog::CatalogAccessor> catalog,
                                const Identifier &col_name,
                                ManagedPointer<catalog::TableCatalogEntryBase> table,
                                ManagedPointer<parser::ColumnValueExpression> expr);

  /**
   * Set the table_name for a column value expression to the name used in the select statement
   * @param expr Column value expression to modify
   * @param node Select statement
   */
  void SetTableName(ManagedPointer<parser::ColumnValueExpression> expr,
                    ManagedPointer<parser::SelectStatement> node);

  /**
   * Construct the column position tuple given only the column value expression and the context.
   * Also internally update the column value expression according to the values in the context
   * @param expr Column value expression
   * @return Returns true if the column is found in the alias maps of the current context; false
   * otherwise
   */
  bool SetColumnPosTuple(const ManagedPointer<catalog::CatalogAccessor> catalog,
                         ManagedPointer<parser::ColumnValueExpression> expr);

  /**
   * Set the upper context of the current context.
   * @param upper_context Pointer to the upper binder context
   */
  void SetUpperContext(ManagedPointer<BinderContext> upper_context) {
    upper_context_ = upper_context;
  }

  /**
   * Set the depth of the current context
   * @param depth Depth of the context
   */
  void SetDepth(int depth) { depth_ = depth; }

  /**
   * Get the depth of the current context
   * @return depth of the current binder context
   */
  int GetDepth() { return depth_; }

  /**
   * Check if alias is saved in this context
   * @param alias_name alias name to check for
   * @return true if alias_name is saved in this context, false otherwise
   */
  bool HasTableAlias(const Identifier &alias_name);

  /**
   * Retrieves the AliasType saved in this context corresponding to alias name
   * @pre Unless you are sure the alias exists at this level you should call HasTableAlias first
   * @param alias_name name of alias to retrieve
   * @return AliasType with name alias_name
   */
  parser::AliasType &GetTableAlias(const Identifier &alias_name);

  /**
   * Retrieve the alias saved in this context corresponding to alias_name, if none is found then
   * create a new alias using alias_name
   * @param alias_name name of the alias we are looking for
   * @return AliasType corresponding to alias_name
   */
  parser::AliasType GetOrCreateTableAlias(const Identifier &alias_name);

  /**
   * Get the pointer to the upper context of the current context
   * @return Pointer to the upper binder context
   */
  ManagedPointer<BinderContext> GetUpperContext() { return upper_context_; }

  /**
   * Check if the table alias can be found in the alias maps of the current context or the upper
   * contexts. This function internally updates the depth of the expression if the alias is
   * successfully found
   * @param alias Table alias
   * @param expr Column value expression
   * @param[out] tuple set to the table's catalog entry when the alias is found. Must be a
   * reference: a by-value ManagedPointer would only change the callee's copy.
   * @return Return true if the alias is found, false otherwise
   */
  bool GetRegularTableObj(const Identifier &alias,
                          ManagedPointer<parser::ColumnValueExpression> expr,
                          ManagedPointer<catalog::TableCatalogEntryBase> &tuple);

  /**
   * Check if the table, represented by the table alias, has the column indicated by the column
   * name. This function internally updates the information of the expression if the column is
   * successfully found
   * @param alias Table alias
   * @param col_name Name of the column
   * @param expr Column value expression
   * @return Return true if the column is found, false otherwise
   */
  bool CheckNestedTableColumn(const parser::AliasType &alias, const Identifier &col_name,
                              ManagedPointer<parser::ColumnValueExpression> expr);

  /**
   * Generate list of column value expression that covers all columns in the alias maps of the
   * current context
   * @param table_star Describes which table's column value expressions to generate
   * @param parse_result Result generated by the parser. A collection of statements and expressions
   * in the query.
   * @param exprs Pointer to the list of column value expression.
   * The generated column value expressions will be placed in this list.
   */
  void GenerateAllColumnExpressions(
      const ManagedPointer<catalog::CatalogAccessor> catalog,
      ManagedPointer<parser::TableStarExpression> table_star,
      ManagedPointer<parser::ParseResult> parse_result,
      ManagedPointer<std::vector<ManagedPointer<parser::AbstractExpression>>> exprs);

  /**
   * Return the binder context's metadata for the provided @p table_name.
   * @param table_name the name of the table to look up
   * @return pointer to the {database oid, table oid, schema} corresponding to @p table_name,
   * nullptr if not found
   */
  ManagedPointer<catalog::TableCatalogEntryBase> GetTableMapping(const Identifier &table_name);

  /**
   * Save mapping from alias name to AliasType in this context
   * @param alias_name alias name to save
   * @param alias_type AliasType to save
   */
  void AddTableAliasMapping(const Identifier &alias_name, const parser::AliasType &alias_type);

  /**
   * Starting at the current context, traverse up to higher level contexts until we find an
   * AliasType corresponding to alias_name. If we don't find one, then create a new AliasType using
   * alias_name.
   * @param alias_name name of alias to look for
   * @return AliasType corresponding to alias_name
   */
  parser::AliasType FindTableAlias(const Identifier &alias_name);

  /**
   * Record that this query uses a column. If it belongs to an outer query, it is saved in the query
   * directly inside its owner.
   */
  void AddOuterColumn(ManagedPointer<parser::ColumnValueExpression> column);

  /** @return columns of the query directly around this one that this query uses */
  const std::vector<parser::OuterColumn> &GetOuterColumns() const { return outer_columns_; }

private:
  static std::optional<size_t> FindNestedColumn(const std::vector<NestedColumn> &columns,
                                                const Identifier &name);
};
} // namespace binder
} // namespace db7