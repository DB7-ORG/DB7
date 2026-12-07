#include "catalog/catalog_accessor.hpp"
#include "catalog/database_catalog.hpp"
#include "transaction/transaction_context.hpp"

namespace db7::catalog {
CatalogAccessor::CatalogAccessor(ManagedPointer<DatabaseCatalog> catalog,
                                 transaction::TransactionContext &txn)
    : catalog_(catalog), txn_(txn) {}

SchemaCatalogEntry &CatalogAccessor::GetNamespace(const Identifier &name) {
  auto val = catalog_->GetSchema(txn_, name, OnEntryNotFound::THROW_EXCEPTION);
  return val->Cast<SchemaCatalogEntry>();
}

TableCatalogEntry &CatalogAccessor::GetTable(SchemaCatalogEntry &ns, const Identifier &name) {
  EntryLookupInfo info(CatalogType::TABLE_ENTRY, name);
  auto val = ns.LookupEntry(txn_, info);
  return val->Cast<TableCatalogEntry>();
}

TableCatalogEntry &CatalogAccessor::GetTable(const Identifier &name) {
  auto &ns = GetNamespace(catalog_->GetDefaultSchema());
  EntryLookupInfo info(CatalogType::TABLE_ENTRY, name);
  auto val = ns.LookupEntry(txn_, info);
  return val->Cast<TableCatalogEntry>();
}
} // namespace db7::catalog