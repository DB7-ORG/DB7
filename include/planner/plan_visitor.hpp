#pragma once

#include "shared/managed_pointer.hpp"
namespace db7::planner {
class CreateTablePlanNode;

class PlanVisitor {
private:
public:
  virtual void Visit(ManagedPointer<const CreateTablePlanNode>) {}
};
} // namespace db7::planner