#pragma once

#include <memory>
#include <optional>

#include "parse_result.hpp"
#include "parser/create_statements/create_statement.hpp"
#include "parser/select_statement.hpp"

struct Node;
struct List;
struct A_Expr;
struct A_Const;
struct BoolExpr;
struct CaseExpr;
struct ColumnRef;
struct FuncCall;
struct NullTest;
struct ParamRef;
struct SubLink;
struct TypeCast;
struct RowExpr;
struct SelectStmt;
struct WithClause;
struct JoinExpr;
struct Alias;
struct RangeVar;
struct RangeSubselect;
struct CopyStmt;
struct CreateStmt;
struct CreatedbStmt;
struct DropdbStmt;
struct CreateFunctionStmt;
struct IndexStmt;
struct CreateSchemaStmt;
struct CreateTrigStmt;
struct ViewStmt;
struct ColumnDef;
struct FunctionParameter;
struct TypeName;
struct DeleteStmt;
struct DropStmt;
struct TruncateStmt;
struct ExecuteStmt;
struct ExplainStmt;
struct PrepareStmt;
struct InsertStmt;
struct TransactionStmt;
struct UpdateStmt;
struct VacuumStmt;
struct VariableSetStmt;
struct VariableShowStmt;
struct Constraint;

namespace db7::parser {
struct FuncParameter;
struct ReturnType;
class SQLStatement;
class UpdateClause;
class UpdateStatement;
} // namespace db7::parser

namespace db7::parser {

/**
 * PostgresParser obtains and transforms the Postgres parse tree into our
 * Terrier parse tree. In the future, we definitely want to replace this with
 * our own parser.
 */
class PostgresParser {
  /*
   * To modify this file, examine:
   *    List and ListCell in pg_list.h,
   *    Postgres types in nodes.h.
   *
   * To add new Statement support, find the parsenode in:
   *    third_party/libpg_query/src/postgres/include/nodes/parsenodes.h,
   *    third_party/libpg_query/src/postgres/include/nodes/primnodes.h,
   * then copy to src/include/parser/parsenodes.h and add the corresponding
   * helper function.
   */

public:
  PostgresParser() = delete;

  /**
   * Builds the parse tree for the given query string.
   * @param query_string query string to be parsed
   * @return unique pointer to parse tree
   */
  static std::unique_ptr<parser::ParseResult> BuildParseTree(const std::string &query_string);

private:
  static FKConstrActionType CharToActionType(const char &type) {
    switch (type) {
    case 'a': return FKConstrActionType::NOACTION;
    case 'r': return FKConstrActionType::RESTRICT_;
    case 'c': return FKConstrActionType::CASCADE;
    case 'n': return FKConstrActionType::SETNULL;
    case 'd': return FKConstrActionType::SETDEFAULT;
    default: return FKConstrActionType::NOACTION;
    }
  }

  static FKConstrMatchType CharToMatchType(const char &type) {
    switch (type) {
    case 'f': return FKConstrMatchType::FULL;
    case 'p': return FKConstrMatchType::PARTIAL;
    case 's': return FKConstrMatchType::SIMPLE;
    default: return FKConstrMatchType::SIMPLE;
    }
  }

  /**
   * @return the aggregate a function name refers to, if any. Only unqualified names and
   * pg_catalog.<name> are aggregates: myschema.count(x) is an ordinary (user) function.
   */
  static std::optional<ExpressionType> AggregateType(const Identifier &namespace_name,
                                                     const Identifier &func_name) {
    if (!namespace_name.empty() && namespace_name != "pg_catalog") { return std::nullopt; }
    if (func_name == "count") { return ExpressionType::AGGREGATE_COUNT; }
    if (func_name == "sum") { return ExpressionType::AGGREGATE_SUM; }
    if (func_name == "min") { return ExpressionType::AGGREGATE_MIN; }
    if (func_name == "max") { return ExpressionType::AGGREGATE_MAX; }
    if (func_name == "avg") { return ExpressionType::AGGREGATE_AVG; }
    return std::nullopt;
  }

  /**
   * Transforms the entire parsed nodes list into a corresponding
   * SQLStatementList.
   * @param[in,out] parse_result the current parse result, which will be updated
   * @param root list of parsed nodes
   */
  static void ListTransform(ParseResult *parse_result, List *root);

  /**
   * Transforms a single node in the parse list into a noisepage SQLStatement
   * object.
   * @param[in,out] parse_result the current parse result, which will be updated
   * @param node parsed node
   * @return SQLStatement corresponding to the parsed node
   */
  static std::unique_ptr<SQLStatement> NodeTransform(ParseResult *parse_result, Node *node);

