#include "binder/bind_node_visitor.hpp"
#include "binder/binder_context.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/clause.hpp"
#include "binder/grouping_checker.hpp"
#include "binder/type_coercion.hpp"
#include "catalog/catalog_accessor.hpp"

#include <fmt/format.h>
#include <memory>

namespace db7::binder {

BindNodeVisitor::BindNodeVisitor(const ManagedPointer<catalog::CatalogAccessor> catalog)
    : catalog_(catalog), sherpa_(nullptr) {}

BindNodeVisitor::~BindNodeVisitor() = default;

void BindNodeVisitor::BindNameToNode(
    ManagedPointer<parser::ParseResult> parse_result,
    const ManagedPointer<std::vector<parser::ConstantValueExpression>> parameters,
    const ManagedPointer<std::vector<SqlType>> desired_parameter_types) {
  DB7_ASSERT(parse_result != nullptr,
             "We shouldn't be trying to bind something without a ParseResult.");
  sherpa_ = std::make_unique<BinderSherpa>(parse_result, parameters, desired_parameter_types);
  DB7_ASSERT(sherpa_->GetParseResult()->GetStatements().size() == 1,
             "Binder can only bind one at a time.");
  Bind(sherpa_->GetParseResult()->GetStatement(0));

  // Nothing decided the type of the ones that are still Unknown, so they are text.
  for (const auto &expr : sherpa_->GetUnknowns()) {
    TypeCoercion::ResolveUnknown(expr, SqlType(SqlTypeId::Varchar), *sherpa_);
  }
}

void BindNodeVisitor::BindClause(const Expr expr, const Clause &clause) {
  Bind(expr);
  if (clause.condition != nullptr) TypeCoercion::CoerceToBoolean(expr, clause.condition, *sherpa_);
  if (clause.no_aggregates != nullptr &&
      GroupingChecker::ContainsAggregate(expr, context_->GetDepth())) {
    throw BINDER_EXCEPTION(
        fmt::format("aggregate functions are not allowed in {}", clause.no_aggregates),
        ErrorCode::ERRCODE_GROUPING_ERROR);
  }
  expr->DeriveDepth();
  expr->DeriveSubqueryFlag();
}

} // namespace db7::binder
