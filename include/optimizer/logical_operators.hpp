#pragma once

#include "parser/create_statement.hpp"
#include "shared/identifier.hpp"
#include <vector>

namespace db7::optimizer {
class LogicalCreateTable {
private:
  /**
   * Namespace name
   */
  Identifier namespace_name_;

  /**
   * Table Name
   */
  Identifier table_name_;

  /**
   * Vector of column definitions of the new table
   */
  std::vector<ManagedPointer<parser::ColumnDefinition>> columns_;

  /**
   * Vector of foreign key references of the new table
   */
  std::vector<ManagedPointer<parser::ColumnDefinition>> foreign_keys_;

public:
};
} // namespace db7::optimizer