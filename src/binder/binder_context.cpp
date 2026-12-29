#include "binder/binder_context.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/entries/table_catalog_entry_base.hpp"
#include "catalog/objects/column_list.hpp"
#include "parser/create_statements/create_statement.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/table_star_expression.hpp"
#include "parser/parse_result.hpp"

#include <fmt/format.h>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace db7::binder {

// Columns of a subquery have no oid in the catalog: they use their position in its SELECT list.
static catalog::col_oid_t NestedColumnOid(const size_t position) {
  return catalog::MakeTempOid<catalog::col_oid_t>(position);
}

void BinderContext::AddRegularTable(const ManagedPointer<catalog::CatalogAccessor> catalog,
                                    ManagedPointer<parser::TableRef> table_ref) {
  AddRegularTable(catalog, table_ref->GetNamespaceName(), table_ref->GetTableName(),
                  table_ref->GetAlias().GetName());
}

void BinderContext::AddRegularTable(const ManagedPointer<catalog::CatalogAccessor> catalog,
                                    const Identifier &namespace_name, const Identifier &table_name,
                                    const Identifier &table_alias) {
  auto schema = catalog->GetNamespace(namespace_name);
  if (!schema) {
    throw BINDER_EXCEPTION(
        fmt::format("schema \"{}\" does not exist", namespace_name.GetIdentifierName()),
        ErrorCode::ERRCODE_INVALID_SCHEMA_NAME);
  }

  auto table = catalog->GetTable(*schema, table_name);
  if (!table) {
    throw BINDER_EXCEPTION(
        fmt::format("relation \"{}\" does not exist", table_name.GetIdentifierName()),
        ErrorCode::ERRCODE_UNDEFINED_TABLE);
  }
  ManagedPointer<catalog::TableCatalogEntryBase> tbl_entry = ManagedPointer(&*table);

  if (nested_table_alias_map_.count(table_alias) > 0 ||
      regular_table_alias_map_.count(table_alias) > 0) {
    throw BINDER_EXCEPTION(fmt::format("Duplicate alias \"{}\"", table_alias.GetIdentifierName()),
                           ErrorCode::ERRCODE_DUPLICATE_ALIAS);
  }
  regular_table_alias_map_.emplace(table_alias, tbl_entry);
  from_order_.push_back(table_alias);
}

void BinderContext::AddNestedTable(
    const Identifier &table_alias,
    const std::vector<ManagedPointer<parser::AbstractExpression>> &select_list,
    const std::vector<parser::AliasType> &col_aliases) {
  if (regular_table_alias_map_.count(table_alias) > 0 ||
      nested_table_alias_map_.count(table_alias) > 0) {
    throw BINDER_EXCEPTION(fmt::format("Duplicate alias \"{}\"", table_alias.GetIdentifierName()),
                           ErrorCode::ERRCODE_DUPLICATE_ALIAS);
  }

  // Every column is kept, also when it has no name or the same name as another one: SELECT * must
  // return all of them, in this order.
  std::vector<NestedColumn> columns;
  columns.reserve(select_list.size());
  for (size_t i = 0; i < select_list.size(); i++) {
    const auto &expr = select_list[i];
    Identifier name;
    if (i < col_aliases.size()) {
      name = col_aliases[i].GetName();
    } else if (!expr->GetAliasName().empty()) {
      name = expr->GetAlias().GetName();
    } else if (expr->GetExpressionType() == parser::ExpressionType::COLUMN_VALUE) {
      name = expr.CastManagedPointerTo<parser::ColumnValueExpression>()->GetColumnName();
    }
    columns.push_back({name, expr->GetReturnValueType()});
  }
  nested_table_alias_map_[table_alias] = std::move(columns);
  from_order_.push_back(table_alias);
}

void BinderContext::AddCTETable(
    const Identifier &table_name,
    const std::vector<ManagedPointer<parser::AbstractExpression>> &select_list,
    const std::vector<parser::AliasType> &col_aliases) {
  if (nested_table_alias_map_.find(table_name) != nested_table_alias_map_.end()) {
    throw BINDER_EXCEPTION("Duplicate CTE table definition", ErrorCode::ERRCODE_DUPLICATE_TABLE);
  }
  std::vector<NestedColumn> columns;
  columns.reserve(col_aliases.size());
  for (std::size_t i = 0; i < col_aliases.size(); i++) {
    DB7_ASSERT(select_list[i]->GetReturnValueType() != SqlType(), "CTE column type not resolved");
    columns.push_back({col_aliases[i].GetName(), select_list[i]->GetReturnValueType()});
  }

  // Not in from_order_ yet: WITH only defines the table, AddCTETableAlias puts it in FROM.
  nested_table_alias_map_[table_name] = std::move(columns);
}

