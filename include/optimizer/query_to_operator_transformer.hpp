#pragma once

#include "binder/sql_node_visitor.hpp"
#include "optimizer/operator_node.hpp"

namespace db7 {
namespace catalog {
class CatalogAccessor;
}

namespace optimizer {
class QueryToOperatorTransformer final : public binder::SqlNodeVisitor {
private:
  ManagedPointer<catalog::CatalogAccessor> catalog_;
  ManagedPointer<parser::ParseResult> parse_result_;
  std::unique_ptr<OperatorNode> output_expr_;

public:
  QueryToOperatorTransformer(ManagedPointer<catalog::CatalogAccessor> catalog,
                             ManagedPointer<parser::ParseResult> parse_result);

  std::unique_ptr<OperatorNode> TakeResult() { return std::move(output_expr_); }

  void Visit(ManagedPointer<parser::CreateTableStatement> op);
};
} // namespace optimizer
} // namespace db7