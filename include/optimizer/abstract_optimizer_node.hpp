#pragma once

#include "optimizer/abstract_optimizer_node_contents.hpp"
#include "shared/managed_pointer.hpp"
#include "third_party/json.hpp"
#include <memory>
#include <vector>

namespace db7::optimizer {
class AbstractOptimizerNode {
private:
public:
  AbstractOptimizerNode() = default;

  virtual ~AbstractOptimizerNode() = default;

  /**
   * Pushes a child node onto this node's children
   * @param child a child node
   */
  virtual void PushChild(std::unique_ptr<AbstractOptimizerNode> child) = 0;

  /**
   * @return The vector of this node's children.
   */
  virtual std::vector<ManagedPointer<AbstractOptimizerNode>> GetChildren() const = 0;

  /**
   * @return A pointer to the AbstractOptimizerNodeContents that this node contains.
   */
  virtual ManagedPointer<AbstractOptimizerNodeContents> Contents() const = 0;

  /**
   * @return a copy of the node
   */
  virtual std::unique_ptr<AbstractOptimizerNode> Copy() = 0;

  nlohmann::json ToJson() const {
    nlohmann::json j = Contents()->ToJson();
    auto children = nlohmann::json::array();
    for (const auto &child : GetChildren()) { children.push_back(child->ToJson()); }
    j["children"] = std::move(children);
    return j;
  }
};
} // namespace db7::optimizer