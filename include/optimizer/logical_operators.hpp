#pragma once

#include "optimizer/operator_node_contents.hpp"
#include "parser/create_statements/create_statement.hpp"
#include "shared/identifier.hpp"
#include <vector>

namespace db7::optimizer {

class LogicalCreateTable : public OperatorNodeContents<LogicalCreateTable> {
private:
  /**
   * Namespace name
   */
  Identifier namespace_name_;

  /**
   * Table Name
   */
  Identifier table_name_;

  /**
   * Vector of column definitions of the new table
   */
  std::vector<ManagedPointer<parser::ColumnDefinition>> columns_;

  /**
   * Vector of foreign key references of the new table
   */
  std::vector<ManagedPointer<parser::ColumnDefinition>> foreign_keys_;

public:
  static Operator Make(Identifier namespace_, Identifier table_name,
                       std::vector<ManagedPointer<parser::ColumnDefinition>> &&columns,
                       std::vector<ManagedPointer<parser::ColumnDefinition>> &&foreign_keys) {
    auto *op = new LogicalCreateTable();
    op->namespace_name_ = namespace_;
    op->table_name_ = std::move(table_name);
    op->columns_ = std::move(columns);
    op->foreign_keys_ = std::move(foreign_keys);
    return Operator(ManagedPointer<BaseOperatorNodeContents>(op));
  }

  /**
   * Copy
   * @returns copy of this
   */
  BaseOperatorNodeContents *Copy() const override { return new LogicalCreateTable(*this); };

  bool operator==(const BaseOperatorNodeContents &r) const override {
    if (r.GetOpType() != OperatorType::LOGICALCREATETABLE) return false;
    const LogicalCreateTable &node = *dynamic_cast<const LogicalCreateTable *>(&r);
    if (namespace_name_ != node.namespace_name_) return false;
    if (table_name_ != node.table_name_) return false;
    if (columns_.size() != node.columns_.size()) return false;
    for (size_t i = 0; i < columns_.size(); i++) {
      if (*(columns_[i]) != *(node.columns_[i])) return false;
    }
    if (foreign_keys_.size() != node.foreign_keys_.size()) return false;
    for (size_t i = 0; i < foreign_keys_.size(); i++) {
      if (*(foreign_keys_[i]) != *(node.foreign_keys_[i])) return false;
    }
    return true;
  }

  hash_t Hash() const override {
    hash_t hash = BaseOperatorNodeContents::Hash();
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(namespace_name_));
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(table_name_));
    hash = HashUtil::CombineHashInRange(hash, columns_.begin(), columns_.end());
    for (const auto &col : columns_) hash = HashUtil::CombineHashes(hash, col->Hash());
    for (const auto &fk : foreign_keys_) hash = HashUtil::CombineHashes(hash, fk->Hash());
    return hash;
  }

  /**
   * @return OID of the namespace
   */
  const Identifier &GetNamespaceName() const { return namespace_name_; }
  /**
   * @return the name of the table we want to create
   */
  const Identifier &GetTableName() const { return table_name_; }
  /**
   * @return column definitions for the table
   */
  const std::vector<ManagedPointer<parser::ColumnDefinition>> &GetColumns() const {
    return columns_;
  }
  /**
   * @return foreign key references for the table
   */
  const std::vector<ManagedPointer<parser::ColumnDefinition>> &GetForeignKeys() const {
    return foreign_keys_;
  }
};
} // namespace db7::optimizer