#include "catalog/catalog_accessor.hpp"
#include "catalog/database_catalog.hpp"
#include "catalog/entries/table_catalog_entry_base.hpp"
#include "catalog/objects/create_table_info.hpp"
#include "transaction/transaction_context.hpp"

namespace db7::catalog {
CatalogAccessor::CatalogAccessor(ManagedPointer<DatabaseCatalog> catalog,
                                 transaction::TransactionContext &txn)
    : catalog_(catalog), txn_(txn) {}

const Identifier &CatalogAccessor::GetCatalogName() const { return catalog_->GetName(); }

Identifier CatalogAccessor::GetDefaultSchema() const { return catalog_->GetDefaultSchema(); }

optional_ptr<SchemaCatalogEntryBase> CatalogAccessor::GetNamespace(const Identifier &name) {
  return catalog_->GetSchema(txn_, name, OnEntryNotFound::RETURN_NULL);
}

optional_ptr<TableCatalogEntryBase> CatalogAccessor::GetTable(SchemaCatalogEntryBase &ns,
                                                              const Identifier &name) {
  auto entry = ns.GetEntry(txn_, CatalogType::TABLE_ENTRY, name);
  return entry ? &entry->Cast<TableCatalogEntryBase>() : nullptr;
}

optional_ptr<TableCatalogEntryBase> CatalogAccessor::GetTable(const Identifier &ns,
                                                              const Identifier &name) {
  auto ns_entry = GetNamespace(ns);
  DB7_ASSERT(ns_entry, "This should only be called if we are sure schema exists");
  auto entry = ns_entry->GetEntry(txn_, CatalogType::TABLE_ENTRY, name);
  return entry ? &entry->Cast<TableCatalogEntryBase>() : nullptr;
}

optional_ptr<TableCatalogEntryBase> CatalogAccessor::CreateTable(SchemaCatalogEntryBase &ns,
                                                                 CreateTableInfo &info) {
  auto entry = catalog_->CreateTable(txn_, info, ns);
  return entry ? &entry->Cast<TableCatalogEntryBase>() : nullptr;
}

optional_ptr<TableCatalogEntryBase> CatalogAccessor::CreateTable(CreateTableInfo &info) {
  auto ns_entry = GetNamespace(info.schema);
  DB7_ASSERT(ns_entry, "This should only be called if we are sure schema exists");
  return CreateTable(*ns_entry, info);
}
} // namespace db7::catalog