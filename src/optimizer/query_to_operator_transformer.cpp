#include "optimizer/query_to_operator_transformer.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/constraints/foreign_key_constraint.hpp"
#include "catalog/constraints/unique_constraint.hpp"
#include "catalog/objects/create_table_info.hpp"
#include "optimizer/logical_operators.hpp"
#include "optimizer/optimizer_common.hpp"
#include "parser/create_statements/create_statement.hpp"
#include "parser/create_statements/create_table_statement.hpp"

namespace db7::optimizer {

QueryToOperatorTransformer::QueryToOperatorTransformer(
    QueryArena &arena, ManagedPointer<catalog::CatalogAccessor> catalog,
    ManagedPointer<parser::ParseResult> parse_result)
    : arena_(arena), catalog_(catalog), parse_result_(parse_result) {
  (void)parse_result_; // TODO remove later
}

// TODO belongs in the binder, move it later
void ValidateFkActionType(ManagedPointer<parser::ForeignKeyDefinition> fk) {
  auto is_default_action = [](parser::FKConstrActionType a) {
    return a == parser::FKConstrActionType::INVALID || a == parser::FKConstrActionType::NOACTION ||
           a == parser::FKConstrActionType::RESTRICT_;
  };
  if (!is_default_action(fk->GetDeleteAction()) || !is_default_action(fk->GetUpdateAction()) ||
      fk->GetMatchType() != parser::FKConstrMatchType::SIMPLE) {
    throw std::runtime_error("FOREIGN KEY actions / MATCH FULL are not supported");
  }
}

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::CreateTableStatement> op) {

  OPTIMIZER_LOG_TRACE("Transforming CreateStatement to operators ...");
  transaction::TransactionContext &txn_context = catalog_->GetTxn();

  auto info = txn_context.Arena().New<catalog::CreateTableInfo>(
      catalog_->GetCatalogName(), op->GetNamespaceName(), op->GetTableName());
  catalog::ColumnList columns;
  for (const auto &col : op->GetColumns()) {
    columns.AddColumn({col->GetColumnName(), col->GetValueType()});
  }
  info->columns = std::move(columns);

  std::vector<std::unique_ptr<catalog::Constraint>> constraints;
  const auto cols = op->GetColumns();

  for (const auto fk : op->GetForeignKeys()) {
    ValidateFkActionType(fk);

    catalog::ForeignKeyInfo fk_info;
    fk_info.schema = fk->GetSinkNamespace();
    fk_info.table = fk->GetSinkTable();
    const bool self_ref =
        fk_info.table == op->GetTableName() && fk_info.schema == op->GetNamespaceName();
    fk_info.type = self_ref ? catalog::ForeignKeyType::FK_TYPE_SELF_REFERENCE_TABLE
                            : catalog::ForeignKeyType::FK_TYPE_FOREIGN_KEY_TABLE;

    const std::vector<Identifier> &fk_columns = fk->GetSources();
    const std::vector<Identifier> &pk_columns = fk->GetSinks();
    fk_info.fk_keys = fk->GetForeignIds();
    fk_info.pk_keys = fk->GetPrimaryIds();

    auto cons = std::make_unique<catalog::ForeignKeyConstraint>(pk_columns, fk_columns, fk_info);
    info->constraints.push_back(std::move(cons));
  }

  for (const auto &pk : op->GetPrimaryKeys()) {
    auto cons = std::make_unique<catalog::UniqueConstraint>(pk, true);
    info->constraints.push_back(std::move(cons));
  }

  for (const auto &uq : op->GetUniqueKeys()) {
    auto cons = std::make_unique<catalog::UniqueConstraint>(uq, false);
    info->constraints.push_back(std::move(cons));
  }

  // TODO
  //  for (const auto &col : op->GetColumns()) {
  //    auto cons = std::make_unique<catalog::NotNullConstraint>(col->IsNullable()...);
  //    info->constraints.push_back(std::move(cons));
  //  }

  // for (const auto check : op->GetChecks()) {
  //   auto cons = std::make_unique<catalog::CheckConstraint>(check);
  //   info->constraints.push_back(std::move(cons));
  // }

  // TODO operator created using make is leaking memory
  auto node = LogicalCreateTable::Make(ManagedPointer(info), arena_);
  output_expr_ =
      std::make_unique<OperatorNode>(node, std::vector<std::unique_ptr<AbstractOptimizerNode>>{});
}

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::SelectStatement> op) {

  OPTIMIZER_LOG_TRACE("Transforming SelectStatement to operators ...");

  if (op->GetSelectTable() != nullptr) {
    // SELECT with FROM
    // op->GetSelectTable()->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
  } else {
    // SELECT without FROM
    auto node = LogicalGet::Make(arena_);
    output_expr_ =
        std::make_unique<OperatorNode>(node, std::vector<std::unique_ptr<AbstractOptimizerNode>>{});
  }

  if (op->GetSelectCondition() != nullptr) {}
}

} // namespace db7::optimizer