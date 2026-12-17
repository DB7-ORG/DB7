#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "expressions/abstract_expression.hpp"
#include "parser_defs.hpp"
#include "select_statement.hpp"
#include "shared/types/sql_type_defs.hpp"
#include "sql_statement.hpp"

namespace db7::parser {

/**
 * ColumnDefinition represents the logical description of a table column.
 */
struct ColumnDefinition {
  // TODO(WAN): I really hate how everything is mashed together.
  // There were also a number of unused attributes e.g. primary_keys,
  // multi_unique... that were never used.

  /**
   * Column data types.
   */
  enum class DataType {
    INVALID,

    PRIMARY,
    FOREIGN,
    MULTIUNIQUE,

    CHAR,
    INT,
    INTEGER,
    TINYINT,
    SMALLINT,
    BIGINT,
    DOUBLE,
    FLOAT,
    DECIMAL,
    BOOLEAN,
    ADDRESS,
    DATE,
    TIMESTAMP,
    TEXT,

    VARCHAR,
    VARBINARY
  };

  /**
   * Foreign key constructor.
   * @param fk_sources foreign key sources
   * @param fk_sinks foreign key sinks
   * @param fk_sink_table_name foreign key sink table name
   * @param fk_sink_namespace_name foreign key sink namespace name, empty if unqualified
   * @param delete_action action to take upon deletion
   * @param update_action action to take upon update
   * @param match_type type of foreign key match
   */
  ColumnDefinition(std::vector<Identifier> fk_sources, std::vector<Identifier> fk_sinks,
                   Identifier fk_sink_table_name, Identifier fk_sink_namespace_name,
                   FKConstrActionType delete_action, FKConstrActionType update_action,
                   FKConstrMatchType match_type)
      : type_(DataType::FOREIGN), fk_sources_(std::move(fk_sources)),
        fk_sinks_(std::move(fk_sinks)), fk_sink_table_name_(std::move(fk_sink_table_name)),
        fk_sink_namespace_name_(std::move(fk_sink_namespace_name)),
        fk_delete_action_(delete_action), fk_update_action_(update_action),
        fk_match_type_(match_type) {}

  /**
   * Table column constructor.
   * @param name column name
   * @param type column type
   * @param is_primary is primary key
   * @param is_not_null is not nullable
   * @param is_unique is unique
   * @param default_expr default expression
   * @param check_expr check expression
   * @param type_modifier max length of varlen, or precision of decimal
   * (atttypmod)
   * @param precision DECIMAL precision (0 for other types)
   * @param scale DECIMAL scale (0 for other types)
   */
  ColumnDefinition(Identifier name, DataType type, bool is_primary, bool is_not_null,
                   bool is_unique, ManagedPointer<AbstractExpression> default_expr,
                   ManagedPointer<AbstractExpression> check_expr, int32_t type_modifier,
                   u8 precision = 0, u8 scale = 0)
      : name_(std::move(name)), type_(type), is_primary_(is_primary), is_not_null_(is_not_null),
        is_unique_(is_unique), default_expr_(default_expr), check_expr_(check_expr),
        type_modifier_(type_modifier), precision_(precision), scale_(scale) {}

  /**
   * @param str type string
   * @return data type
   */
  static DataType StrToDataType(const char *str) {
    DataType data_type;
    // Transform column type
    if ((strcmp(str, "int") == 0) || (strcmp(str, "int4") == 0)) {
      data_type = ColumnDefinition::DataType::INT;
    } else if (strcmp(str, "varchar") == 0) {
      data_type = ColumnDefinition::DataType::VARCHAR;
    } else if (strcmp(str, "int8") == 0) {
      data_type = ColumnDefinition::DataType::BIGINT;
    } else if (strcmp(str, "int2") == 0) {
      data_type = ColumnDefinition::DataType::SMALLINT;
    } else if (strcmp(str, "timestamp") == 0) {
      data_type = ColumnDefinition::DataType::TIMESTAMP;
    } else if (strcmp(str, "bool") == 0) {
      data_type = ColumnDefinition::DataType::BOOLEAN;
    } else if (strcmp(str, "bpchar") == 0) {
      data_type = ColumnDefinition::DataType::CHAR;
    } else if ((strcmp(str, "double") == 0) || (strcmp(str, "float8") == 0)) {
      data_type = ColumnDefinition::DataType::DOUBLE;
    } else if ((strcmp(str, "real") == 0) || (strcmp(str, "float4") == 0)) {
      data_type = ColumnDefinition::DataType::FLOAT;
    } else if (strcmp(str, "numeric") == 0) {
      data_type = ColumnDefinition::DataType::DECIMAL;
    } else if (strcmp(str, "text") == 0) {
      data_type = ColumnDefinition::DataType::TEXT;
    } else if (strcmp(str, "tinyint") == 0) {
      data_type = ColumnDefinition::DataType::TINYINT;
    } else if (strcmp(str, "varbinary") == 0) {
      data_type = ColumnDefinition::DataType::VARBINARY;
    } else if (strcmp(str, "date") == 0) {
      data_type = ColumnDefinition::DataType::DATE;
    } else {
      throw std::runtime_error("Unsupported datatype");
    }
    return data_type;
  }

