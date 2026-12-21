#pragma once

#include "optimizer/operator_visitor.hpp"
#include "planner/abstract_plan_node.hpp"

#include <memory>

namespace db7::planner {
class AbstractPlanNode;
}

namespace db7::optimizer {

class LogicalCreateTable;

class PlanGenerator : public OperatorVisitor {
private:
  std::unique_ptr<planner::AbstractPlanNode> output_plan_;

public:
  std::unique_ptr<planner::AbstractPlanNode> TakeResult() { return std::move(output_plan_); }

  void Visit(const LogicalCreateTable *create_table) override;
};
} // namespace db7::optimizer