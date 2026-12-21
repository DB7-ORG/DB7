#pragma once

#include "planner/plan_visitor.hpp"
#include <memory>
#include <vector>

namespace db7::planner {
enum PlanNodeType { INVALID, CREATE_TABLE };

class AbstractPlanNode {
private:
  PlanNodeType type_ = INVALID;
  std::vector<std::unique_ptr<AbstractPlanNode>> children_;

public:
  AbstractPlanNode() = default;
  virtual ~AbstractPlanNode() = default;

  AbstractPlanNode(PlanNodeType type, std::vector<std::unique_ptr<AbstractPlanNode>> &&children)
      : type_(type), children_(std::move(children)) {}

  virtual void Accept(ManagedPointer<PlanVisitor> v) const = 0;

  PlanNodeType GetType() const { return type_; }

  template <class T>
  T &Cast() {
    DB7_ASSERT(type_ == T::kType, "Invalid source local state cast");
    return static_cast<T &>(*this);
  }
  template <class T>
  const T &Cast() const {
    DB7_ASSERT(type_ == T::kType, "Invalid source local state cast");
    return static_cast<const T &>(*this);
  }
};
} // namespace db7::planner