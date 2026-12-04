#pragma once

#include "catalog/entries/table_catalog_entry.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "shared/managed_pointer.hpp"

#include <unordered_map>

namespace db7 {

namespace catalog {
class DatabaseCatalog;
}

namespace binder {

class BinderContext {
private:
  /**
   * Map table alias to its metadata
   */
  std::unordered_map<std::string, const ManagedPointer<catalog::TableCatalogEntry>>
      regular_table_alias_map_;

  /**
   * Tracks the order in which table alias's were entered
   */
  std::vector<std::string> regular_table_alias_list_;

  /**
   * Map the table alias to maps which is from table alias to the value type
   */
  std::unordered_map<std::string, std::unordered_map<parser::AliasType, SqlType>>
      nested_table_alias_map_;

  /**
   * Map the table alias name to table AliasType
   */
  std::unordered_map<std::string, parser::AliasType> table_alias_name_to_type_map_;

  /**
   * Upper binder context of the current binder context
   */
  ManagedPointer<BinderContext> upper_context_;

  /**
   * depth of the current binder context
   */
  int depth_ = 0;

public:
  explicit BinderContext(ManagedPointer<BinderContext> upper_context)
      : upper_context_(upper_context) {
    if (upper_context != nullptr) depth_ = upper_context->depth_ + 1;
  }

  /**
   * Update the table alias map given a table reference (in the from clause)
   * @param accessor Pointer to the catalog accessor object
   * @param table_ref Pointer to the table ref object
   * @param db_id oid of the database
   */
  // TODO binder should be added once i have catalog layer that manages multiple databases
  void AddRegularTable(ManagedPointer<catalog::DatabaseCatalog> accessor,
                       ManagedPointer<parser::TableRef> table_ref, catalog::db_oid_t db_id) {}

  /**
   * Update the table alias map given a table reference (in the from clause)
   * @param accessor Pointer to the catalog accessor object
   * @param db_id oid of the database
   * @param namespace_name Name of the namespace
   * @param table_name Name of the table
   * @param table_alias Alias of the table
   */
  void AddRegularTable(ManagedPointer<catalog::DatabaseCatalog> accessor, catalog::db_oid_t db_id,
                       const std::string &namespace_name, const std::string &table_name,
                       const std::string &table_alias);
};
} // namespace binder
} // namespace db7