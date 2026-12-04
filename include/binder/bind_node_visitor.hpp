#pragma once

#include "binder/sql_node_visitor.hpp"
#include "catalog/catalog_common.hpp"

namespace db7 {
namespace catalog {
class DatabaseCatalog;
}

namespace binder {
class BindNodeVisitor final : public SqlNodeVisitor {
private:
  const catalog::db_oid_t db_oid_;
  const ManagedPointer<catalog::DatabaseCatalog> catalog_;
  ManagedPointer<void *> context_ = nullptr;
  std::unique_ptr<void *> sherpa_;

public:
  BindNodeVisitor(ManagedPointer<catalog::DatabaseCatalog> catalog, catalog::db_oid_t db_oid);
  ~BindNodeVisitor() = default;
};
} // namespace binder
} // namespace db7