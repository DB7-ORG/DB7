#include "binder/binder_context.hpp"
#include "catalog/database_catalog.hpp"

namespace db7::binder {

void BinderContext::AddRegularTable(const ManagedPointer<catalog::DatabaseCatalog> catalog,
                                    const catalog::db_oid_t db_id,
                                    const std::string &namespace_name,
                                    const std::string &table_name, const std::string &table_alias) {
  // idx_t table_id;
  // if (!namespace_name.empty()) {

  //   auto namespace_id = catalog->GetNamespaceOid(namespace_name);
  //   if (namespace_id == catalog::INVALID_NAMESPACE_OID) {
  //     throw BINDER_EXCEPTION(fmt::format("Unknown namespace name \"{}\"", namespace_name),
  //                            shared::ErrorCode::ERRCODE_UNDEFINED_SCHEMA);
  //   }

  //   table_id = catalog->GetTableOid(namespace_id, table_name);
  //   if (table_id == catalog::INVALID_TABLE_OID) {
  //     throw BINDER_EXCEPTION(fmt::format("relation \"{}\" does not exist", table_name),
  //                            shared::ErrorCode::ERRCODE_UNDEFINED_TABLE);
  //   }
  // } else {
  //   table_id = accessor->GetTableOid(table_name);
  //   if (table_id == catalog::INVALID_TABLE_OID) {
  //     throw BINDER_EXCEPTION(fmt::format("relation \"{}\" does not exist", table_name),
  //                            shared::ErrorCode::ERRCODE_UNDEFINED_TABLE);
  //   }
  // }

  // // TODO(Matt): deep copy of schema, should not be done
  // auto schema = accessor->GetSchema(table_id);

  // if (nested_table_alias_map_.find(table_alias) != nested_table_alias_map_.end()) {
  //   throw BINDER_EXCEPTION(fmt::format("Duplicate alias \"{}\"", table_alias),
  //                          shared::ErrorCode::ERRCODE_DUPLICATE_ALIAS);
  // }

  // if (regular_table_alias_map_.find(table_alias) != regular_table_alias_map_.end()) {
  //   throw BINDER_EXCEPTION(fmt::format("Duplicate alias \"{}\"", table_alias),
  //                          shared::ErrorCode::ERRCODE_DUPLICATE_ALIAS);
  // }
  // regular_table_alias_map_[table_alias] = std::make_tuple(db_id, table_id, schema);
  // regular_table_alias_list_.push_back(table_alias);
}

} // namespace db7::binder