  /**
   * @param str type name, as libpg_query reports it (lowercase)
   * @return the SQL type id
   */
  static SqlTypeId StrToValueType(std::string_view str) {
    if (str == "int" || str == "int4" || str == "integer") return SqlTypeId::Integer;
    if (str == "int8" || str == "bigint") return SqlTypeId::BigInt;
    if (str == "int2" || str == "smallint") return SqlTypeId::SmallInt;
    if (str == "tinyint") return SqlTypeId::TinyInt;

    if (str == "bool" || str == "boolean") return SqlTypeId::Boolean;

    // no 4-byte float type: REAL / FLOAT4 widen to DOUBLE (exact)
    if (str == "double" || str == "float8" || str == "real" || str == "float4")
      return SqlTypeId::Double;
    if (str == "numeric" || str == "decimal") return SqlTypeId::Decimal;

    if (str == "varchar" || str == "bpchar" || str == "text") return SqlTypeId::Varchar;
    if (str == "varbinary" || str == "bytea") return SqlTypeId::Varbinary;

    if (str == "date") return SqlTypeId::Date;
    if (str == "timestamp") return SqlTypeId::Timestamp;

    throw std::runtime_error("Unsupported datatype: " + std::string(str));
  }

  /**
   * @return the column's SQL type. Not validated here: the binder checks e.g.
   *         decimal precision and reports a proper error.
   */
  SqlType GetValueType() const {
    SqlType t{SqlTypeId::Invalid};

    switch (type_) {
    case DataType::INT:
    case DataType::INTEGER: t.id = SqlTypeId::Integer; break;
    case DataType::TINYINT: t.id = SqlTypeId::TinyInt; break;
    case DataType::SMALLINT: t.id = SqlTypeId::SmallInt; break;
    case DataType::BIGINT: t.id = SqlTypeId::BigInt; break;

    case DataType::DECIMAL:
      t.id = SqlTypeId::Decimal;
      if (precision_ == 0) { // plain DECIMAL / NUMERIC: no precision given
        t.precision = 18;
        t.scale = 3;
      } else { // DECIMAL(p) means scale 0; DECIMAL(p, s) as given
        t.precision = precision_;
        t.scale = scale_;
      }
      break;

    case DataType::DOUBLE:
    case DataType::FLOAT: t.id = SqlTypeId::Double; break;

    case DataType::BOOLEAN: t.id = SqlTypeId::Boolean; break;

    case DataType::DATE: t.id = SqlTypeId::Date; break;
    case DataType::TIMESTAMP: t.id = SqlTypeId::Timestamp; break;

    case DataType::CHAR:
    case DataType::TEXT:
    case DataType::VARCHAR: t.id = SqlTypeId::Varchar; break;

    case DataType::VARBINARY: t.id = SqlTypeId::Varbinary; break;

    case DataType::INVALID:
    case DataType::PRIMARY:
    case DataType::FOREIGN:
    case DataType::MULTIUNIQUE: // constraint entries, not columns: stays Invalid
    case DataType::ADDRESS: break;
    }
    return t;
  }

  /** @return column name */
  const Identifier &GetColumnName() const { return name_; }

  /** @return column data type */
  DataType GetColumnType() { return type_; }

  /** @return true if primary key */
  bool IsPrimaryKey() { return is_primary_; }

  /** @return true if column nullable */
  bool IsNullable() const { return !is_not_null_; }

  /** @return true if column should be unique */
  bool IsUnique() { return is_unique_; }

  /** @return default expression */
  ManagedPointer<AbstractExpression> GetDefaultExpression() { return default_expr_; }

  /** @return check expression */
  ManagedPointer<AbstractExpression> GetCheckExpression() { return check_expr_; }

  /** @return type modifier, max varlen size or precision for DECIMAL */
  int32_t GetTypeModifier() { return type_modifier_; }

  /** @return foreign key sources */
  const std::vector<Identifier> &GetForeignKeySources() const { return fk_sources_; }

  /** @return foreign key sinks */
  const std::vector<Identifier> &GetForeignKeySinks() const { return fk_sinks_; }