void BinderContext::AddCTETableAlias(const Identifier &cte_table_name,
                                     const Identifier &table_alias) {
  if (cte_table_name == table_alias && nested_table_alias_map_.count(table_alias) > 0) {
    from_order_.push_back(table_alias);
    return;
  }

  if (regular_table_alias_map_.count(table_alias) > 0 ||
      nested_table_alias_map_.count(table_alias) > 0) {
    throw BINDER_EXCEPTION(fmt::format("Duplicate alias \"{}\"", table_alias.GetIdentifierName()),
                           ErrorCode::ERRCODE_DUPLICATE_ALIAS);
  }

  // Find schema for CTE table in nested_table_map in this context or previous contexts
  auto current_context = ManagedPointer(this);
  while (current_context != nullptr) {
    auto iter = current_context->nested_table_alias_map_.find(cte_table_name);
    if (iter != current_context->nested_table_alias_map_.end()) {
      // Copy schema for CTE table for this alias. The copy comes first: adding the alias can
      // rehash the map that iter points into.
      auto columns = iter->second;
      nested_table_alias_map_[table_alias] = std::move(columns);
      from_order_.push_back(table_alias);
      break;
    }
    current_context = current_context->GetUpperContext();
  }

  if (nested_table_alias_map_.count(table_alias) == 0) {
    throw BINDER_EXCEPTION(
        fmt::format("CTE table not in nested alias map {}", cte_table_name.GetIdentifierName()),
        ErrorCode::ERRCODE_UNDEFINED_TABLE);
  }
}

void BinderContext::AddNewTable(
    const Identifier &new_table_name,
    const std::vector<ManagedPointer<parser::ColumnDefinition>> &new_columns) {
  if (regular_table_alias_map_.count(new_table_name) > 0 ||
      nested_table_alias_map_.count(new_table_name) > 0) {
    throw BINDER_EXCEPTION(
        fmt::format("Duplicate alias \"{}\"", new_table_name.GetIdentifierName()),
        ErrorCode::ERRCODE_DUPLICATE_ALIAS);
  }

  std::vector<NestedColumn> columns;
  columns.reserve(new_columns.size());
  for (const auto &col : new_columns) {
    columns.push_back({col->GetColumnName(), col->GetValueType()});
  }
  nested_table_alias_map_[new_table_name] = std::move(columns);
}

bool BinderContext::ColumnInSchema(const ManagedPointer<catalog::TableCatalogEntryBase> entry,
                                   const Identifier &col_name) {
  return entry->GetColumns().ExistsColumn(col_name);
}

void BinderContext::SetColumnPosTuple(const ManagedPointer<catalog::CatalogAccessor> catalog,
                                      const Identifier &col_name,
                                      ManagedPointer<catalog::TableCatalogEntryBase> table,
                                      ManagedPointer<parser::ColumnValueExpression> expr) {
  const catalog::CatalogColumnDefinition &column_obj = table->GetColumns().GetColumn(col_name);
  expr->SetDatabaseOID(catalog->GetDatabaseOid());
  expr->SetTableOID(table->oid);
  expr->SetColumnOID(column_obj.GetColumnId());
  expr->SetColumnName(col_name);
  expr->SetReturnValueType(column_obj.GetType());
}

void BinderContext::SetTableName(ManagedPointer<parser::ColumnValueExpression> expr,
                                 ManagedPointer<parser::SelectStatement> node) {
  // In the case of FROM-less queries, we do not need to set table names on expressions
  if (node->GetSelectTable() != nullptr) {
    auto type = node->GetSelectTable()->GetTableReferenceType();
    if (type == parser::TableReferenceType::NAME || type == parser::TableReferenceType::SELECT) {
      const auto &table_alias = node->GetSelectTable()->GetAlias();
      auto expr_table_alias = expr->GetAlias();
      if (expr_table_alias.Empty()) {
        expr->SetTableAlias(table_alias);
      } else if (expr_table_alias != table_alias) {
        throw BINDER_EXCEPTION(fmt::format("missing FROM-clause entry for table \"{}\"",
                                           expr_table_alias.GetName().GetIdentifierName()),
                               ErrorCode::ERRCODE_UNDEFINED_TABLE);
      }
    }
  }
}

