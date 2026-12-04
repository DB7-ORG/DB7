#pragma once

#include "shared/managed_pointer.hpp"
namespace db7 {
namespace transaction {
class TransactionContext;
}

namespace catalog {
class DatabaseCatalog;

class CatalogAccessor {
private:
  const ManagedPointer<DatabaseCatalog> catalog_;
  const ManagedPointer<transaction::TransactionContext> txn_;

public:
};
} // namespace catalog
} // namespace db7