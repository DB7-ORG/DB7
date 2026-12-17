#pragma once

#include "parser/create_statements/create_statement.hpp"

namespace db7::parser {
class CreateTableStatement final : public CreateStatement {
private:
  const std::vector<std::unique_ptr<ColumnDefinition>> columns_;
  const std::vector<std::unique_ptr<ColumnDefinition>> foreign_keys_;
  const std::vector<std::vector<Identifier>> primary_keys_;
  const std::vector<std::vector<Identifier>> unique_keys_;
  const bool if_not_exists_;

public:
  CreateTableStatement(std::unique_ptr<TableInfo> table_info, CreateType create_type,
                       std::vector<std::unique_ptr<ColumnDefinition>> columns,
                       std::vector<std::unique_ptr<ColumnDefinition>> foreign_keys,
                       std::vector<std::vector<Identifier>> primary_keys,
                       std::vector<std::vector<Identifier>> unique_keys, bool if_not_exists = false)
      : CreateStatement(std::move(table_info), create_type), columns_(std::move(columns)),
        foreign_keys_(std::move(foreign_keys)), primary_keys_(std::move(primary_keys)),
        unique_keys_(std::move(unique_keys)), if_not_exists_(if_not_exists) {}

  void Accept(ManagedPointer<binder::SqlNodeVisitor> v) override { v->Visit(ManagedPointer(this)); }

  /** @return UNIQUE constraints for [CREATE TABLE], each a list of column names */
  const std::vector<std::vector<Identifier>> &GetUniqueKeys() const { return unique_keys_; }

  /** @return PRIMARY constraints for [CREATE TABLE], each a list of column names */
  const std::vector<std::vector<Identifier>> &GetPrimaryKeys() const { return primary_keys_; }

  /** @return columns for [CREATE TABLE, CREATE DATABASE] */
  std::vector<ManagedPointer<ColumnDefinition>> GetColumns() {
    std::vector<ManagedPointer<ColumnDefinition>> cols;
    cols.reserve(columns_.size());
    for (const auto &col : columns_) { cols.emplace_back(ManagedPointer(col)); }
    return cols;
  }

  /** @return foreign keys for [CREATE TABLE, CREATE DATABASE] */
  std::vector<ManagedPointer<ColumnDefinition>> GetForeignKeys() {
    std::vector<ManagedPointer<ColumnDefinition>> foreign_keys;
    foreign_keys.reserve(foreign_keys_.size());
    for (const auto &fk : foreign_keys_) { foreign_keys.emplace_back(ManagedPointer(fk)); }
    return foreign_keys;
  }

  bool IsIfNotExists() { return if_not_exists_; }
};
} // namespace db7::parser