  static std::unique_ptr<AbstractExpression> ExprTransform(ParseResult *parse_result, Node *node,
                                                           char *alias);
  static ExpressionType StringToExpressionType(const std::string &parser_str);
  static std::unique_ptr<AbstractExpression> AExprTransform(ParseResult *parse_result,
                                                            A_Expr *root);
  static std::unique_ptr<AbstractExpression> BoolExprTransform(ParseResult *parse_result,
                                                               BoolExpr *root);
  static std::unique_ptr<AbstractExpression> CaseExprTransform(ParseResult *parse_result,
                                                               CaseExpr *root);
  static std::unique_ptr<AbstractExpression> ColumnRefTransform(ParseResult *parse_result,
                                                                ColumnRef *root, char *alias);
  static std::unique_ptr<AbstractExpression> ConstTransform(ParseResult *parse_result,
                                                            A_Const *root);
  static std::unique_ptr<AbstractExpression> FuncCallTransform(ParseResult *parse_result,
                                                               FuncCall *root);
  static std::unique_ptr<AbstractExpression> NullTestTransform(ParseResult *parse_result,
                                                               NullTest *root);
  static std::unique_ptr<AbstractExpression> ParamRefTransform(ParseResult *parse_result,
                                                               ParamRef *root);
  static std::unique_ptr<AbstractExpression> SubqueryExprTransform(ParseResult *parse_result,
                                                                   SubLink *node);
  static std::unique_ptr<AbstractExpression> TypeCastTransform(ParseResult *parse_result,
                                                               TypeCast *root);
  static std::unique_ptr<AbstractExpression> RowExprTransform(ParseResult *parse_result,
                                                              RowExpr *root);

  // Type names: shared by CAST and CREATE TABLE
  /** Integer type parameters: DECIMAL(10, 2) -> {10, 2}, VARCHAR(20) -> {20} */
  static std::vector<int64_t> TypeModifiersTransform(TypeName *type_name);
  /** Full SQL type of a type name, including DECIMAL precision and scale */
  static SqlType TypeNameToSqlType(TypeName *type_name);
  /** DECIMAL(p, s) parameters -> {precision, scale}; plain DECIMAL -> {18, 3} */
  static std::pair<u8, u8> DecimalParams(const std::vector<int64_t> &mods);
  static std::unique_ptr<AbstractExpression> ValueTransform(ParseResult *parse_result,
                                                            A_Const *root);

  // SELECT statements
  static std::unique_ptr<SelectStatement> SelectTransform(ParseResult *parse_result,
                                                          SelectStmt *root);
  // SELECT helpers
  static std::vector<ManagedPointer<AbstractExpression>> TargetTransform(ParseResult *parse_result,
                                                                         List *root);
  static std::unique_ptr<TableRef> FromItemTransform(ParseResult *parse_result, Node *node);
  static std::unique_ptr<TableRef> FromTransform(ParseResult *parse_result,
                                                 SelectStmt *select_root);
  static std::unique_ptr<GroupByDescription> GroupByTransform(ParseResult *parse_result,
                                                              List *group, Node *having_node);
  static std::unique_ptr<OrderByDescription> OrderByTransform(ParseResult *parse_result,
                                                              List *order);
  static ManagedPointer<AbstractExpression> WhereTransform(ParseResult *parse_result, Node *root);
  static std::unique_ptr<LimitDescription> LimitTransform(ParseResult *parse_result,
                                                          SelectStmt *root);
  static std::vector<std::unique_ptr<TableRef>> WithTransform(ParseResult *parse_result,
                                                              WithClause *root);

  // FromTransform helpers
  static std::unique_ptr<JoinDefinition> JoinTransform(ParseResult *parse_result, JoinExpr *root);
  static AliasType AliasTransform(Alias *root);
  static std::unique_ptr<TableRef> RangeVarTransform(ParseResult *parse_result, RangeVar *root);
  static std::unique_ptr<TableRef> RangeSubselectTransform(ParseResult *parse_result,
                                                           RangeSubselect *root);

  //// COPY statements
  // static std::unique_ptr<CopyStatement> CopyTransform(ParseResult
  // *parse_result, CopyStmt *root);

  // CREATE statements
  static std::unique_ptr<SQLStatement> CreateTransform(ParseResult *parse_result, CreateStmt *root);
  static std::unique_ptr<SQLStatement> CreateDatabaseTransform(ParseResult *parse_result,
                                                               CreatedbStmt *root);
  static std::unique_ptr<SQLStatement> CreateFunctionTransform(ParseResult *parse_result,
                                                               CreateFunctionStmt *root);
  static std::unique_ptr<SQLStatement> CreateIndexTransform(ParseResult *parse_result,
                                                            IndexStmt *root);
  static std::unique_ptr<SQLStatement> CreateSchemaTransform(ParseResult *parse_result,
                                                             CreateSchemaStmt *root);
  static std::unique_ptr<SQLStatement> CreateTriggerTransform(ParseResult *parse_result,
                                                              CreateTrigStmt *root);
  static std::unique_ptr<SQLStatement> CreateViewTransform(ParseResult *parse_result,
                                                           ViewStmt *root);

