// Tables, subqueries and joins in FROM.

#include "binder/bind_node_visitor.hpp"
#include "binder/binder_context.hpp"
#include "binder/binder_scope.hpp"
#include "binder/binder_sherpa.hpp"
#include "binder/clause.hpp"
#include "catalog/catalog_accessor.hpp"
#include "parser/select_statement.hpp"
#include "parser/table_ref.hpp"

#include <fmt/format.h>
#include <memory>
#include <optional>

namespace db7::binder {

void BindNodeVisitor::Visit(ManagedPointer<parser::TableRef> node) {
  BINDER_LOG_TRACE("Visiting TableRef ...");
  if (node->table_info_ == nullptr) node->table_info_ = std::make_unique<parser::TableInfo>();

  if (node->GetSelect() != nullptr) { // (SELECT ...) alias
    if (node->GetAlias().Empty()) {
      throw BINDER_EXCEPTION("Alias not found for query derived table",
                             ErrorCode::ERRCODE_UNDEFINED_TABLE);
    }
    Bind(node->GetSelect());
    // After binding it: inside (SELECT u.id ...) u, the name u still means the outer table.
    SetUniqueTableAlias(node);
    if (!node->IsCte()) {
      context_->AddNestedTable(node->GetAlias().GetName(), node->GetSelect()->GetSelectColumns(),
                               {});
    }
    return;
  }

  if (node->GetJoin() != nullptr) { // a JOIN b
    Bind(node->GetJoin());
    return;
  }

  if (!node->GetList().empty()) { // a, b
    for (const auto &table : node->GetList()) Bind(table);
    return;
  }

  SetUniqueTableAlias(node); // one table
  if (sherpa_->HasCTETableName(node->GetTableName())) {
    // Copy CTE table's schema for this alias
    context_->AddCTETableAlias(node->GetTableName(), node->GetAlias().GetName());
  } else {
    // Not a CTE: AddRegularTable looks the table up and throws if it doesn't exist
    context_->AddRegularTable(catalog_, node);
  }
}

void BindNodeVisitor::Visit(ManagedPointer<parser::JoinDefinition> node) {
  BINDER_LOG_TRACE("Visiting JoinDefinition ...");
  const auto type = node->GetJoinType();

  const size_t left_begin = context_->GetTableCount();
  Bind(node->GetLeftTable());
  const size_t left_end = context_->GetTableCount();

  {
    // RIGHT and FULL JOIN keep right rows that have no left row, so LATERAL can't read the left
    // side.
    std::optional<HiddenTablesScope> hidden;
    if (type == parser::JoinType::RIGHT || type == parser::JoinType::OUTER) {
      hidden.emplace(context_, left_begin, left_end);
    }
    Bind(node->GetRightTable());
  }

  if (node->GetJoinCondition() != nullptr) {
    // ON can only use the two sides of its own join, not the tables written before it.
    const HiddenTablesScope hidden(context_, 0, left_begin);
    BindClause(node->GetJoinCondition(), kJoinOn);
  }
}

void BindNodeVisitor::SetUniqueTableAlias(ManagedPointer<parser::TableRef> node) {
  // We give all TableRefs a unique serial number so that we can differentiate between aliases with
  // the same name
  if (!node->GetAlias().IsSerialNoValid()) {
    node->GetAlias().SetSerialNo(sherpa_->GetUniqueTableAliasSerialNumber());
  }
  context_->AddTableAliasMapping(node->GetAlias().GetName(), node->GetAlias());
}

} // namespace db7::binder
