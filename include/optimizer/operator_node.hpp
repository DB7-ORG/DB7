#pragma once

#include "optimizer/abstract_optimizer_node.hpp"
#include "optimizer/abstract_optimizer_node_contents.hpp"
#include "optimizer/operator_node_contents.hpp"
#include "transaction/transaction_context.hpp"

namespace db7::optimizer {
class OperatorNode : public AbstractOptimizerNode {
private:
  ManagedPointer<AbstractOptimizerNodeContents> contents_;
  std::vector<std::unique_ptr<AbstractOptimizerNode>> children_;
  ManagedPointer<transaction::TransactionContext> txn_;

public:
  explicit OperatorNode(ManagedPointer<AbstractOptimizerNodeContents> contents,
                        std::vector<std::unique_ptr<AbstractOptimizerNode>> &&children,
                        transaction::TransactionContext *txn)
      : contents_(contents), children_(std::move(children)), txn_(ManagedPointer(txn)) {}

  explicit OperatorNode(Operator op, std::vector<std::unique_ptr<AbstractOptimizerNode>> &&children,
                        transaction::TransactionContext *txn)
      : contents_(ManagedPointer<AbstractOptimizerNodeContents>(new Operator(std::move(op)))),
        children_(std::move(children)), txn_(ManagedPointer(txn)) {}

  ~OperatorNode() override = default;

  OperatorNode(OperatorNode &&op) noexcept
      : contents_(op.contents_), children_(std::move(op.children_)) {}

  ManagedPointer<AbstractOptimizerNodeContents> Contents() const override { return contents_; }
  /**
   * Add a operator expression as child
   * @param child The operator expression to be added as child
   */
  void PushChild(std::unique_ptr<AbstractOptimizerNode> child) override {
    children_.emplace_back(std::move(child));
  }

  /**
   * @return vector of children
   */
  std::vector<ManagedPointer<AbstractOptimizerNode>> GetChildren() const override {
    std::vector<ManagedPointer<AbstractOptimizerNode>> result;
    for (const std::unique_ptr<AbstractOptimizerNode> &child : children_) {
      result.emplace_back(ManagedPointer(child));
    }
    return result;
  }

  std::unique_ptr<AbstractOptimizerNode> Copy() override {
    std::vector<std::unique_ptr<AbstractOptimizerNode>> new_children;
    for (auto &op : children_) {
      DB7_ASSERT(op != nullptr, "OperatorNode should not have null children");
      DB7_ASSERT(op->Contents()->GetOpType() != OperatorType::UNDEFINED,
                 "OperatorNode should have operator children");

      new_children.emplace_back(op->Copy());
    }
    auto result = std::make_unique<OperatorNode>(contents_, std::move(new_children), txn_.Get());
    return std::move(result);
  }

  bool operator==(const OperatorNode &other) const {
    if (contents_->GetOpType() != other.contents_->GetOpType()) return false;
    if (contents_->GetExpType() != other.contents_->GetExpType()) return false;
    if (children_.size() != other.children_.size()) return false;

    for (size_t idx = 0; idx < children_.size(); idx++) {
      auto &child = children_[idx];
      auto &other_child = other.children_[idx];

      DB7_ASSERT(child != nullptr, "OperatorNode should not have null children");
      DB7_ASSERT(child->Contents()->GetOpType() != OperatorType::UNDEFINED,
                 "OperatorNode should have operator children");
      DB7_ASSERT(other_child != nullptr, "OperatorNode should not have null children");
      DB7_ASSERT(other_child->Contents()->GetOpType() != OperatorType::UNDEFINED,
                 "OperatorNode should have operator children");

      auto *child_op = dynamic_cast<OperatorNode *>(child.get());
      auto *other_child_op = dynamic_cast<OperatorNode *>(other_child.get());

      if (*child_op != *other_child_op) return false;
    }
    return true;
  }

  bool operator!=(const OperatorNode &other) const { return !(*this == other); }
};
} // namespace db7::optimizer