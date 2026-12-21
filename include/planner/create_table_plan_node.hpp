#pragma once

#include "planner/abstract_plan_node.hpp"
#include "planner/plan_visitor.hpp"
#include "shared/managed_pointer.hpp"

namespace db7 {

namespace catalog {
class CreateTableInfo;
}

namespace planner {
class CreateTablePlanNode : public AbstractPlanNode {
public:
  static constexpr PlanNodeType kType = CREATE_TABLE;

private:
  ManagedPointer<catalog::CreateTableInfo> create_info_;

public:
  CreateTablePlanNode(ManagedPointer<catalog::CreateTableInfo> create_info)
      : AbstractPlanNode(CREATE_TABLE, {}), create_info_(create_info) {};
  ~CreateTablePlanNode() = default;

  void Accept(const ManagedPointer<PlanVisitor> v) const override {
    v->Visit(ManagedPointer(this));
  }

  ManagedPointer<catalog::CreateTableInfo> GetInfo() const { return create_info_; }
};
} // namespace planner
} // namespace db7