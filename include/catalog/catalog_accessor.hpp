#pragma once

#include "shared/identifier.hpp"
#include "shared/managed_pointer.hpp"
#include "shared/pointers/optional_ptr.hpp"
#include "shared/types/sql_type_defs.hpp"

namespace db7 {
namespace transaction {
class TransactionContext;
}

namespace catalog {
class DatabaseCatalog;
class TableCatalogEntryBase;
class SchemaCatalogEntryBase;
class CreateTableInfo;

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

  optional_ptr<SchemaCatalogEntryBase> GetNamespace(const Identifier &name);
  optional_ptr<TableCatalogEntryBase> GetTable(SchemaCatalogEntryBase &ns, const Identifier &name);
  /** NOTE: this should only be called if we are sure schema exists */
  optional_ptr<TableCatalogEntryBase> GetTable(const Identifier &ns, const Identifier &name);

  optional_ptr<TableCatalogEntryBase> CreateTable(SchemaCatalogEntryBase &ns,
                                                  CreateTableInfo &info);

  optional_ptr<TableCatalogEntryBase> CreateTable(CreateTableInfo &info);
};
} // namespace catalog
} // namespace db7