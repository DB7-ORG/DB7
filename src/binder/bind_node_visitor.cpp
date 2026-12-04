#include "binder/bind_node_visitor.hpp"

namespace db7::binder {
BindNodeVisitor::BindNodeVisitor(const ManagedPointer<catalog::DatabaseCatalog> catalog,
                                 const catalog::db_oid_t db_oid)
    : db_oid_(db_oid), catalog_(catalog), sherpa_(nullptr) {}
} // namespace db7::binder