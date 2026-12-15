#pragma once

#include "shared/identifier.hpp"
#include "shared/managed_pointer.hpp"
#include "shared/types/sql_type_defs.hpp"

namespace db7 {
namespace transaction {
class TransactionContext;
}

namespace catalog {
class DatabaseCatalog;
class SchemaCatalogEntry;
class TableCatalogEntry;

class CatalogAccessor {
private:
  const ManagedPointer<DatabaseCatalog> catalog_;
  transaction::TransactionContext &txn_;
  db_oid_t database_oid_ = 1;
  idx_t temp_oid_counter_ = 0;

public:
  CatalogAccessor(ManagedPointer<DatabaseCatalog> catalog, transaction::TransactionContext &txn);

  db_oid_t GetDatabaseOid() const { return database_oid_; }

  idx_t GetNewTempOid() { return (1 << sizeof(temp_oid_counter_)) | (++temp_oid_counter_); }

  transaction::TransactionContext &GetTxn() { return txn_; }

  type_oid_t GetTypeOidFromTypeId(const SqlType &type) {
    return type_oid_t(static_cast<uint8_t>(type.GetTypeId()));
  }

  const Identifier &GetCatalogName() const;
  Identifier GetDefaultSchema() const;

  SchemaCatalogEntry &GetNamespace(const Identifier &name);
  TableCatalogEntry &GetTable(const Identifier &ns, const Identifier &name);

  bool ExistsNamespace(const Identifier &name);
  bool ExistsTable(SchemaCatalogEntry &ns, const Identifier &name);
  bool ExistsTable(const Identifier &name);
  bool ExistsTable(const Identifier &ns_name, const Identifier &name);

private:
  SchemaCatalogEntry *FindNamespace(const Identifier &name);
  TableCatalogEntry *FindTable(SchemaCatalogEntry &ns, const Identifier &name);
};
} // namespace catalog
} // namespace db7