  /** @return foreign key sink table name */
  const Identifier &GetForeignKeySinkTableName() const { return fk_sink_table_name_; }

  /** @return foreign key sink namespace name, empty if unqualified */
  const Identifier &GetForeignKeySinkNamespaceName() const { return fk_sink_namespace_name_; }

  /** @return foreign key delete action */
  FKConstrActionType GetForeignKeyDeleteAction() { return fk_delete_action_; }

  /** @return foreign key update action */
  FKConstrActionType GetForeignKeyUpdateAction() { return fk_update_action_; }

  /** @return foreign key match type */
  FKConstrMatchType GetForeignKeyMatchType() { return fk_match_type_; }

  /** @param b true if should be primary key, false otherwise */
  void SetPrimary(bool b) { is_primary_ = b; }

  /**
   * Hashes the current column Definition
   */
  hash_t Hash() const {
    hash_t hash = name_.Hash();
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(type_));
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(static_cast<char>(is_primary_)));
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(static_cast<char>(is_not_null_)));
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(static_cast<char>(is_unique_)));
    if (default_expr_ != nullptr) hash = HashUtil::CombineHashes(hash, default_expr_->Hash());
    if (check_expr_ != nullptr) hash = HashUtil::CombineHashes(hash, check_expr_->Hash());
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(type_modifier_));
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(precision_));
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(scale_));
    for (const auto &src : fk_sources_) hash = HashUtil::CombineHashes(hash, src.Hash());
    for (const auto &sink : fk_sinks_) hash = HashUtil::CombineHashes(hash, sink.Hash());
    hash = HashUtil::CombineHashes(hash, fk_sink_table_name_.Hash());
    hash = HashUtil::CombineHashes(hash, fk_sink_namespace_name_.Hash());
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(fk_delete_action_));
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(fk_update_action_));
    hash = HashUtil::CombineHashes(hash, HashUtil::Hash(fk_match_type_));
    return hash;
  }

  /**
   * Logical equality check.
   * @param rhs other
   * @return true if the two column definitions are logically equal
   */
  bool operator==(const ColumnDefinition &rhs) const {
    if (name_ != rhs.name_) return false;
    if (type_ != rhs.type_) return false;
    if (is_primary_ != rhs.is_primary_) return false;
    if (is_not_null_ != rhs.is_not_null_) return false;
    if (is_unique_ != rhs.is_unique_) return false;
    if (type_modifier_ != rhs.type_modifier_) return false;
    if (precision_ != rhs.precision_ || scale_ != rhs.scale_) return false;
    if ((!default_expr_ && rhs.default_expr_) ||
        (default_expr_ && default_expr_ != rhs.default_expr_))
      return false;
    if ((!check_expr_ && rhs.check_expr_) || (check_expr_ && check_expr_ != rhs.check_expr_))
      return false;
    if (fk_sources_ != rhs.fk_sources_) return false;
    if (fk_sinks_ != rhs.fk_sinks_) return false;
    if (fk_sink_table_name_ != rhs.fk_sink_table_name_) return false;
    if (fk_sink_namespace_name_ != rhs.fk_sink_namespace_name_) return false;
    if (fk_delete_action_ != rhs.fk_delete_action_) return false;
    if (fk_update_action_ != rhs.fk_update_action_) return false;
    return fk_match_type_ == rhs.fk_match_type_;
  }

  /**
   * Logical inequality check.
   * @param rhs other
   * @return true if the two column definitions are logically not equal
   */
  bool operator!=(const ColumnDefinition &rhs) const { return !operator==(rhs); }

  void SetForeignKeySinkNamespaceName(Identifier ns) { fk_sink_namespace_name_ = std::move(ns); }

private:
  const Identifier name_;

  const DataType type_;
  bool is_primary_ = false; // not const because of how the parser returns us
                            // columns and primary key info separately
  const bool is_not_null_ = false;
  const bool is_unique_ = false;
  ManagedPointer<AbstractExpression> default_expr_ = nullptr;
  ManagedPointer<AbstractExpression> check_expr_ = nullptr;
  const int32_t type_modifier_ = -1;

  const std::vector<Identifier> fk_sources_;
  const std::vector<Identifier> fk_sinks_;
  Identifier fk_sink_table_name_;
  Identifier fk_sink_namespace_name_;

  const FKConstrActionType fk_delete_action_ = FKConstrActionType::INVALID;
  const FKConstrActionType fk_update_action_ = FKConstrActionType::INVALID;
  const FKConstrMatchType fk_match_type_ = FKConstrMatchType::SIMPLE;

  u8 precision_ = 0; // 0 = not specified
  u8 scale_ = 0;
};

