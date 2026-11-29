

#include "catalog/objects/column_list.hpp"
#include "shared/error/exception.hpp"
#include "shared/types/sql_type_defs.hpp"

namespace db7::catalog {
ColumnDefinition::ColumnDefinition(Identifier name_p, SqlType type_p)
    : name(std::move(name_p)), type(std::move(type_p)) {}

ColumnDefinition ColumnDefinition::Copy() const {
  ColumnDefinition copy(name, type);
  return copy;
}

void ColumnList::AddToNameMap(ColumnDefinition &col, column_t idx) {

  if (name_map.find(col.GetName()) != name_map.end()) {
    throw CATALOG_EXCEPTION(
        fmt::format("Column with name {} already exists!", col.GetName().GetIdentifierName()));
  }

  name_map[col.GetName()] = idx;
}

void ColumnList::AddColumn(ColumnDefinition column) {
  AddToNameMap(column, columns.size());
  columns.push_back(std::move(column));
}

ColumnList ColumnList::Copy() const {
  ColumnList result;
  for (auto &col : columns) { result.AddColumn(col.Copy()); }
  return result;
}
} // namespace db7::catalog