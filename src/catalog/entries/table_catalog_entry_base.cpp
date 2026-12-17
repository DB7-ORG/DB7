#include "catalog/entries/table_catalog_entry_base.hpp"

namespace db7::catalog {
TableCatalogEntryBase::TableCatalogEntryBase(DatabaseCatalog &catalog,
                                             SchemaCatalogEntryBase &schema, CreateTableInfo &info)
    : StandardEntry(CatalogType::TABLE_ENTRY, schema, catalog, info.table),
      columns(std::move(info.columns)), constraints(std::move(info.constraints)) {
  this->dependencies = info.dependencies;
}

const std::vector<std::unique_ptr<Constraint>> &TableCatalogEntryBase::GetConstraints() const {
  return constraints;
}
} // namespace db7::catalog