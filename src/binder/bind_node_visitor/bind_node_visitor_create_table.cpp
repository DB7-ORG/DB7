#include "binder/bind_node_visitor.hpp"
#include "binder/binder_context.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/constraints/constraint.hpp"
#include "catalog/constraints/unique_constraint.hpp"
#include "catalog/entries/table_catalog_entry_base.hpp"
#include "parser/create_statements/create_table_statement.hpp"
#include "shared/error/error_code.hpp"
#include "shared/error/exception.hpp"

namespace db7::binder {

static ManagedPointer<parser::ColumnDefinition>
FindColumn(const std::vector<ManagedPointer<parser::ColumnDefinition>> &columns,
           const Identifier &name) {
  for (const auto col : columns) {
    if (col->GetColumnName() == name) { return col; }
  }
  return ManagedPointer<parser::ColumnDefinition>(nullptr);
}

static bool Contains(const std::vector<Identifier> &list, const Identifier &name) {
  for (const auto &item : list) {
    if (item == name) { return true; }
  }
  return false;
}

/** Returns the first name that appears twice in `names`, or nullptr if there is none. */
static const Identifier *FindDuplicate(const std::vector<Identifier> &names) {
  for (size_t i = 0; i < names.size(); i++) {
    for (size_t j = i + 1; j < names.size(); j++) {
      if (names[i] == names[j]) { return &names[i]; }
    }
  }
  return nullptr;
}

/**
 * A key is a list of columns that together are unique:
 * the PRIMARY KEY, or a UNIQUE constraint.
 */
using Key = std::vector<Identifier>;

/**
 * Returns true if `columns` are exactly the columns of `key`, in any order.
 *   key (a, b)  vs  columns (b, a)     -> true
 *   key (a, b)  vs  columns (a)        -> false  (only part of the key)
 *   key (a, b)  vs  columns (a, b, c)  -> false  (more than the key)
 * Both lists must be free of duplicates (checked before this is called).
 */
static bool IsSameColumnSet(const Key &key, const std::vector<Identifier> &columns) {
  if (key.size() != columns.size()) { return false; }
  for (const auto &col : columns) {
    if (!Contains(key, col)) { return false; }
  }
  return true;
}

static std::vector<Key> GetKeysOfNewTable(ManagedPointer<parser::CreateTableStatement> node) {
  std::vector<Key> keys;

  // Table-level PRIMARY (a, b): each one is a key.
  for (const auto &primary_key : node->GetPrimaryKeys()) { keys.push_back(primary_key); }

  // Table-level UNIQUE (a, b): each one is a key.
  for (const auto &unique_key : node->GetUniqueKeys()) { keys.push_back(unique_key); }

  return keys;
}

/** No two columns may have the same name. */
static void
ValidateColumnDuplicates(const std::vector<ManagedPointer<parser::ColumnDefinition>> &columns) {
  for (size_t i = 0; i < columns.size(); i++) {
    for (size_t j = i + 1; j < columns.size(); j++) {
      if (columns[i]->GetColumnName() == columns[j]->GetColumnName()) {
        throw BINDER_EXCEPTION(fmt::format("column \"{}\" specified more than once",
                                           columns[i]->GetColumnName().GetIdentifierName()),
                               ErrorCode::ERRCODE_DUPLICATE_COLUMN);
      }
    }
  }
}

/** Every column in `key` exists, and none is listed twice. `kind` is only used in the message. */
static void ValidateKeyColumns(const std::vector<ManagedPointer<parser::ColumnDefinition>> &columns,
                               const Key &key, std::string_view kind) {
  for (const auto &name : key) {
    if (FindColumn(columns, name) == nullptr) {
      throw BINDER_EXCEPTION(
          fmt::format("column \"{}\" named in key does not exist", name.GetIdentifierName()),
          ErrorCode::ERRCODE_UNDEFINED_COLUMN);
    }
  }
  if (const auto *dup = FindDuplicate(key)) {
    throw BINDER_EXCEPTION(
        fmt::format("column \"{}\" appears twice in {} constraint", dup->GetIdentifierName(), kind),
        ErrorCode::ERRCODE_DUPLICATE_COLUMN);
  }
}

/** Every table-level UNIQUE (a, b) names existing columns, each only once. */
static void ValidateUniqueKeys(ManagedPointer<parser::CreateTableStatement> node) {
  const auto columns = node->GetColumns();
  for (const auto &key : node->GetUniqueKeys()) { ValidateKeyColumns(columns, key, "unique"); }
}

static std::vector<Key> GetKeysOfExistingTable(const catalog::TableCatalogEntryBase &table) {
  std::vector<Key> keys;
  for (const auto &constraint : table.GetConstraints()) {
    if (constraint->type != catalog::ConstraintType::UNIQUE) { continue; }
    const auto &unique = constraint->Cast<catalog::UniqueConstraint>();
    keys.push_back(unique.GetColumnNames()); // PK and UNIQUE are both stored this way
  }
  return keys;
}

struct BoundColumn {
  column_t id;
  SqlType type;
};

static std::optional<BoundColumn> FindBoundColumn(const BindNodeVisitor::ColumnDefs &columns,
                                                  const Identifier &name) {
  for (column_t i = 0; i < columns.size(); i++) {
    if (columns[i]->GetColumnName() == name) return BoundColumn{i, columns[i]->GetValueType()};
  }
  return std::nullopt;
}

static std::optional<BoundColumn> FindBoundColumn(const catalog::TableCatalogEntryBase &table,
                                                  const Identifier &name) {
  const auto &columns = table.GetColumns();
  const auto col = columns.TryGetColumn(name);
  if (!col) return std::nullopt;
  return BoundColumn{col->GetColumnId(), col->GetType()};
}

/**
 * Works for both the new table and an existing one.
 * NOTE: T in this case can be either:
 *    - catalog::TableCatalogEntryBase
 *    - BindNodeVisitor::ColumnDefs
 * It will dispatch the correct method for both
 */
template <typename T>
static std::vector<BoundColumn> BindFkColumns(const T &t, const std::vector<Identifier> &names) {
  std::vector<BoundColumn> result;
  result.reserve(names.size());
  for (const auto &name : names) {
    const auto col = FindBoundColumn(t, name);
    if (!col) {
      throw BINDER_EXCEPTION(
          fmt::format("column \"{}\" referenced in foreign key constraint does not exist",
                      name.GetIdentifierName()),
          ErrorCode::ERRCODE_UNDEFINED_COLUMN);
    }
    result.push_back(*col);
  }
  return result;
}

/** The only catalog access for a foreign key. Throws if the schema or table is missing. */
const catalog::TableCatalogEntryBase &
BindNodeVisitor::GetReferencedTable(ManagedPointer<parser::ForeignKeyDefinition> fk) {
  auto ns = catalog_->GetNamespace(fk->GetSinkNamespace());
  if (!ns) {
    throw BINDER_EXCEPTION(
        fmt::format("schema \"{}\" does not exist", fk->GetSinkNamespace().GetIdentifierName()),
        ErrorCode::ERRCODE_INVALID_SCHEMA_NAME);
  }
  const auto table = catalog_->GetTable(*ns, fk->GetSinkTable());
  if (!table) {
    throw BINDER_EXCEPTION(
        fmt::format("relation \"{}\" does not exist", fk->GetSinkTable().GetIdentifierName()),
        ErrorCode::ERRCODE_UNDEFINED_TABLE);
  }
  return *table; // assumes GetTable returns a non-owning pointer into the catalog
}

void BindNodeVisitor::BindForeignKey(ManagedPointer<parser::CreateTableStatement> node,
                                     const ColumnDefs &columns,
                                     ManagedPointer<parser::ForeignKeyDefinition> fk) {
  // sets DEFAULT_SCHEMA if namespace is empty
  fk->SetDefaultSinkNamespaceIfEmpty();

  // 1. Find the referenced table. nullptr means the table being created.
  const bool self_ref = fk->GetSinkTable() == node->GetTableName() &&
                        fk->GetSinkNamespace() == node->GetNamespaceName();
  const catalog::TableCatalogEntryBase *parent = self_ref ? nullptr : &GetReferencedTable(fk);

  const auto &src = fk->GetSources();
  const auto &ref = fk->GetSinks();

  // 2. Check the shape of the lists.
  if (src.size() != ref.size()) {
    throw BINDER_EXCEPTION("number of referencing and referenced columns for foreign key disagree",
                           ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);
  }
  if (FindDuplicate(ref) != nullptr) {
    throw BINDER_EXCEPTION("foreign key referenced-columns list must not contain duplicates",
                           ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);
  }

  // 3. Resolve names to ids and types, once per column.
  const auto src_cols = BindFkColumns(columns, src);
  const auto ref_cols = self_ref ? BindFkColumns(columns, ref) : BindFkColumns(*parent, ref);

  // 4. The referenced columns must be exactly a PRIMARY KEY or UNIQUE key.
  const auto keys = self_ref ? GetKeysOfNewTable(node) : GetKeysOfExistingTable(*parent);
  if (std::none_of(keys.begin(), keys.end(),
                   [&](const Key &key) { return IsSameColumnSet(key, ref); })) {
    throw BINDER_EXCEPTION(
        fmt::format("there is no unique constraint matching given keys for referenced table \"{}\"",
                    fk->GetSinkTable().GetIdentifierName()),
        ErrorCode::ERRCODE_INVALID_FOREIGN_KEY);
  }

  // 5. Types must match pairwise. Collect the ids on the way.
  std::vector<column_t> fk_ids, pk_ids;
  for (size_t i = 0; i < src_cols.size(); i++) {
    if (!SqlType::SameType(src_cols[i].type, ref_cols[i].type)) {
      throw BINDER_EXCEPTION(
          fmt::format("foreign key column \"{}\" type does not match referenced column \"{}\"",
                      src[i].GetIdentifierName(), ref[i].GetIdentifierName()),
          ErrorCode::ERRCODE_DATATYPE_MISMATCH);
    }
    fk_ids.push_back(src_cols[i].id);
    pk_ids.push_back(ref_cols[i].id);
  }

  // 6. Everything is valid: store the result.
  fk->SetResolvedColumns(std::move(fk_ids), std::move(pk_ids));
}

static void ValidatePrimaryKey(ManagedPointer<parser::CreateTableStatement> node) {
  const auto &primary_keys = node->GetPrimaryKeys();
  if (primary_keys.empty()) { return; } // a primary key is optional

  if (primary_keys.size() > 1) {
    throw BINDER_EXCEPTION(fmt::format("multiple primary keys for table \"{}\" are not allowed",
                                       node->GetTableName().GetIdentifierName()),
                           ErrorCode::ERRCODE_INVALID_TABLE_DEFINITION);
  }

  const auto columns = node->GetColumns();
  const auto &key = primary_keys.front();
  ValidateKeyColumns(columns, key, "primary key");

  for (const auto &name : key) { FindColumn(columns, name)->SetNotNull(); }
}

bool BindNodeVisitor::CheckTableDoesntExist(ManagedPointer<parser::CreateTableStatement> node) {

  // ValidateDatabaseName(node->GetDatabaseName());

  auto ns = catalog_->GetNamespace(node->GetNamespaceName());
  if (!ns) {
    throw BINDER_EXCEPTION(
        fmt::format("schema \"{}\" does not exist", node->GetNamespaceName().GetIdentifierName()),
        ErrorCode::ERRCODE_INVALID_SCHEMA_NAME);
  }

  if (catalog_->GetTable(*ns, node->GetTableName())) {
    if (node->IsIfNotExists()) {
      context_ = context_->GetUpperContext();
      return false;
    }
    throw BINDER_EXCEPTION(
        fmt::format("relation \"{}\" already exists", node->GetTableName().GetIdentifierName()),
        ErrorCode::ERRCODE_DUPLICATE_TABLE);
  }

  return true;
}

static void CheckDefaultContents(ManagedPointer<parser::AbstractExpression> expr) {
  using parser::ExpressionType; // adjust the namespace to yours
  switch (expr->GetExpressionType()) {
  case ExpressionType::COLUMN_VALUE:
    throw BINDER_EXCEPTION("cannot use column reference in DEFAULT expression",
                           ErrorCode::ERRCODE_INVALID_COLUMN_REFERENCE);
  case ExpressionType::ROW_SUBQUERY:
    throw BINDER_EXCEPTION("cannot use subquery in DEFAULT expression",
                           ErrorCode::ERRCODE_FEATURE_NOT_SUPPORTED);
  case ExpressionType::AGGREGATE_COUNT:
  case ExpressionType::AGGREGATE_SUM:
  case ExpressionType::AGGREGATE_MIN:
  case ExpressionType::AGGREGATE_MAX:
  case ExpressionType::AGGREGATE_AVG:
    throw BINDER_EXCEPTION("aggregate functions are not allowed in DEFAULT expressions",
                           ErrorCode::ERRCODE_GROUPING_ERROR);
  default: break;
  }
  for (const auto &child : expr->GetChildren()) { CheckDefaultContents(child); }
}

/** @param where "check constraint" or "DEFAULT expression", used in the message */
static void RejectSubqueriesAndAggregates(ManagedPointer<parser::AbstractExpression> expr,
                                          std::string_view where) {
  using parser::ExpressionType;
  switch (expr->GetExpressionType()) {
  case ExpressionType::ROW_SUBQUERY:
    throw BINDER_EXCEPTION(fmt::format("cannot use subquery in {}", where),
                           ErrorCode::ERRCODE_FEATURE_NOT_SUPPORTED);
  case ExpressionType::AGGREGATE_COUNT:
  case ExpressionType::AGGREGATE_SUM:
  case ExpressionType::AGGREGATE_MIN:
  case ExpressionType::AGGREGATE_MAX:
  case ExpressionType::AGGREGATE_AVG:
    throw BINDER_EXCEPTION(fmt::format("aggregate functions are not allowed in {}s", where),
                           ErrorCode::ERRCODE_GROUPING_ERROR);
  default: break;
  }
  for (const auto &child : expr->GetChildren()) { RejectSubqueriesAndAggregates(child, where); }
}

static void CheckDefaultType(ManagedPointer<parser::ColumnDefinition> col) {
  const SqlType want = col->GetValueType();
  const SqlType have = col->GetDefaultExpression()->GetReturnValueType();

  if (have == want) { return; } // TODO must have matching types for now

  throw BINDER_EXCEPTION(
      fmt::format("column \"{}\" is of type {} but default expression is of type {}",
                  col->GetColumnName().GetIdentifierName(), SqlTypeName(want), SqlTypeName(have)),
      ErrorCode::ERRCODE_DATATYPE_MISMATCH);
}

static void ValidateCheckType(ManagedPointer<parser::AbstractExpression> check) {
  const SqlType type = check->GetReturnValueType();
  if (type.id == SqlTypeId::Boolean) { return; }
  throw BINDER_EXCEPTION(
      fmt::format("argument of CHECK must be type boolean, not type {}", SqlTypeName(type)),
      ErrorCode::ERRCODE_DATATYPE_MISMATCH);
}

void BindNodeVisitor::Visit(ManagedPointer<parser::CreateTableStatement> node) {
  BINDER_LOG_TRACE("Visiting CreateStatement ...");

  SqlNodeVisitor::Visit(node);

  DB7_ASSERT(context_ == nullptr, "CREATE should be a root (INSERT into CREATE?).");
  BinderContext context(nullptr);
  context_ = ManagedPointer(&context);

  DB7_ASSERT(node->GetCreateType() == parser::CreateStatement::CreateType::kTable, "invalid type");

  /** validates that database and namespace exist but table doesn't */
  if (!CheckTableDoesntExist(node)) { return; }

  /** validates no duplicates exist */
  ValidateColumnDuplicates(node->GetColumns());

  /** validates if there is correct amount of primary keys and checks if all key names exist */
  ValidatePrimaryKey(node);

  /** inserts table to context */
  context_->AddNewTable(node->GetTableName(), node->GetColumns());

  /** validate default expressions */
  for (const auto &col : node->GetColumns()) {
    if (col->GetDefaultExpression() == nullptr) { continue; }
    CheckDefaultContents(col->GetDefaultExpression());
    col->GetDefaultExpression()->Accept(
        ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    CheckDefaultType(col);
  }

  /** validate check expressions */
  for (const auto check : node->GetChecks()) {
    DB7_ASSERT(check != nullptr, "Parser cant generate nullptr for this");
    RejectSubqueriesAndAggregates(check, "check constraint");
    check->Accept(ManagedPointer(this).CastManagedPointerTo<SqlNodeVisitor>());
    ValidateCheckType(check);
  }

  /** validate unique keys */
  ValidateUniqueKeys(node);

  /** validate foreign keys (foreign keys are matched against keys) */
  const auto columns = node->GetColumns();
  for (const auto fk : node->GetForeignKeys()) { BindForeignKey(node, columns, fk); }

  context_ = context_->GetUpperContext();
}
} // namespace db7::binder