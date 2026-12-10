#pragma once

#include "optimizer/abstract_optimizer_node.hpp"

namespace db7::optimizer {
class OperatorNode : public AbstractOptimizerNode {
private:
  std::vector<std::unique_ptr<AbstractOptimizerNode>> children_;

public:
  ~OperatorNode() override = default;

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

  std::unique_ptr<AbstractOptimizerNode> Copy() override { DB7_UNIMPLEMENTED(); }
};
} // namespace db7::optimizer