bool BinderContext::SetColumnPosTuple(const ManagedPointer<catalog::CatalogAccessor> catalog,
                                      ManagedPointer<parser::ColumnValueExpression> expr) {
  // Identifier compares case-insensitively, so the lookups below need no lower-casing.
  const Identifier &col_name = expr->GetColumnName();

  bool find_matched = false;
  auto current_context = ManagedPointer(this);
  while (current_context != nullptr) {
    // Check regular table
    for (auto &entry : current_context->regular_table_alias_map_) {
      bool get_matched = ColumnInSchema(entry.second, col_name);
      if (get_matched) {
        if (!find_matched) {
          // First match
          find_matched = true;
          SetColumnPosTuple(catalog, col_name, entry.second, expr);
          auto &table_name = entry.first;
          auto table_alias = current_context->GetOrCreateTableAlias(table_name);
          expr->SetTableAlias(table_alias);
        } else {
          throw BINDER_EXCEPTION(
              fmt::format("Ambiguous column name \"{}\"", col_name.GetIdentifierName()),
              ErrorCode::ERRCODE_AMBIGUOUS_COLUMN);
        }
      }
    }
    // Check nested table
    for (const auto &[table_name, columns] : current_context->nested_table_alias_map_) {
      const auto position = FindNestedColumn(columns, col_name);
      if (!position.has_value()) continue;
      if (find_matched) {
        throw BINDER_EXCEPTION(
            fmt::format("Ambiguous column name \"{}\"", col_name.GetIdentifierName()),
            ErrorCode::ERRCODE_AMBIGUOUS_COLUMN);
      }
      find_matched = true;
      expr->SetTableAlias(current_context->GetOrCreateTableAlias(table_name));
      expr->SetReturnValueType(columns[*position].type);
      expr->SetColumnOID(NestedColumnOid(*position));
    }
    if (find_matched) {
      expr->SetDepth(current_context->depth_);
      return true;
    }
    current_context = current_context->GetUpperContext();
  }
  return false;
}

bool BinderContext::HasTableAlias(const Identifier &alias_name) {
  return table_alias_name_to_type_map_.count(alias_name) > 0;
}

parser::AliasType &BinderContext::GetTableAlias(const Identifier &alias_name) {
  return table_alias_name_to_type_map_[alias_name];
}

parser::AliasType BinderContext::GetOrCreateTableAlias(const Identifier &alias_name) {
  /*
   * When binding a SELECT statement we would have saved the table alias of a TableRef with it's
   * unique serial number so we return that. For other query types such as UPDATE and DELETE we do
   * not have an alias saved so we just make a new one using the table name.
   */
  auto iter = table_alias_name_to_type_map_.find(alias_name);
  if (iter != table_alias_name_to_type_map_.end()) { return iter->second; }
  return parser::AliasType(alias_name);
}

bool BinderContext::GetRegularTableObj(const Identifier &alias,
                                       ManagedPointer<parser::ColumnValueExpression> expr,
                                       ManagedPointer<catalog::TableCatalogEntryBase> &table) {
  auto current_context = ManagedPointer(this);
  while (current_context != nullptr) {
    auto iter = current_context->regular_table_alias_map_.find(alias);
    if (iter != current_context->regular_table_alias_map_.end()) {
      table = iter->second;
      expr->SetDepth(current_context->depth_);
      return true;
    }
    // A subquery with this alias hides the tables of the outer queries.
    if (current_context->nested_table_alias_map_.count(alias) > 0) return false;
    current_context = current_context->GetUpperContext();
  }
  return false;
}

bool BinderContext::CheckNestedTableColumn(const parser::AliasType &alias,
                                           const Identifier &col_name,
                                           ManagedPointer<parser::ColumnValueExpression> expr) {
  auto current_context = ManagedPointer(this);
  while (current_context != nullptr) {
    auto iter = current_context->nested_table_alias_map_.find(alias.GetName());
    if (iter != current_context->nested_table_alias_map_.end()) {
      const auto &columns = iter->second;
      const auto position = FindNestedColumn(columns, col_name);
      if (!position.has_value()) {
        throw BINDER_EXCEPTION(
            fmt::format("Cannot find column \"{}\"", col_name.GetIdentifierName()),
            ErrorCode::ERRCODE_UNDEFINED_COLUMN);
      }
      expr->SetReturnValueType(columns[*position].type);
      expr->SetDepth(current_context->depth_);
      expr->SetColumnName(col_name);
      expr->SetColumnOID(NestedColumnOid(*position));
      return true;
    }
    current_context = current_context->GetUpperContext();
  }
  return false;
}

