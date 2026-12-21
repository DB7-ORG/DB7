#pragma once

#include "catalog/objects/create_table_info.hpp"
#include "optimizer/operator_node_contents.hpp"
#include "shared/identifier.hpp"

namespace db7::optimizer {

class LogicalCreateTable : public OperatorNodeContents<LogicalCreateTable> {
public:
  static constexpr std::string_view kName = "LogicalCreateTable";
  static constexpr OperatorType kType = OperatorType::LOGICALCREATETABLE;

private:
  ManagedPointer<catalog::CreateTableInfo> create_info_;

public:
  static Operator Make(ManagedPointer<catalog::CreateTableInfo> create_info) {
    auto *op = new LogicalCreateTable();
    op->create_info_ = std::move(create_info);
    return Operator(ManagedPointer<BaseOperatorNodeContents>(op));
  }

  const ManagedPointer<catalog::CreateTableInfo> GetCreateInfo() const { return create_info_; }

  /**
   * Copy
   * @returns copy of this
   */
  BaseOperatorNodeContents *Copy() const override { return new LogicalCreateTable(*this); };

  bool operator==(const BaseOperatorNodeContents &r) const override {
    if (r.GetOpType() != OperatorType::LOGICALCREATETABLE) return false;
    const LogicalCreateTable &node = *dynamic_cast<const LogicalCreateTable *>(&r);
    if (create_info_->table != node.create_info_->table) return false;
    if (create_info_->schema != node.create_info_->schema) return false;
    return true;
  }

  hash_t Hash() const override { // TODO do i need more fields here
    hash_t hash = BaseOperatorNodeContents::Hash();
    hash = HashUtil::CombineHashes(hash, create_info_->schema.Hash());
    hash = HashUtil::CombineHashes(hash, create_info_->table.Hash());
    return hash;
  }
};
} // namespace db7::optimizer