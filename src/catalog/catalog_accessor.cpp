#include "catalog/catalog_accessor.hpp"
#include "catalog/database_catalog.hpp"
#include "transaction/transaction_context.hpp"

namespace db7::catalog {
CatalogAccessor::CatalogAccessor(ManagedPointer<DatabaseCatalog> catalog,
                                 transaction::TransactionContext &txn)
    : catalog_(catalog), txn_(txn) {}

const Identifier &CatalogAccessor::GetCatalogName() const { return catalog_->GetName(); }

Identifier CatalogAccessor::GetDefaultSchema() const { return catalog_->GetDefaultSchema(); }

SchemaCatalogEntry *CatalogAccessor::FindNamespace(const Identifier &name) {
  auto entry = catalog_->GetSchema(txn_, name, OnEntryNotFound::RETURN_NULL);
  return entry == nullptr ? nullptr : &entry->Cast<SchemaCatalogEntry>();
}

TableCatalogEntry *CatalogAccessor::FindTable(SchemaCatalogEntry &ns, const Identifier &name) {
  EntryLookupInfo info(CatalogType::TABLE_ENTRY, name);
  auto entry = ns.LookupEntry(txn_, info);
  return entry == nullptr ? nullptr : &entry->Cast<TableCatalogEntry>();
}

bool CatalogAccessor::ExistsNamespace(const Identifier &name) {
  return FindNamespace(name) != nullptr;
}

bool CatalogAccessor::ExistsTable(SchemaCatalogEntry &ns, const Identifier &name) {
  return FindTable(ns, name) != nullptr;
}

bool CatalogAccessor::ExistsTable(const Identifier &name) {
  return ExistsTable(catalog_->GetDefaultSchema(), name);
}

bool CatalogAccessor::ExistsTable(const Identifier &ns_name, const Identifier &name) {
  if (ns_name.empty()) return ExistsTable(name);
  auto *ns = FindNamespace(ns_name);
  return ns != nullptr && ExistsTable(*ns, name); // missing schema -> false, no throw
}

SchemaCatalogEntry &CatalogAccessor::GetNamespace(const Identifier &name) {
  auto *ns = FindNamespace(name.empty() ? catalog_->GetDefaultSchema() : name);
  if (ns == nullptr) {
    throw BINDER_EXCEPTION(fmt::format("schema \"{}\" does not exist", name.GetIdentifierName()),
                           ErrorCode::ERRCODE_INVALID_SCHEMA_NAME);
  }
  return *ns;
}

TableCatalogEntry &CatalogAccessor::GetTable(const Identifier &ns, const Identifier &name) {
  auto &namesp = GetNamespace(ns);
  auto *table = FindTable(namesp, name);
  if (table == nullptr) {
    throw BINDER_EXCEPTION(fmt::format("relation \"{}\" does not exist", name.GetIdentifierName()),
                           ErrorCode::ERRCODE_UNDEFINED_TABLE);
  }
  return *table;
}
} // namespace db7::catalog