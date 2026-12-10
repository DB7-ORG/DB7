#include "optimizer/query_to_operator_transformer.hpp"
#include "parser/create_statement.hpp"

#ifdef DB7_ENABLE_OPTIMIZER_TRACE
#define OPTIMIZER_LOG_TRACE(...) ::fmt::print(stderr, "[binder] {}\n", ::fmt::format(__VA_ARGS__))
#else
#define OPTIMIZER_LOG_TRACE(...)                                                                   \
  do {                                                                                             \
    if (false) { (void)::fmt::format(__VA_ARGS__); }                                               \
  } while (0)
#endif

namespace db7::optimizer {

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::CreateStatement> op) {
  OPTIMIZER_LOG_TRACE("Transforming CreateStatement to operators ...");
  auto create_type = op->GetCreateType();
  std::unique_ptr<OperatorNode> create_expr;
  switch (create_type) {
  case parser::CreateStatement::kTable:
  case parser::CreateStatement::kDatabase:
  case parser::CreateStatement::kIndex:
  case parser::CreateStatement::kTrigger:
  case parser::CreateStatement::kSchema:
  case parser::CreateStatement::kView: DB7_UNIMPLEMENTED(); break;
  }
}
} // namespace db7::optimizer