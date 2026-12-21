#include "optimizer/plan_generator.hpp"
#include "optimizer/logical_operators.hpp"
#include "planner/create_table_plan_node.hpp"

namespace db7::optimizer {
void PlanGenerator::Visit(const LogicalCreateTable *create_table) {
  output_plan_ = std::make_unique<planner::CreateTablePlanNode>(create_table->GetCreateInfo());
}
} // namespace db7::optimizer