  // CREATE helpers
  struct ColumnDefTransResult {
    std::unique_ptr<ColumnDefinition> col_;
    std::vector<std::unique_ptr<ForeignKeyDefinition>> fks_;
    std::vector<ManagedPointer<AbstractExpression>> checks_;
    bool is_primary_ = false;
    bool is_unique_ = false;
  };

  static std::unique_ptr<ForeignKeyDefinition> ForeignKeyTransform(std::vector<Identifier> sources,
                                                                   Constraint *constraint);

  static ColumnDefTransResult ColumnDefTransform(ParseResult *parse_result, ColumnDef *root);

  // CREATE FUNCTION helpers
  static std::unique_ptr<FuncParameter> FunctionParameterTransform(ParseResult *parse_result,
                                                                   FunctionParameter *root);
  static std::unique_ptr<ReturnType> ReturnTypeTransform(ParseResult *parse_result, TypeName *root);

  // CREATE TRIGGER helpers
  static std::unique_ptr<AbstractExpression> WhenTransform(ParseResult *parse_result, Node *root);

  // // DELETE statements
  // static std::unique_ptr<DeleteStatement> DeleteTransform(ParseResult
  // *parse_result, DeleteStmt *root);

  // // DROP statements
  // static std::unique_ptr<DropStatement> DropTransform(ParseResult
  // *parse_result, DropStmt *root); static std::unique_ptr<DropStatement>
  // DropDatabaseTransform(ParseResult *parse_result, DropDatabaseStmt *root);
  // static std::unique_ptr<DropStatement> DropIndexTransform(ParseResult
  // *parse_result, DropStmt *root); static std::unique_ptr<DropStatement>
  // DropSchemaTransform(ParseResult *parse_result, DropStmt *root); static
  // std::unique_ptr<DropStatement> DropTableTransform(ParseResult
  // *parse_result, DropStmt *root); static std::unique_ptr<DropStatement>
  // DropTriggerTransform(ParseResult *parse_result, DropStmt *root);

  // // EXECUTE statements
  // static std::unique_ptr<ExecuteStatement> ExecuteTransform(ParseResult
  // *parse_result, ExecuteStmt *root);

  // EXECUTE helpers
  static std::vector<ManagedPointer<AbstractExpression>>
  ParamListTransform(ParseResult *parse_result, List *root);

  // // EXPLAIN statements
  // static std::unique_ptr<ExplainStatement> ExplainTransform(ParseResult
  // *parse_result, ExplainStmt *root);

  // // INSERT statements
  // static std::unique_ptr<InsertStatement> InsertTransform(ParseResult
  // *parse_result, InsertStmt *root);

  // INSERT helpers
  static std::unique_ptr<std::vector<Identifier>> ColumnNameTransform(List *root);
  static std::unique_ptr<std::vector<std::vector<ManagedPointer<AbstractExpression>>>>
  ValueListsTransform(ParseResult *parse_result, List *root);

  // // PREPARE statements
  // static std::unique_ptr<PrepareStatement> PrepareTransform(ParseResult
  // *parse_result, PrepareStmt *root);

  // static std::unique_ptr<DeleteStatement> TruncateTransform(ParseResult
  // *parse_result, TruncateStmt *truncate_stmt);

  // /**
  //  * Converts a TRANSACTION statement from postgres parser form to internal
  //  form
  //  *
  //  * @param transaction_stmt from the postgres parser
  //  * @return converted to parser::TransactionStatement
  //  */
  // static std::unique_ptr<TransactionStatement>
  // TransactionTransform(TransactionStmt *transaction_stmt);

  // // VACUUM statements as ANALYZE statements
  // static std::unique_ptr<AnalyzeStatement> VacuumTransform(ParseResult
  // *parse_result, VacuumStmt *root);

  // // VARIABLE SET statements
  // static std::unique_ptr<VariableSetStatement>
  // VariableSetTransform(ParseResult *parse_result, VariableSetStmt *root);
  // // VARIABLE SHOW statements
  // static std::unique_ptr<VariableShowStatement>
  // VariableShowTransform(ParseResult *parse_result,
  //                                                                     VariableShowStmt
  //                                                                     *root);

  /**
   * Converts the target of an update clause, i.e. one or more column =
   * expression statements, from postgres parser form to internal form
   * @param root list of targets
   * @return vector of update clauses
   */
  static std::vector<std::unique_ptr<parser::UpdateClause>>
  UpdateTargetTransform(ParseResult *parse_result, List *root);

  /**
   * Converts an UPDATE statement from postgres parser form to our internal
   * form.
   * @param update_stmt from the postgres parser
   * @return converted to a parser::UpdateStatement
   *
   * TODO: Does not support:
   * - with clause
   * - from clause
   * - returning a list
   */
  static std::unique_ptr<UpdateStatement> UpdateTransform(ParseResult *parse_result,
                                                          UpdateStmt *update_stmt);
};

} // namespace db7::parser