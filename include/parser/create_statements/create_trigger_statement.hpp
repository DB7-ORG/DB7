#pragma once

#include "parser/create_statements/create_statement.hpp"

namespace db7::parser {
class CreateTriggerStatement final : public CreateStatement {
private:
public:
  CreateTriggerStatement(std::unique_ptr<TableInfo> table_info, CreateType create_type)
      : CreateStatement(std::move(table_info), create_type) {}

  void Accept(ManagedPointer<binder::SqlNodeVisitor> v) override { v->Visit(ManagedPointer(this)); }
};
} // namespace db7::parser