/**
 * Represents an index attribute.
 */
class IndexAttr {
public:
  /** Create an index attribute on a column name. */
  explicit IndexAttr(Identifier name) : has_expr_(false), name_(std::move(name)), expr_(nullptr) {}

  /** Create an index attribute on an expression. */
  explicit IndexAttr(ManagedPointer<AbstractExpression> expr) : has_expr_(true), expr_(expr) {}

  /** @return if the index attribute contains expression */
  bool HasExpr() const { return has_expr_; }

  /** @return the name of the column that we're indexed on */
  const Identifier &GetName() const {
    assert(expr_ == nullptr && "Expressions don't come with names.");
    return name_;
  }

  /** @return the expression that we're indexed on */
  ManagedPointer<AbstractExpression> GetExpression() const { return expr_; }

private:
  bool has_expr_;
  Identifier name_;
  ManagedPointer<AbstractExpression> expr_;
};

/**
 * Represents the sql "CREATE ..."
 */
class CreateStatement : public TableRefStatement {
  // TODO(WAN): just inherit from CreateStatement instead of dumping members
  // here..
public:
  /**
   * Create statement type.
   */
  enum CreateType { kTable, kDatabase, kIndex, kTrigger, kSchema, kView };

  /**
   * CREATE TABLE and CREATE DATABASE
   * @param table_info table information
   * @param create_type create type, must be either kTable or kDatabase
   * @param columns columns to be created
   * @param foreign_keys foreign keys to be created
   */
  CreateStatement(std::unique_ptr<TableInfo> table_info, CreateType create_type,
                  std::vector<std::unique_ptr<ColumnDefinition>> columns,
                  std::vector<std::unique_ptr<ColumnDefinition>> foreign_keys,
                  std::vector<std::vector<Identifier>> primary_keys = {},
                  bool if_not_exists = false, std::vector<std::vector<Identifier>> unique_keys = {})
      : TableRefStatement(StatementType::CREATE, std::move(table_info)), create_type_(create_type),
        columns_(std::move(columns)), foreign_keys_(std::move(foreign_keys)),
        unique_keys_(std::move(unique_keys)), primary_keys_(std::move(primary_keys)),
        if_not_exists_(if_not_exists) {}

  /**
   * CREATE INDEX
   * @param table_info table information
   * @param index_type index type
   * @param unique true if index should be unique, false otherwise
   * @param index_name index name
   * @param index_attrs index attributes
   */
  CreateStatement(std::unique_ptr<TableInfo> table_info, IndexType index_type, bool unique,
                  Identifier index_name, std::vector<IndexAttr> index_attrs)
      : TableRefStatement(StatementType::CREATE, std::move(table_info)), create_type_(kIndex),
        index_type_(index_type), unique_index_(unique), index_name_(std::move(index_name)),
        index_attrs_(std::move(index_attrs)) {}

  /**
   * CREATE SCHEMA
   * @param table_info table information
   * @param if_not_exists true if "IF NOT EXISTS" was used, false otherwise
   */
  CreateStatement(std::unique_ptr<TableInfo> table_info, bool if_not_exists)
      : TableRefStatement(StatementType::CREATE, std::move(table_info)), create_type_(kSchema),
        if_not_exists_(if_not_exists) {}

  /**
   * CREATE TRIGGER
   * @param table_info table information
   * @param trigger_name trigger name
   * @param trigger_funcnames name of the trigger function: [schema,] function
   * @param trigger_args trigger arguments
   * @param trigger_columns trigger columns
   * @param trigger_when trigger when clause
   * @param trigger_type trigger type
   */
  CreateStatement(std::unique_ptr<TableInfo> table_info, Identifier trigger_name,
                  std::vector<Identifier> trigger_funcnames, std::vector<std::string> trigger_args,
                  std::vector<Identifier> trigger_columns,
                  ManagedPointer<AbstractExpression> trigger_when, int16_t trigger_type)
      : TableRefStatement(StatementType::CREATE, std::move(table_info)), create_type_(kTrigger),
        trigger_name_(std::move(trigger_name)), trigger_funcnames_(std::move(trigger_funcnames)),
        trigger_args_(std::move(trigger_args)), trigger_columns_(std::move(trigger_columns)),
        trigger_when_(trigger_when), trigger_type_(trigger_type) {}

  /**
   * CREATE VIEW
   * @param view_name view name
   * @param view_query query associated with view
   */
  CreateStatement(Identifier view_name, std::unique_ptr<SelectStatement> view_query)
      : TableRefStatement(StatementType::CREATE, nullptr), create_type_(kView),
        view_name_(std::move(view_name)), view_query_(std::move(view_query)) {}

