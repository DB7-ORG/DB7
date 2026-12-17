#pragma once

#include "parser/create_statements/create_statement.hpp"

namespace db7::parser {
class CreateSchemaStatement final : public CreateStatement {
private:
  const bool if_not_exists_;

public:
  CreateSchemaStatement(std::unique_ptr<TableInfo> table_info, CreateType create_type,
                        bool if_not_exists = false)
      : CreateStatement(std::move(table_info), create_type), if_not_exists_(if_not_exists) {
    (void)if_not_exists_;
  }

  void Accept(ManagedPointer<binder::SqlNodeVisitor> v) override { v->Visit(ManagedPointer(this)); }
};
} // namespace db7::parser