void BinderContext::GenerateAllColumnExpressions(
    const ManagedPointer<catalog::CatalogAccessor> catalog,
    ManagedPointer<parser::TableStarExpression> table_star,
    ManagedPointer<parser::ParseResult> parse_result,
    ManagedPointer<std::vector<ManagedPointer<parser::AbstractExpression>>> exprs) {
  const bool target_specified = table_star->IsTargetTableSpecified();

  const auto add_column = [&](std::unique_ptr<parser::ColumnValueExpression> column) {
    exprs->push_back(ManagedPointer<parser::AbstractExpression>(column.get()));
    parse_result->AddExpression(std::move(column));
  };

  bool target_found = false;
  for (const auto &name : from_order_) {
    if (target_specified && name != table_star->GetTargetTable()) continue;
    target_found = true;
    const auto table_alias = GetOrCreateTableAlias(name);

    if (const auto regular = regular_table_alias_map_.find(name);
        regular != regular_table_alias_map_.end()) {
      const auto table = regular->second;
      for (const auto &col : table->GetColumns()) {
        auto column =
            std::make_unique<parser::ColumnValueExpression>(table_alias, Identifier(col.GetName()));
        column->SetReturnValueType(col.GetType());
        column->DeriveExpressionName();
        column->SetDatabaseOID(catalog->GetDatabaseOid());
        column->SetTableOID(table->oid);
        column->SetColumnOID(col.GetColumnId());
        column->SetDepth(depth_);
        add_column(std::move(column));
      }
      continue;
    }

    // A subquery. Its columns have no table oid, so that stays invalid.
    const auto &columns = nested_table_alias_map_.at(name);
    for (size_t i = 0; i < columns.size(); i++) {
      auto column = std::make_unique<parser::ColumnValueExpression>(table_alias, columns[i].name);
      column->SetReturnValueType(columns[i].type);
      column->DeriveExpressionName();
      column->SetColumnOID(NestedColumnOid(i));
      column->SetDepth(depth_);
      add_column(std::move(column));
    }
  }

  if (target_specified && !target_found) {
    throw BINDER_EXCEPTION(
        fmt::format("Invalid table reference {}", table_star->GetTargetTable().GetIdentifierName()),
        ErrorCode::ERRCODE_UNDEFINED_TABLE);
  }
}

ManagedPointer<catalog::TableCatalogEntryBase>
BinderContext::GetTableMapping(const Identifier &table_name) {
  auto iter = regular_table_alias_map_.find(table_name);
  if (iter == regular_table_alias_map_.end()) { return nullptr; }
  return iter->second;
}

void BinderContext::AddTableAliasMapping(const Identifier &alias_name,
                                         const parser::AliasType &alias_type) {
  table_alias_name_to_type_map_[alias_name] = alias_type;
}

parser::AliasType BinderContext::FindTableAlias(const Identifier &alias_name) {
  /*
   * When binding a SELECT statement we would have saved the table alias of a TableRef with it's
   * unique serial number so we return that when we find it. For other query types such as UPDATE
   * and DELETE we do not have an alias saved so we just make a new one using the table name once
   * we've searched through all contexts.
   */
  auto current_context = ManagedPointer(this);
  while (current_context != nullptr) {
    auto iter = current_context->table_alias_name_to_type_map_.find(alias_name);
    if (iter != current_context->table_alias_name_to_type_map_.end()) { return iter->second; }
    current_context = current_context->GetUpperContext();
  }
  return parser::AliasType(alias_name);
}

void BinderContext::CheckNotHidden(ManagedPointer<parser::ColumnValueExpression> expr) {
  auto owner = ManagedPointer(this); // the query that has the table in its FROM
  while (owner->depth_ > expr->GetDepth()) owner = owner->GetUpperContext();

  const Identifier table = expr->GetTableAlias().GetName();
  for (const auto &[begin, end] : owner->hidden_tables_) {
    for (size_t i = begin; i < end; i++) {
      if (owner->from_order_[i] != table) continue;
      throw BINDER_EXCEPTION(fmt::format("invalid reference to FROM-clause entry for table \"{}\"",
                                         table.GetIdentifierName()),
                             ErrorCode::ERRCODE_UNDEFINED_TABLE);
    }
  }
}

void BinderContext::AddOuterColumn(ManagedPointer<parser::ColumnValueExpression> column) {
  const int owner = column->GetDepth();
  if (owner >= depth_) return; // one of this query's own columns
  auto query = ManagedPointer(this);
  while (query->depth_ > owner + 1) query = query->GetUpperContext();

  for (const auto &c : query->outer_columns_) {
    if (c.table == column->GetTableAlias() && c.column == column->GetColumnOid()) return;
  }
  query->outer_columns_.push_back(
      {column->GetTableAlias(), column->GetColumnOid(), column->GetReturnValueType()});
}

// The position of the column with this name, or nullopt. Throws if there is more than one.
std::optional<size_t> BinderContext::FindNestedColumn(const std::vector<NestedColumn> &columns,
                                                      const Identifier &name) {
  std::optional<size_t> found;
  for (size_t i = 0; i < columns.size(); i++) {
    if (columns[i].name != name) continue;
    if (found.has_value()) {
      throw BINDER_EXCEPTION(fmt::format("Ambiguous column name \"{}\"", name.GetIdentifierName()),
                             ErrorCode::ERRCODE_AMBIGUOUS_COLUMN);
    }
    found = i;
  }
  return found;
}

} // namespace db7::binder