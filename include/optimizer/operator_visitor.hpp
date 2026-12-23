#pragma once

namespace db7::optimizer {

class CreateTable;
class LogicalCreateTable;
class LogicalGet;
class LogicalFilter;
class LogicalProjection;
class LogicalDependentJoin;
class LogicalMarkJoin;
class LogicalSingleJoin;
class LogicalInnerJoin;
class LogicalLeftJoin;
class LogicalRightJoin;
class LogicalOuterJoin;
class LogicalSemiJoin;
class LogicalAggregateAndGroupBy;
class LogicalLimit;
class LogicalQueryDerivedGet;
class LogicalDistinct;

class OperatorVisitor {
public:
  virtual ~OperatorVisitor() = default;

  virtual void Visit(const CreateTable *node) {}

  virtual void Visit(const LogicalCreateTable *node) {}

  virtual void Visit(const LogicalGet *node) {}

  virtual void Visit(const LogicalFilter *node) {}

  virtual void Visit(const LogicalProjection *node) {}

  virtual void Visit(const LogicalDependentJoin *node) {}

  virtual void Visit(const LogicalMarkJoin *node) {}

  virtual void Visit(const LogicalSingleJoin *node) {}

  virtual void Visit(const LogicalInnerJoin *node) {}

  virtual void Visit(const LogicalLeftJoin *node) {}

  virtual void Visit(const LogicalRightJoin *node) {}

  virtual void Visit(const LogicalOuterJoin *node) {}

  virtual void Visit(const LogicalSemiJoin *node) {}

  virtual void Visit(const LogicalAggregateAndGroupBy *node) {}

  virtual void Visit(const LogicalLimit *node) {}

  virtual void Visit(const LogicalQueryDerivedGet *node) {}

  virtual void Visit(const LogicalDistinct *node) {}
};
} // namespace db7::optimizer