

#include "catalog/objects/column_list.hpp"
#include "shared/error/exception.hpp"
#include "shared/types/sql_type_defs.hpp"

namespace db7::catalog {
CatalogColumnDefinition::CatalogColumnDefinition(Identifier name_p, SqlType type_p)
    : name(std::move(name_p)), type(std::move(type_p)) {}

CatalogColumnDefinition CatalogColumnDefinition::Copy() const {
  CatalogColumnDefinition copy(name, type);
  return copy;
}

void ColumnList::AddToNameMap(CatalogColumnDefinition &col, idx_t idx) {

  if (name_map.find(col.GetName()) != name_map.end()) {
    throw CATALOG_EXCEPTION(
        fmt::format("Column with name {} already exists!", col.GetName().GetIdentifierName()));
  }

  name_map[col.GetName()] = idx;
}

void ColumnList::AddColumn(CatalogColumnDefinition column) {
  DB7_ASSERT(gen_id_ <= (std::numeric_limits<uint16_t>::max() >> 1),
             "column id would collide with the temp oid bit");
  const idx_t size = columns.size();
  AddToNameMap(column, size);
  column.SetColumnId(gen_id_++);
  columns.push_back(std::move(column));
}

ColumnList ColumnList::Copy() const {
  ColumnList result;
  for (auto &col : columns) { result.AddColumn(col.Copy()); }
  return result;
}
} // namespace db7::catalog