#pragma once

namespace db7::optimizer {

class CreateTable;
class LogicalCreateTable;

class OperatorVisitor {
public:
  virtual ~OperatorVisitor() = default;

  virtual void Visit(const CreateTable *create_table) {}

  virtual void Visit(const LogicalCreateTable *logical_create_table) {}
};
} // namespace db7::optimizer