  ~CreateStatement() override = default;

  void Accept(ManagedPointer<binder::SqlNodeVisitor> v) override { v->Visit(ManagedPointer(this)); }

  /** @return the type of create statement */
  CreateType GetCreateType() { return create_type_; }

  /** @return columns for [CREATE TABLE, CREATE DATABASE] */
  std::vector<ManagedPointer<ColumnDefinition>> GetColumns() {
    std::vector<ManagedPointer<ColumnDefinition>> cols;
    cols.reserve(columns_.size());
    for (const auto &col : columns_) { cols.emplace_back(ManagedPointer(col)); }
    return cols;
  }

  /** @return foreign keys for [CREATE TABLE, CREATE DATABASE] */
  std::vector<ManagedPointer<ColumnDefinition>> GetForeignKeys() {
    std::vector<ManagedPointer<ColumnDefinition>> foreign_keys;
    foreign_keys.reserve(foreign_keys_.size());
    for (const auto &fk : foreign_keys_) { foreign_keys.emplace_back(ManagedPointer(fk)); }
    return foreign_keys;
  }

  /** @return index type for [CREATE INDEX] */
  IndexType GetIndexType() { return index_type_; }

  /** @return true if index should be unique for [CREATE INDEX] */
  bool IsUniqueIndex() { return unique_index_; }

  /** @return index name for [CREATE INDEX] */
  const Identifier &GetIndexName() const { return index_name_; }

  /** @return index attributes for [CREATE INDEX] */
  const std::vector<IndexAttr> &GetIndexAttributes() const { return index_attrs_; }

  /** @return true if "IF NOT EXISTS" for [CREATE SCHEMA], false otherwise */
  bool IsIfNotExists() { return if_not_exists_; }

  /** @return trigger name for [CREATE TRIGGER] */
  const Identifier &GetTriggerName() const { return trigger_name_; }

  /** @return name of the trigger function, [schema,] function, for [CREATE TRIGGER] */
  const std::vector<Identifier> &GetTriggerFuncNames() const { return trigger_funcnames_; }

  /** @return trigger args for [CREATE TRIGGER] */
  std::vector<std::string> GetTriggerArgs() { return trigger_args_; }

  /** @return trigger columns for [CREATE TRIGGER] */
  const std::vector<Identifier> &GetTriggerColumns() const { return trigger_columns_; }

  /** @return trigger when clause for [CREATE TRIGGER] */
  ManagedPointer<AbstractExpression> GetTriggerWhen() { return ManagedPointer(trigger_when_); }

  /** @return trigger type, i.e. information about row, timing, events, access
   * by pg_trigger */
  int16_t GetTriggerType() { return trigger_type_; }

  /** @return view name for [CREATE VIEW] */
  const Identifier &GetViewName() const { return view_name_; }

  /** @return view query for [CREATE VIEW] */
  ManagedPointer<SelectStatement> GetViewQuery() { return ManagedPointer(view_query_); }

  /** @return UNIQUE constraints for [CREATE TABLE], each a list of column names */
  const std::vector<std::vector<Identifier>> &GetUniqueKeys() const { return unique_keys_; }

  /** @return PRIMARY constraints for [CREATE TABLE], each a list of column names */
  const std::vector<std::vector<Identifier>> &GetPrimaryKeys() const { return primary_keys_; }

private:
  // ALL
  const CreateType create_type_;

  // CREATE TABLE, CREATE DATABASE
  const std::vector<std::unique_ptr<ColumnDefinition>> columns_;
  const std::vector<std::unique_ptr<ColumnDefinition>> foreign_keys_;
  const std::vector<std::vector<Identifier>> unique_keys_;
  const std::vector<std::vector<Identifier>> primary_keys_;

  // CREATE INDEX
  const IndexType index_type_ = IndexType::INVALID;
  const bool unique_index_ = false;
  const Identifier index_name_;
  const std::vector<IndexAttr> index_attrs_;

  // CREATE SCHEMA
  const bool if_not_exists_ = false;

  // CREATE TRIGGER
  const Identifier trigger_name_;
  const std::vector<Identifier> trigger_funcnames_;
  const std::vector<std::string> trigger_args_;
  const std::vector<Identifier> trigger_columns_;
  const ManagedPointer<AbstractExpression> trigger_when_ =
      ManagedPointer<AbstractExpression>(nullptr);
  const int16_t trigger_type_ = 0;

  // CREATE VIEW
  const Identifier view_name_;
  const std::unique_ptr<SelectStatement> view_query_;
};
} // namespace db7::parser