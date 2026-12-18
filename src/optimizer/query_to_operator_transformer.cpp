#include "optimizer/query_to_operator_transformer.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/constraints/foreign_key_constraint.hpp"
#include "catalog/constraints/unique_constraint.hpp"
#include "catalog/entries/table_catalog_entry.hpp"
#include "catalog/objects/create_table_info.hpp"
#include "optimizer/logical_operators.hpp"
#include "parser/create_statements/create_statement.hpp"
#include "parser/create_statements/create_table_statement.hpp"

#ifdef DB7_ENABLE_OPTIMIZER_TRACE
#define OPTIMIZER_LOG_TRACE(...) ::fmt::print(stderr, "[binder] {}\n", ::fmt::format(__VA_ARGS__))
#else
#define OPTIMIZER_LOG_TRACE(...)                                                                   \
  do {                                                                                             \
    if (false) { (void)::fmt::format(__VA_ARGS__); }                                               \
  } while (0)
#endif

namespace db7::optimizer {

QueryToOperatorTransformer::QueryToOperatorTransformer(
    ManagedPointer<catalog::CatalogAccessor> catalog,
    ManagedPointer<parser::ParseResult> parse_result)
    : catalog_(catalog), parse_result_(parse_result) {
  (void)parse_result_; // TODO remove later
}

column_t GetColumnIndex(std::vector<ManagedPointer<parser::ColumnDefinition>> &columns,
                        const Identifier &name) {
  for (column_t i = 0; i < columns.size(); i++) {
    if (columns[i]->GetColumnName() == name) return i;
  }
  throw BINDER_EXCEPTION("FOREIGN KEY references unknown column in table being created",
                         ErrorCode::ERRCODE_FDW_INVALID_COLUMN_NUMBER);
}

// TODO adjust after adding features
bool ValidateFkActionType(ManagedPointer<parser::ColumnDefinition> fk) {
  // auto is_default_action = [](parser::FKConstrActionType a) {
  //   return a == parser::FKConstrActionType::INVALID || a == parser::FKConstrActionType::NOACTION
  //   ||
  //          a == parser::FKConstrActionType::RESTRICT_;
  // };
  // if (!is_default_action(fk->GetForeignKeyDeleteAction()) ||
  //     !is_default_action(fk->GetForeignKeyUpdateAction()) ||
  //     fk->GetForeignKeyMatchType() != parser::FKConstrMatchType::SIMPLE) {
  //   throw std::runtime_error("FOREIGN KEY actions / MATCH FULL are not supported");
  // }
}

void QueryToOperatorTransformer::Visit(ManagedPointer<parser::CreateTableStatement> op) {

  // OPTIMIZER_LOG_TRACE("Transforming CreateStatement to operators ...");
  // auto create_type = op->GetCreateType();
  // std::unique_ptr<OperatorNode> create_expr;
  // transaction::TransactionContext &txn_context = catalog_->GetTxn();
  // switch (create_type) {
  // case parser::CreateStatement::kTable: {
  //   catalog::CreateTableInfo info(catalog_->GetCatalogName(), op->GetNamespaceName(),
  //                                 op->GetTableName());
  //   catalog::ColumnList columns;
  //   for (const auto &col : op->GetColumns()) {
  //     columns.AddColumn({col->GetColumnName(), col->GetValueType()});
  //   }
  //   info.columns = std::move(columns);

  //   std::vector<std::unique_ptr<catalog::Constraint>> constraints;
  //   const auto cols = op->GetColumns();

  //   for (const auto fk : op->GetForeignKeys()) {
  //     ValidateFkActionType(fk);

  //     catalog::ForeignKeyInfo fk_info;
  //     fk_info.schema = fk->GetForeignKeySinkNamespaceName();
  //     fk_info.table = fk->GetForeignKeySinkTableName();
  //     const bool self_ref =
  //         fk_info.table == op->GetTableName() && fk_info.schema == op->GetNamespaceName();
  //     fk_info.type = self_ref ? catalog::ForeignKeyType::FK_TYPE_SELF_REFERENCE_TABLE
  //                             : catalog::ForeignKeyType::FK_TYPE_FOREIGN_KEY_TABLE;

  //     std::vector<Identifier> fk_columns = fk->GetForeignKeySources();
  //     std::vector<Identifier> pk_columns = fk->GetForeignKeySinks();

  //     // TODO fk_columns and pk_columns should be filled by the binder

  //     for (const auto &name : fk_columns) {
  //       for (column_t i = 0; i < cols.size(); i++) {
  //         if (cols[i]->GetColumnName() == name) {
  //           fk_info.fk_keys.push_back(i);
  //           break;
  //         }
  //       }
  //     }
  //     if (self_ref) {
  //       for (const auto &name : pk_columns) {
  //         for (column_t i = 0; i < cols.size(); i++) {
  //           if (cols[i]->GetColumnName() == name) {
  //             fk_info.pk_keys.push_back(i);
  //             break;
  //           }
  //         }
  //       }
  //     } else {
  //       const auto &parent_columns =
  //           catalog_->GetTable(fk_info.schema, fk_info.table)->GetColumns();
  //       for (const auto &name : pk_columns) {
  //         fk_info.pk_keys.push_back(*parent_columns.TryGetColumnIndex(name)); // validated by
  //         binder
  //       }
  //     }
  //     DB7_ASSERT(fk_info.fk_keys.size() == fk_columns.size(), "unresolved FK source column");
  //     DB7_ASSERT(fk_info.pk_keys.size() == pk_columns.size(), "unresolved FK referenced column");

  //     auto cons = std::make_unique<catalog::ForeignKeyConstraint>(pk_columns, fk_columns,
  //     fk_info); info.constraints.push_back(std::move(cons));
  //   }

  //   // primary key (all columns flagged primary, together)
  //   std::vector<Identifier> pk;
  //   for (const auto col : cols) {
  //     if (col->IsPrimaryKey()) pk.push_back(col->GetColumnName());
  //   }
  //   if (!pk.empty()) {
  //     info.constraints.push_back(
  //         std::make_unique<catalog::UniqueConstraint>(std::move(pk), /*is_primary_key=*/true));
  //   }

  //   // column-level UNIQUE
  //   for (const auto col : cols) {
  //     if (col->IsUnique()) {
  //       info.constraints.push_back(std::make_unique<catalog::UniqueConstraint>(
  //           std::vector<Identifier>{col->GetColumnName()}, /*is_primary_key=*/false));
  //     }
  //   }

  //   // table-level UNIQUE (a, b)
  //   for (const auto &uk : op->GetUniqueKeys()) {
  //     info.constraints.push_back(
  //         std::make_unique<catalog::UniqueConstraint>(uk, /*is_primary_key=*/false));
  //   }

  //   auto node = LogicalCreateTable::Make(op->GetNamespaceName(), op->GetTableName(),
  //                                        op->GetColumns(), op->GetForeignKeys());
  //   create_expr = std::make_unique<OperatorNode>(
  //       std::move(node), std::vector<std::unique_ptr<AbstractOptimizerNode>>{}, &txn_context);
  //   break;
  // }
  // case parser::CreateStatement::kDatabase:
  // case parser::CreateStatement::kIndex:
  // case parser::CreateStatement::kTrigger:
  // case parser::CreateStatement::kSchema:
  // case parser::CreateStatement::kView: DB7_UNIMPLEMENTED(); break;
  // }
}
} // namespace db7::optimizer