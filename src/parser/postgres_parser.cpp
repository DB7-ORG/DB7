
#include "shared/error/exception.hpp"

#include "parser/postgres_parser.hpp"

#include "parser/create_function_statement.hpp"
#include "parser/create_statements/create_database_statement.hpp"
#include "parser/create_statements/create_index_statement.hpp"
#include "parser/create_statements/create_schema_statement.hpp"
#include "parser/create_statements/create_statement.hpp"
#include "parser/create_statements/create_table_statement.hpp"
#include "parser/create_statements/create_trigger_statement.hpp"
#include "parser/create_statements/create_view_statement.hpp"
#include "parser/expressions/aggregate_expression.hpp"
#include "parser/expressions/case_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/comparison_expression.hpp"
#include "parser/expressions/conjunction_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/default_value_expression.hpp"
#include "parser/expressions/function_expression.hpp"
#include "parser/expressions/operator_expression.hpp"
#include "parser/expressions/parameter_value_expression.hpp"
#include "parser/expressions/star_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/expressions/table_star_expression.hpp"
#include "parser/expressions/type_cast_expression.hpp"
#include "parser/expressions/value_util.hpp"

#include "parser/pg_node.hpp"
#include "shared/types/sql_type_defs.hpp"

#include <cstring>
#include <fmt/format.h>

namespace db7::parser {

// Logs and throws for unsupported parse node types or enum values.
// Takes int so Postgres enums/NodeTags can be passed with static_cast<int>.
[[noreturn]] static void ThrowUnsupported(const char *fn, const char *what, int value) {
  fmt::print("{}: {} {} unsupported\n", fn, what, value);
  throw PARSER_EXCEPTION(fmt::format("{}: {} unsupported", fn, what));
}

std::unique_ptr<parser::ParseResult>
PostgresParser::BuildParseTree(const std::string &query_string) {
  // Frees all parse nodes when this function exits, including on exceptions
  struct PgMemoryContext {
    MemoryContext ctx = pg_query_enter_memory_context();
    ~PgMemoryContext() { pg_query_exit_memory_context(ctx); }
  } pg_ctx;

  PgQueryInternalParsetreeAndError result =
      pg_query_raw_parse(query_string.c_str(), PG_QUERY_PARSE_DEFAULT);

  if (result.stderr_buffer != nullptr) { free(result.stderr_buffer); }

  if (result.error != nullptr) {
    fmt::print("BuildParseTree error: msg {}, curpos {}", result.error->message,
               result.error->cursorpos);
    ParserException exception(std::string(result.error->message), __FILE__, __LINE__,
                              result.error->cursorpos);
    pg_query_free_error(result.error);
    throw exception;
  }

  auto parse_result = std::make_unique<ParseResult>();
  ListTransform(parse_result.get(), result.tree);
  return parse_result;
}

void PostgresParser::ListTransform(ParseResult *parse_result, List *root) {
  if (root != nullptr) {
    for (int i = 0; i < list_length(root); i++) {
      auto *raw = static_cast<RawStmt *>(list_nth(root, i));
      parse_result->AddStatement(NodeTransform(parse_result, raw->stmt));
    }
  }
}

std::unique_ptr<SQLStatement> PostgresParser::NodeTransform(ParseResult *parse_result, Node *node) {
  // TODO(WAN): Document what input is parsed to nullptr
  if (node == nullptr) { return nullptr; }

  std::unique_ptr<SQLStatement> result;
  switch (node->type) {
  // case T_CopyStmt: {
  //   result = CopyTransform(parse_result, reinterpret_cast<CopyStmt *>(node));
  //   break;
  // }
  case T_CreateStmt: {
    result = CreateTransform(parse_result, reinterpret_cast<CreateStmt *>(node));
    break;
  }
  case T_CreatedbStmt: {
    result = CreateDatabaseTransform(parse_result, reinterpret_cast<CreatedbStmt *>(node));
    break;
  }
  case T_CreateFunctionStmt: {
    result = CreateFunctionTransform(parse_result, reinterpret_cast<CreateFunctionStmt *>(node));
    break;
  }
  case T_CreateSchemaStmt: {
    result = CreateSchemaTransform(parse_result, reinterpret_cast<CreateSchemaStmt *>(node));
    break;
  }
  case T_CreateTrigStmt: {
    result = CreateTriggerTransform(parse_result, reinterpret_cast<CreateTrigStmt *>(node));
    break;
  }
  // case T_DropdbStmt: {
  //   result = DropDatabaseTransform(parse_result,
  //                                  reinterpret_cast<DropDatabaseStmt
  //                                  *>(node));
  //   break;
  // }
  // case T_DropStmt: {
  //   result = DropTransform(parse_result, reinterpret_cast<DropStmt *>(node));
  //   break;
  // }
  // case T_ExecuteStmt: {
  //   result =
  //       ExecuteTransform(parse_result, reinterpret_cast<ExecuteStmt
  //       *>(node));
  //   break;
  // }
  // case T_ExplainStmt: {
  //   result =
  //       ExplainTransform(parse_result, reinterpret_cast<ExplainStmt
  //       *>(node));
  //   break;
  // }
  case T_IndexStmt: {
    result = CreateIndexTransform(parse_result, reinterpret_cast<IndexStmt *>(node));
    break;
  }
  // case T_InsertStmt: {
  //   result =
  //       InsertTransform(parse_result, reinterpret_cast<InsertStmt *>(node));
  //   break;
  // }
  // case T_PrepareStmt: {
  //   result =
  //       PrepareTransform(parse_result, reinterpret_cast<PrepareStmt
  //       *>(node));
  //   break;
  // }
  case T_SelectStmt: {
    result = SelectTransform(parse_result, reinterpret_cast<SelectStmt *>(node));
    break;
  }
  // case T_VacuumStmt: {
  //   result =
  //       VacuumTransform(parse_result, reinterpret_cast<VacuumStmt *>(node));
  //   break;
  // }
  // case T_VariableSetStmt: {
  //   result = VariableSetTransform(parse_result,
  //                                 reinterpret_cast<VariableSetStmt *>(node));
  //   break;
  // }
  // case T_VariableShowStmt: {
  //   result = VariableShowTransform(parse_result,
  //                                  reinterpret_cast<VariableShowStmt
  //                                  *>(node));
  //   break;
  // }
  case T_ViewStmt: {
    result = CreateViewTransform(parse_result, reinterpret_cast<ViewStmt *>(node));
    break;
  }
  // case T_TruncateStmt: {
  //   result =
  //       TruncateTransform(parse_result, reinterpret_cast<TruncateStmt
  //       *>(node));
  //   break;
  // }
  // case T_TransactionStmt: {
  //   result = TransactionTransform(reinterpret_cast<TransactionStmt *>(node));
  //   break;
  // }
  // case T_UpdateStmt: {
  //   result =
  //       UpdateTransform(parse_result, reinterpret_cast<UpdateStmt *>(node));
  //   break;
  // }
  // case T_DeleteStmt: {
  //   result =
  //       DeleteTransform(parse_result, reinterpret_cast<DeleteStmt *>(node));
  //   break;
  // }
  default: {
    fmt::print("NodeTransform: statement type {} unsupported\n", static_cast<int>(node->type));
    throw PARSER_EXCEPTION("NodeTransform: unsupported statement type");
  }
  }
  return result;
}

std::unique_ptr<AbstractExpression> PostgresParser::ExprTransform(ParseResult *parse_result,
                                                                  Node *node, char *alias) {
  if (node == nullptr) { return nullptr; }

  std::unique_ptr<AbstractExpression> expr;
  switch (node->type) {
  case T_A_Const: {
    expr = ConstTransform(parse_result, reinterpret_cast<A_Const *>(node));
    break;
  }
  case T_A_Expr: {
    expr = AExprTransform(parse_result, reinterpret_cast<A_Expr *>(node));
    break;
  }
  case T_BoolExpr: {
    expr = BoolExprTransform(parse_result, reinterpret_cast<BoolExpr *>(node));
    break;
  }
  case T_CaseExpr: {
    expr = CaseExprTransform(parse_result, reinterpret_cast<CaseExpr *>(node));
    break;
  }
  case T_ColumnRef: {
    expr = ColumnRefTransform(parse_result, reinterpret_cast<ColumnRef *>(node), alias);
    break;
  }
  case T_FuncCall: {
    expr = FuncCallTransform(parse_result, reinterpret_cast<FuncCall *>(node));
    break;
  }
  case T_NullTest: {
    expr = NullTestTransform(parse_result, reinterpret_cast<NullTest *>(node));
    break;
  }
  case T_CoalesceExpr: {
    auto *coalesce = reinterpret_cast<CoalesceExpr *>(node);
    std::vector<std::unique_ptr<AbstractExpression>> args;
    for (int i = 0; i < list_length(coalesce->args); i++) {
      args.emplace_back(
          ExprTransform(parse_result, static_cast<Node *>(list_nth(coalesce->args, i)), nullptr));
    }
    expr = std::make_unique<OperatorExpression>(ExpressionType::OPERATOR_COALESCE,
                                                SqlType(SqlTypeId::Invalid), std::move(args));
    break;
  }
  case T_ParamRef: {
    expr = ParamRefTransform(parse_result, reinterpret_cast<ParamRef *>(node));
    break;
  }
  case T_SubLink: {
    expr = SubqueryExprTransform(parse_result, reinterpret_cast<SubLink *>(node));
    break;
  }
  case T_TypeCast: {
    // a TypeCast node is not an A_Expr: reading it as one used garbage fields
    expr = TypeCastTransform(parse_result, reinterpret_cast<TypeCast *>(node));
    break;
  }
  case T_Integer: {
    expr = std::make_unique<ConstantValueExpression>(SqlType(SqlTypeId::Integer),
                                                     Integer(PgIntVal(node)));
    break;
  }
  default: {
    fmt::print("ExprTransform: type {} unsupported", static_cast<int>(node->type));
    throw PARSER_EXCEPTION("ExprTransform: unsupported type");
  }
  }
  if (alias != nullptr) {
    expr->SetAlias(parser::AliasType(
        alias, alias_oid_t(reinterpret_cast<size_t>(reinterpret_cast<void *>(expr.get())))));
  }
  return expr;
}

/**
 * DO NOT USE THIS UNLESS YOU MUST.
 * Converts the Postgres parser's expression into our own expression type.
 * @param parser_str string representation returned by postgres parser
 * @return expression type corresponding to the string
 */
ExpressionType PostgresParser::StringToExpressionType(const std::string &parser_str) {
  std::string str = parser_str;
  std::transform(str.begin(), str.end(), str.begin(), ::toupper);
  if (str == "OPERATOR_UNARY_MINUS") { return ExpressionType::OPERATOR_UNARY_MINUS; }
  if (str == "OPERATOR_PLUS" || str == "+") { return ExpressionType::OPERATOR_PLUS; }
  if (str == "OPERATOR_MINUS" || str == "-") { return ExpressionType::OPERATOR_MINUS; }
  if (str == "OPERATOR_MULTIPLY" || str == "*") { return ExpressionType::OPERATOR_MULTIPLY; }
  if (str == "OPERATOR_DIVIDE" || str == "/") { return ExpressionType::OPERATOR_DIVIDE; }
  if (str == "OPERATOR_CONCAT" || str == "||") { return ExpressionType::OPERATOR_CONCAT; }
  if (str == "OPERATOR_MOD" || str == "%") { return ExpressionType::OPERATOR_MOD; }
  if (str == "OPERATOR_NOT") { return ExpressionType::OPERATOR_NOT; }
  if (str == "OPERATOR_IS_NULL") { return ExpressionType::OPERATOR_IS_NULL; }
  if (str == "OPERATOR_EXISTS") { return ExpressionType::OPERATOR_EXISTS; }
  if (str == "COMPARE_EQUAL" || str == "=") { return ExpressionType::COMPARE_EQUAL; }
  if (str == "COMPARE_NOTEQUAL" || str == "!=" || str == "<>") {
    return ExpressionType::COMPARE_NOT_EQUAL;
  }
  if (str == "COMPARE_LESSTHAN" || str == "<") { return ExpressionType::COMPARE_LESS_THAN; }
  if (str == "COMPARE_GREATERTHAN" || str == ">") { return ExpressionType::COMPARE_GREATER_THAN; }
  if (str == "COMPARE_LESSTHANOREQUALTO" || str == "<=") {
    return ExpressionType::COMPARE_LESS_THAN_OR_EQUAL_TO;
  }
  if (str == "COMPARE_GREATERTHANOREQUALTO" || str == ">=") {
    return ExpressionType::COMPARE_GREATER_THAN_OR_EQUAL_TO;
  }
  if (str == "COMPARE_LIKE" || str == "~~") { return ExpressionType::COMPARE_LIKE; }
  if (str == "COMPARE_NOTLIKE" || str == "!~~") { return ExpressionType::COMPARE_NOT_LIKE; }
  if (str == "COMPARE_IN") { return ExpressionType::COMPARE_IN; }
  if (str == "COMPARE_DISTINCT_FROM") { return ExpressionType::COMPARE_IS_DISTINCT_FROM; }
  if (str == "CONJUNCTION_AND") { return ExpressionType::CONJUNCTION_AND; }
  if (str == "CONJUNCTION_OR") { return ExpressionType::CONJUNCTION_OR; }
  if (str == "COLUMN_VALUE") { return ExpressionType::COLUMN_VALUE; }
  if (str == "VALUE_CONSTANT") { return ExpressionType::VALUE_CONSTANT; }
  if (str == "VALUE_PARAMETER") { return ExpressionType::VALUE_PARAMETER; }
  if (str == "VALUE_TUPLE") { return ExpressionType::VALUE_TUPLE; }
  if (str == "VALUE_TUPLE_ADDRESS") { return ExpressionType::VALUE_TUPLE_ADDRESS; }
  if (str == "VALUE_NULL") { return ExpressionType::VALUE_NULL; }
  if (str == "VALUE_VECTOR") { return ExpressionType::VALUE_VECTOR; }
  if (str == "VALUE_SCALAR") { return ExpressionType::VALUE_SCALAR; }
  if (str == "AGGREGATE_COUNT") { return ExpressionType::AGGREGATE_COUNT; }
  if (str == "AGGREGATE_SUM") { return ExpressionType::AGGREGATE_SUM; }
  if (str == "AGGREGATE_MIN") { return ExpressionType::AGGREGATE_MIN; }
  if (str == "AGGREGATE_MAX") { return ExpressionType::AGGREGATE_MAX; }
  if (str == "AGGREGATE_AVG") { return ExpressionType::AGGREGATE_AVG; }
  if (str == "AGGREGATE_TOP_K") { return ExpressionType::AGGREGATE_TOP_K; }
  if (str == "AGGREGATE_HISTOGRAM") { return ExpressionType::AGGREGATE_HISTOGRAM; }
  if (str == "FUNCTION") { return ExpressionType::FUNCTION; }
  if (str == "HASH_RANGE") { return ExpressionType::HASH_RANGE; }
  if (str == "OPERATOR_CASE_EXPR") { return ExpressionType::OPERATOR_CASE_EXPR; }
  if (str == "OPERATOR_NULLIF") { return ExpressionType::OPERATOR_NULL_IF; }
  if (str == "OPERATOR_COALESCE") { return ExpressionType::OPERATOR_COALESCE; }
  if (str == "ROW_SUBQUERY") { return ExpressionType::ROW_SUBQUERY; }
  if (str == "STAR") { return ExpressionType::STAR; }
  if (str == "TABLE_STAR") { return ExpressionType::TABLE_STAR; }
  if (str == "PLACEHOLDER") { return ExpressionType::PLACEHOLDER; }
  if (str == "COLUMN_REF") { return ExpressionType::COLUMN_REF; }
  if (str == "FUNCTION_REF") { return ExpressionType::FUNCTION_REF; }
  if (str == "TABLE_REF") { return ExpressionType::TABLE_REF; }

  fmt::print("StringToExpressionType: type {} unsupported", str.c_str());
  throw PARSER_EXCEPTION("StringToExpressionType: unsupported type");
}

std::unique_ptr<AbstractExpression> PostgresParser::AExprTransform(ParseResult *parse_result,
                                                                   A_Expr *root) {
  if (root == nullptr) { return nullptr; }

  ExpressionType target_type;
  std::vector<std::unique_ptr<AbstractExpression>> children;

  if (root->kind == AEXPR_DISTINCT) {
    target_type = ExpressionType::COMPARE_IS_DISTINCT_FROM;
    children.emplace_back(ExprTransform(parse_result, root->lexpr, nullptr));
    children.emplace_back(ExprTransform(parse_result, root->rexpr, nullptr));
  } else if (root->kind == AEXPR_IN) {
    // Expression "FOO in (X, Y, ..., Z)". By convention, FOO is the first child
    // and the other children are the IN list.
    target_type = ExpressionType::COMPARE_IN;
    children.emplace_back(ExprTransform(parse_result, root->lexpr, nullptr));
    auto *in_list = reinterpret_cast<List *>(root->rexpr);
    for (int i = 0; i < list_length(in_list); i++) {
      auto *node = static_cast<Node *>(list_nth(in_list, i));
      children.emplace_back(ExprTransform(parse_result, node, nullptr));
    }

    const char *name = strVal(llast(root->name));
    // Postgres distinguishes between IN "=" and NOT IN "<>" by the name of the
    // expression. Rewrite NOT IN.
    if (std::strcmp(name, "<>") == 0) {
      auto in_expr = std::make_unique<ComparisonExpression>(target_type, std::move(children));
      std::vector<std::unique_ptr<AbstractExpression>> in_child;
      in_child.emplace_back(std::move(in_expr));
      return std::make_unique<OperatorExpression>(ExpressionType::OPERATOR_NOT,
                                                  SqlType(SqlTypeId::Invalid), std::move(in_child));
    }
  } else if (root->kind == AEXPR_NOT_DISTINCT) {
    // a IS NOT DISTINCT FROM b == NOT (a IS DISTINCT FROM b). Postgres names
    // it "=", but plain = is wrong for NULLs: NULL IS NOT DISTINCT FROM NULL is TRUE.
    std::vector<std::unique_ptr<AbstractExpression>> distinct_children;
    distinct_children.emplace_back(ExprTransform(parse_result, root->lexpr, nullptr));
    distinct_children.emplace_back(ExprTransform(parse_result, root->rexpr, nullptr));
    std::vector<std::unique_ptr<AbstractExpression>> not_child;
    not_child.emplace_back(std::make_unique<ComparisonExpression>(
        ExpressionType::COMPARE_IS_DISTINCT_FROM, std::move(distinct_children)));
    return std::make_unique<OperatorExpression>(ExpressionType::OPERATOR_NOT,
                                                SqlType(SqlTypeId::Boolean), std::move(not_child));
  } else if (root->kind == AEXPR_NULLIF) {
    // NULLIF(a, b) is also named "=" by Postgres; it is not a comparison
    target_type = ExpressionType::OPERATOR_NULL_IF;
    children.emplace_back(ExprTransform(parse_result, root->lexpr, nullptr));
    children.emplace_back(ExprTransform(parse_result, root->rexpr, nullptr));
  } else if (root->kind == AEXPR_BETWEEN || root->kind == AEXPR_NOT_BETWEEN) {
    // x BETWEEN lo AND hi     -> x >= lo AND x <= hi
    // x NOT BETWEEN lo AND hi -> x < lo OR x > hi
    const bool negated = root->kind == AEXPR_NOT_BETWEEN;
    auto *bounds = reinterpret_cast<List *>(root->rexpr);
    auto value = ExprTransform(parse_result, root->lexpr, nullptr);
    auto compare = [&](ExpressionType type, Node *rhs) {
      std::vector<std::unique_ptr<AbstractExpression>> cmp_children;
      cmp_children.emplace_back(ExprTransform(parse_result, root->lexpr, nullptr));
      cmp_children.emplace_back(ExprTransform(parse_result, rhs, nullptr));
      return std::make_unique<ComparisonExpression>(type, std::move(cmp_children));
    };
    std::vector<std::unique_ptr<AbstractExpression>> parts;
    parts.emplace_back(compare(negated ? ExpressionType::COMPARE_LESS_THAN
                                       : ExpressionType::COMPARE_GREATER_THAN_OR_EQUAL_TO,
                               static_cast<Node *>(linitial(bounds))));
    parts.emplace_back(compare(negated ? ExpressionType::COMPARE_GREATER_THAN
                                       : ExpressionType::COMPARE_LESS_THAN_OR_EQUAL_TO,
                               static_cast<Node *>(lsecond(bounds))));
    return std::make_unique<ConjunctionExpression>(negated ? ExpressionType::CONJUNCTION_OR
                                                           : ExpressionType::CONJUNCTION_AND,
                                                   std::move(parts));
  } else if (root->kind == AEXPR_OP && root->lexpr == nullptr) {
    // prefix operator. Postgres already folds -5 into a constant, but -a
    // arrives as "-" with no left operand.
    const char *name = strVal(llast(root->name));
    auto operand = ExprTransform(parse_result, root->rexpr, nullptr);
    if (std::strcmp(name, "+") == 0) return operand; // +a is just a
    if (std::strcmp(name, "-") != 0) {
      throw PARSER_EXCEPTION(std::string("AExprTransform: unsupported prefix operator ") + name);
    }
    target_type = ExpressionType::OPERATOR_UNARY_MINUS;
    children.emplace_back(std::move(operand));
  } else if (root->kind == AEXPR_OP || root->kind == AEXPR_LIKE) {
    const char *name = strVal(llast(root->name));
    target_type = StringToExpressionType(name);
    children.emplace_back(ExprTransform(parse_result, root->lexpr, nullptr));
    children.emplace_back(ExprTransform(parse_result, root->rexpr, nullptr));
  } else {
    ThrowUnsupported("AExprTransform", "A_Expr kind", static_cast<int>(root->kind));
  }

  switch (target_type) {
  case ExpressionType::OPERATOR_UNARY_MINUS:
  case ExpressionType::OPERATOR_PLUS:
  case ExpressionType::OPERATOR_MINUS:
  case ExpressionType::OPERATOR_MULTIPLY:
  case ExpressionType::OPERATOR_DIVIDE:
  case ExpressionType::OPERATOR_CONCAT:
  case ExpressionType::OPERATOR_MOD:
  case ExpressionType::OPERATOR_NOT:
  case ExpressionType::OPERATOR_IS_NULL:
  case ExpressionType::OPERATOR_IS_NOT_NULL:
  case ExpressionType::OPERATOR_EXISTS:
  case ExpressionType::OPERATOR_NULL_IF: {
    return std::make_unique<OperatorExpression>(target_type, SqlType(SqlTypeId::Invalid),
                                                std::move(children));
  }
  case ExpressionType::OPERATOR_CAST: {
    return TypeCastTransform(parse_result, reinterpret_cast<TypeCast *>(root));
  }
  case ExpressionType::COMPARE_EQUAL:
  case ExpressionType::COMPARE_NOT_EQUAL:
  case ExpressionType::COMPARE_LESS_THAN:
  case ExpressionType::COMPARE_GREATER_THAN:
  case ExpressionType::COMPARE_LESS_THAN_OR_EQUAL_TO:
  case ExpressionType::COMPARE_GREATER_THAN_OR_EQUAL_TO:
  case ExpressionType::COMPARE_LIKE:
  case ExpressionType::COMPARE_NOT_LIKE:
  case ExpressionType::COMPARE_IN:
  case ExpressionType::COMPARE_IS_DISTINCT_FROM: {
    return std::make_unique<ComparisonExpression>(target_type, std::move(children));
  }
  default: {
    fmt::print("AExprTransform: type {} unsupported", static_cast<int>(target_type));
    throw PARSER_EXCEPTION("AExprTransform: unsupported type");
  }
  }
}

// Postgres.BoolExpr -> noisepage.ConjunctionExpression
std::unique_ptr<AbstractExpression> PostgresParser::BoolExprTransform(ParseResult *parse_result,
                                                                      BoolExpr *root) {
  std::unique_ptr<AbstractExpression> result;
  std::vector<std::unique_ptr<AbstractExpression>> children;
  for (int i = 0; i < list_length(root->args); i++) {
    auto *node = static_cast<Node *>(list_nth(root->args, i));
    children.emplace_back(ExprTransform(parse_result, node, nullptr));
  }
  switch (root->boolop) {
  case AND_EXPR: {
    result = std::make_unique<ConjunctionExpression>(ExpressionType::CONJUNCTION_AND,
                                                     std::move(children));
    break;
  }
  case OR_EXPR: {
    result = std::make_unique<ConjunctionExpression>(ExpressionType::CONJUNCTION_OR,
                                                     std::move(children));
    break;
  }
  case NOT_EXPR: {
    result = std::make_unique<OperatorExpression>(ExpressionType::OPERATOR_NOT,
                                                  SqlType(SqlTypeId::Invalid), std::move(children));
    break;
  }
  default: {
    fmt::print("BoolExprTransform: type {} unsupported\n", static_cast<int>(root->boolop));
    throw PARSER_EXCEPTION("BoolExprTransform: unsupported type");
  }
  }

  return result;
}

std::unique_ptr<AbstractExpression> PostgresParser::CaseExprTransform(ParseResult *parse_result,
                                                                      CaseExpr *root) {
  if (root == nullptr) { return nullptr; }

  std::vector<CaseExpression::WhenClause> clauses;
  for (int i = 0; i < list_length(root->args); i++) {
    auto *w = static_cast<CaseWhen *>(list_nth(root->args, i));
    auto when_expr = ExprTransform(parse_result, reinterpret_cast<Node *>(w->expr), nullptr);
    auto result_expr = ExprTransform(parse_result, reinterpret_cast<Node *>(w->result), nullptr);

    // CASE x WHEN 1 ... -> CASE WHEN x = 1 ... (x is transformed again for each WHEN)
    if (root->arg != nullptr) {
      std::vector<std::unique_ptr<AbstractExpression>> children;
      children.emplace_back(
          ExprTransform(parse_result, reinterpret_cast<Node *>(root->arg), nullptr));
      children.emplace_back(std::move(when_expr));
      when_expr = std::make_unique<ComparisonExpression>(ExpressionType::COMPARE_EQUAL,
                                                         std::move(children));
    }
    clauses.emplace_back(CaseExpression::WhenClause{std::move(when_expr), std::move(result_expr)});
  }

  auto default_expr =
      ExprTransform(parse_result, reinterpret_cast<Node *>(root->defresult), nullptr);
  auto ret_val_type = clauses[0].then_->GetReturnValueType();
  return std::make_unique<CaseExpression>(ret_val_type, std::move(clauses),
                                          std::move(default_expr));
}

// Postgres.ColumnRef -> noisepage.ColumnValueExpression |
// noisepage.TableStarExpression
std::unique_ptr<AbstractExpression>
PostgresParser::ColumnRefTransform(DB7_MAYBE_UNUSED ParseResult *parse_result, ColumnRef *root,
                                   char *alias) {
  std::unique_ptr<AbstractExpression> result;
  List *fields = root->fields;
  auto *node = static_cast<Node *>(linitial(fields));
  switch (nodeTag(node)) {
  case T_String: {
    // TODO(WAN): verify the old system is doing the right thing
    // Point at the strings libpg_query owns; each is copied once, into an Identifier, below.
    const char *col_name = "";
    const char *table_name = "";
    bool all_columns = false;
    if (list_length(fields) == 1) {
      col_name = strVal(node);
    } else {
      auto *next_node = static_cast<Node *>(lsecond(fields));
      if (nodeTag(next_node) == T_A_Star) {
        all_columns = true;
      } else {
        col_name = strVal(next_node);
      }

      table_name = strVal(node);
    }

    if (all_columns)
      result = std::make_unique<TableStarExpression>(table_name);
    else if (alias != nullptr)
      /*
       * We create a table alias using the table name. For SELECT queries, the
       * binder will assign the corresponding TableRef a unique serial number.
       * After that, in the binder, we'll have to update this AliasType to have
       * a matching serial number
       */
      result = std::make_unique<ColumnValueExpression>(
          AliasType(table_name), col_name,
          parser::AliasType(
              alias, alias_oid_t(reinterpret_cast<size_t>(reinterpret_cast<void *>(alias)))));
    else
      /*
       * We create a table alias using the table name. For SELECT queries, the
       * binder will assign the corresponding TableRef a unique serial number.
       * After that, in the binder, we'll have to update this AliasType to have
       * a matching serial number
       */
      result = std::make_unique<ColumnValueExpression>(AliasType(table_name), col_name);
    break;
  }
  case T_A_Star: {
    result = std::make_unique<TableStarExpression>();
    break;
  }
  default: {
    fmt::print("ColumnRefTransform: type {} unsupported\n", static_cast<int>(nodeTag(node)));
    throw PARSER_EXCEPTION("ColumnRefTransform: unsupported type");
  }
  }

  return result;
}

// Postgres.A_Const -> noisepage.ConstantValueExpression
std::unique_ptr<AbstractExpression> PostgresParser::ConstTransform(ParseResult *parse_result,
                                                                   A_Const *root) {
  if (root == nullptr) { return nullptr; }
  return ValueTransform(parse_result, root);
}

namespace {
/** A function name as libpg_query splits it: [schema.]name. */
struct FunctionName {
  Identifier namespace_name; // empty if unqualified
  Identifier name;
};

/** @param names the String list of a FuncCall, CREATE FUNCTION, ... */
FunctionName MakeFunctionName(const List *names, const char *where) {
  switch (list_length(names)) {
  case 1: return {Identifier(), PgStrVal(list_nth(names, 0))};
  case 2: return {PgStrVal(list_nth(names, 0)), PgStrVal(list_nth(names, 1))};
  default: // database.schema.function
    throw PARSER_EXCEPTION(
        fmt::format("{}: cross-database function references are not supported", where));
  }
}
} // namespace

// Postgres.FuncCall -> noisepage.AbstractExpression
std::unique_ptr<AbstractExpression> PostgresParser::FuncCallTransform(ParseResult *parse_result,
                                                                      FuncCall *root) {
  // Postgres already lowercased unquoted names; Identifier compares case-insensitively anyway.
  auto [namespace_name, func_name] = MakeFunctionName(root->funcname, "FuncCallTransform");

  std::unique_ptr<AbstractExpression> result;
  const auto agg_fun_type = AggregateType(namespace_name, func_name);
  if (!agg_fun_type.has_value()) {
    // normal functions (built-in functions or UDFs)
    std::vector<std::unique_ptr<AbstractExpression>> children;

    for (int i = 0; i < list_length(root->args); i++) {
      auto *expr_node = static_cast<Node *>(list_nth(root->args, i));
      children.emplace_back(ExprTransform(parse_result, expr_node, nullptr));
    }
    result = std::make_unique<FunctionExpression>(std::move(func_name), SqlType(SqlTypeId::Invalid),
                                                  std::move(children), std::move(namespace_name));
  } else {
    // aggregate function
    std::vector<std::unique_ptr<AbstractExpression>> children;
    if (root->agg_star) {
      children.emplace_back(std::make_unique<StarExpression>());
      result = std::make_unique<AggregateExpression>(*agg_fun_type, std::move(children),
                                                     root->agg_distinct);
    } else if (list_length(root->args) == 1) {
      auto *expr_node = static_cast<Node *>(linitial(root->args));
      children.emplace_back(ExprTransform(parse_result, expr_node, nullptr));
      result = std::make_unique<AggregateExpression>(*agg_fun_type, std::move(children),
                                                     root->agg_distinct);
    } else {
      fmt::print("FuncCallTransform: aggregate must have exactly one argument\n");
      throw PARSER_EXCEPTION("FuncCallTransform: aggregate must have exactly one argument");
    }
  }
  return result;
}

// Postgres.NullTest -> noisepage.OperatorExpression
std::unique_ptr<AbstractExpression> PostgresParser::NullTestTransform(ParseResult *parse_result,
                                                                      NullTest *root) {
  if (root == nullptr) { return nullptr; }

  std::vector<std::unique_ptr<AbstractExpression>> children;
  children.emplace_back(ExprTransform(parse_result, reinterpret_cast<Node *>(root->arg), nullptr));

  ExpressionType type = root->nulltesttype == IS_NULL ? ExpressionType::OPERATOR_IS_NULL
                                                      : ExpressionType::OPERATOR_IS_NOT_NULL;

  // IS [NOT] NULL is never NULL itself
  return std::make_unique<OperatorExpression>(type, SqlType(SqlTypeId::Boolean),
                                              std::move(children));
}

// Postgres.ParamRef -> noisepage.ParameterValueExpression
std::unique_ptr<AbstractExpression>
PostgresParser::ParamRefTransform(DB7_MAYBE_UNUSED ParseResult *parse_result, ParamRef *root) {
  return std::make_unique<ParameterValueExpression>(root->number - 1);
}

// Postgres.SubLink -> noisepage.SubqueryExpression / ComparisonExpression /
// OperatorExpression
std::unique_ptr<AbstractExpression> PostgresParser::SubqueryExprTransform(ParseResult *parse_result,
                                                                          SubLink *node) {
  if (node == nullptr) { return nullptr; }

  auto select_stmt = SelectTransform(parse_result, reinterpret_cast<SelectStmt *>(node->subselect));
  auto subquery_expr = std::make_unique<SubqueryExpression>(std::move(select_stmt));
  std::vector<std::unique_ptr<AbstractExpression>> children;
  std::unique_ptr<AbstractExpression> result;

  switch (node->subLinkType) {
  case ANY_SUBLINK: {
    // "x IN (SELECT ...)" has operName == NIL.
    // "x = ANY (SELECT ...)" has operName == ["="], which means the same thing.
    // Anything else, like "x > ANY (SELECT ...)", isn't an IN.
    if (node->operName != nullptr && std::strcmp(strVal(llast(node->operName)), "=") != 0) {
      throw PARSER_EXCEPTION("SubqueryExprTransform: only IN and = ANY are supported");
    }
    subquery_expr->SetKind(SubqueryKind::In);
    auto col_expr =
        nodeTag(node->testexpr) == T_RowExpr
            ? RowExprTransform(parse_result, reinterpret_cast<RowExpr *>(node->testexpr))
            : ExprTransform(parse_result, node->testexpr, nullptr);
    children.emplace_back(std::move(col_expr));
    children.emplace_back(std::move(subquery_expr));
    result =
        std::make_unique<ComparisonExpression>(ExpressionType::COMPARE_IN, std::move(children));
    break;
  }
  case EXISTS_SUBLINK: {
    subquery_expr->SetKind(SubqueryKind::Exists);
    children.emplace_back(std::move(subquery_expr));
    result = std::make_unique<OperatorExpression>(ExpressionType::OPERATOR_EXISTS,
                                                  SqlType(SqlTypeId::Boolean), std::move(children));
    break;
  }
  case EXPR_SUBLINK: {
    subquery_expr->SetKind(SubqueryKind::Scalar);
    result = std::move(subquery_expr);
    break;
  }
  default: {
    fmt::print("SubqueryExprTransform: sublink type {} unsupported\n",
               static_cast<int>(node->subLinkType));
    throw PARSER_EXCEPTION("SubqueryExprTransform: unsupported sublink type");
  }
  }

  return result;
}

// Postgres.TypeCast -> noisepage.TypeCastExpression
std::unique_ptr<AbstractExpression> PostgresParser::TypeCastTransform(ParseResult *parse_result,
                                                                      TypeCast *root) {
  // nullable is a placeholder: a cast is NULL exactly when its argument is,
  // which only the binder knows
  SqlType type = TypeNameToSqlType(root->typeName);
  std::vector<std::unique_ptr<AbstractExpression>> children;
  children.emplace_back(ExprTransform(parse_result, root->arg, nullptr));
  return std::make_unique<TypeCastExpression>(type, std::move(children));
}

// TypeName.typmods -> integers, e.g. DECIMAL(10, 2) -> {10, 2}
std::vector<int64_t> PostgresParser::TypeModifiersTransform(TypeName *type_name) {
  std::vector<int64_t> mods;
  for (int i = 0; i < list_length(type_name->typmods); i++) {
    auto *node = static_cast<Node *>(list_nth(type_name->typmods, i));
    if (nodeTag(node) != T_A_Const) {
      ThrowUnsupported("TypeModifiersTransform", "type modifier", static_cast<int>(nodeTag(node)));
    }
    auto *c = reinterpret_cast<A_Const *>(node);
    if (c->isnull || nodeTag(&c->val) != T_Integer) {
      ThrowUnsupported("TypeModifiersTransform", "type modifier value",
                       static_cast<int>(nodeTag(&c->val)));
    }
    mods.push_back(PgIntVal(&c->val));
  }
  return mods;
}

// DECIMAL -> (18, 3), DECIMAL(p) -> (p, 0), DECIMAL(p, s) -> (p, s).
// Range-checked here because SqlType stores them as u8: DECIMAL(1000) would
// otherwise silently wrap into a valid-looking precision.
std::pair<u8, u8> PostgresParser::DecimalParams(const std::vector<int64_t> &mods) {
  if (mods.empty()) return {18, 3};
  const int64_t precision = mods[0];
  const int64_t scale = mods.size() > 1 ? mods[1] : 0;
  if (mods.size() > 2 || precision < 1 || precision > 38 || scale < 0 || scale > precision) {
    throw PARSER_EXCEPTION("DECIMAL precision must be 1..38 and scale 0..precision");
  }
  return {static_cast<u8>(precision), static_cast<u8>(scale)};
}

// Postgres.TypeName -> SqlType
SqlType PostgresParser::TypeNameToSqlType(TypeName *type_name) {
  SqlType type(ColumnDefinition::StrToValueType(PgStrVal(llast(type_name->names))));
  if (type.id == SqlTypeId::Decimal) {
    auto [precision, scale] = DecimalParams(TypeModifiersTransform(type_name));
    type.precision = precision;
    type.scale = scale;
  }
  return type;
}

// Postgres.A_Const -> noisepage.ConstantValueExpression
std::unique_ptr<AbstractExpression>
PostgresParser::ValueTransform(DB7_MAYBE_UNUSED ParseResult *parse_result, A_Const *root) {
  // NULL literals no longer have their own node type
  if (root->isnull) {
    // the binder decides the type, from where the NULL is used
    return std::make_unique<ConstantValueExpression>(SqlType(SqlTypeId::Unknown), Val(true));
  }

  switch (nodeTag(&root->val)) {
  case T_Integer: {
    return std::make_unique<ConstantValueExpression>(SqlType(SqlTypeId::Integer),
                                                     Integer(PgIntVal(&root->val)));
  }

  case T_String: { // '18' can be a number, so here too the binder decides the type
    auto string_val = ValueUtil::CreateStringVal(std::string_view{strVal(&root->val)});
    return std::make_unique<ConstantValueExpression>(SqlType(SqlTypeId::Unknown), string_val.first,
                                                     std::move(string_val.second));
  }

  case T_Boolean: { // TRUE / FALSE (their own node kind since Postgres 15)
    return std::make_unique<ConstantValueExpression>(SqlType(SqlTypeId::Boolean),
                                                     BoolVal(root->val.boolval.boolval));
  }

  case T_Float: {
    // Per Postgres, T_Float just means that the string looks like a number.
    // T_Float is also used for oversized ints, e.g. BIGINT.
    const char *str = root->val.fval.fval;
    if (std::strpbrk(str, ".eE") == nullptr) {
      return std::make_unique<ConstantValueExpression>(SqlType(SqlTypeId::BigInt),
                                                       Integer(std::stoll(str)));
    }
    return std::make_unique<ConstantValueExpression>(SqlType(SqlTypeId::Double),
                                                     Real(std::stod(str)));
  }

  default: {
    fmt::print("ValueTransform: value type {} unsupported\n",
               static_cast<int>(nodeTag(&root->val)));
    throw PARSER_EXCEPTION("ValueTransform: unsupported value type");
  }
  }
}

std::unique_ptr<SelectStatement> PostgresParser::SelectTransform(ParseResult *parse_result,
                                                                 SelectStmt *root) {
  std::unique_ptr<SelectStatement> result{};

  if (root->distinctClause != nullptr && linitial(root->distinctClause) != nullptr) {
    throw PARSER_EXCEPTION("DISTINCT ON is not supported");
  }

  switch (root->op) {
  case SETOP_NONE: {
    auto target = TargetTransform(parse_result, root->targetList);
    auto from = FromTransform(parse_result, root);
    auto select_distinct = root->distinctClause != nullptr;
    auto groupby = GroupByTransform(parse_result, root->groupClause, root->havingClause);
    auto orderby = OrderByTransform(parse_result, root->sortClause);
    auto where = WhereTransform(parse_result, root->whereClause);
    auto with = WithTransform(parse_result, root->withClause);

    auto limit = LimitTransform(parse_result, root);

    result = std::make_unique<SelectStatement>(std::move(target), select_distinct, std::move(from),
                                               where, std::move(groupby), std::move(orderby),
                                               std::move(limit), std::move(with));
    break;
  }
  default: {
    fmt::print("SelectTransform: set operation {} unsupported\n", static_cast<int>(root->op));
    throw PARSER_EXCEPTION("SelectTransform: unsupported set operation");
  }
  }

  return result;
}

// The name of a column in a SELECT list, also when it has no AS.
static std::string ColumnName(ResTarget *target);

// How good a name is. A cast and CASE only use their own name if there is no better one inside.
enum class NameStrength { NONE, WEAK, STRONG };

// The same rules as FigureColnameInternal in Postgres. Leaves name alone if it returns NONE.
static NameStrength FindColumnName(Node *node, std::string *name) {
  if (node == nullptr) return NameStrength::NONE;

  switch (nodeTag(node)) {
  case T_ColumnRef: { // u.id is called id
    auto *last = static_cast<Node *>(llast(reinterpret_cast<ColumnRef *>(node)->fields));
    if (nodeTag(last) != T_String) return NameStrength::NONE; // *
    *name = strVal(last);
    return NameStrength::STRONG;
  }
  case T_FuncCall:
    *name = strVal(llast(reinterpret_cast<FuncCall *>(node)->funcname));
    return NameStrength::STRONG;
  case T_CoalesceExpr: *name = "coalesce"; return NameStrength::STRONG;
  case T_RowExpr: *name = "row"; return NameStrength::STRONG;
  case T_A_Expr:
    if (reinterpret_cast<A_Expr *>(node)->kind != AEXPR_NULLIF) return NameStrength::NONE;
    *name = "nullif";
    return NameStrength::STRONG;
  case T_SubLink: {
    auto *link = reinterpret_cast<SubLink *>(node);
    if (link->subLinkType == EXISTS_SUBLINK) {
      *name = "exists";
      return NameStrength::STRONG;
    }
    if (link->subLinkType != EXPR_SUBLINK) return NameStrength::NONE; // IN
    // (SELECT max(id) FROM users) is called max
    List *targets = reinterpret_cast<SelectStmt *>(link->subselect)->targetList;
    if (targets == nullptr) return NameStrength::NONE;
    *name = ColumnName(static_cast<ResTarget *>(linitial(targets)));
    return NameStrength::STRONG;
  }
  case T_CaseExpr: {
    auto *default_result = reinterpret_cast<Node *>(reinterpret_cast<CaseExpr *>(node)->defresult);
    if (FindColumnName(default_result, name) == NameStrength::STRONG) return NameStrength::STRONG;
    *name = "case";
    return NameStrength::WEAK;
  }
  case T_TypeCast: { // id::text is called id, and 5::text is called text
    auto *cast = reinterpret_cast<TypeCast *>(node);
    if (FindColumnName(cast->arg, name) == NameStrength::STRONG) return NameStrength::STRONG;
    *name = strVal(llast(cast->typeName->names));
    return NameStrength::WEAK;
  }
  default: return NameStrength::NONE;
  }
}

static std::string ColumnName(ResTarget *target) {
  if (target->name != nullptr) return target->name; // AS
  std::string name = "?column?";
  FindColumnName(target->val, &name);
  return name;
}

// Postgres.SelectStmt.targetList -> noisepage.SelectStatement.select_
std::vector<ManagedPointer<AbstractExpression>>
PostgresParser::TargetTransform(ParseResult *parse_result, List *root) {
  // Postgres parses 'SELECT;' to nullptr
  if (root == nullptr) { throw PARSER_EXCEPTION("TargetTransform: root==null."); }

  std::vector<ManagedPointer<AbstractExpression>> result{};
  for (int i = 0; i < list_length(root); i++) {
    auto *target = static_cast<ResTarget *>(list_nth(root, i));
    auto expr = ExprTransform(parse_result, target->val, target->name);
    expr->SetExpressionName(ColumnName(target));
    auto expr_managed = ManagedPointer(expr);
    parse_result->AddExpression(std::move(expr));
    result.emplace_back(expr_managed);
  }
  return result;
}

// One item of a FROM clause, or one side of a JOIN
std::unique_ptr<TableRef> PostgresParser::FromItemTransform(ParseResult *parse_result, Node *node) {
  switch (nodeTag(node)) {
  case T_RangeVar: return RangeVarTransform(parse_result, reinterpret_cast<RangeVar *>(node));
  case T_RangeSubselect:
    return RangeSubselectTransform(parse_result, reinterpret_cast<RangeSubselect *>(node));
  case T_JoinExpr:
    return TableRef::CreateTableRefByJoin(
        JoinTransform(parse_result, reinterpret_cast<JoinExpr *>(node)));
  default: ThrowUnsupported("FromItemTransform", "FROM item type", static_cast<int>(nodeTag(node)));
  }
}

// Postgres.SelectStmt.fromClause -> noisepage.TableRef
std::unique_ptr<TableRef> PostgresParser::FromTransform(ParseResult *parse_result,
                                                        SelectStmt *select_root) {
  List *root = select_root->fromClause;

  // Postgres parses 'SELECT 1' (no FROM) to nullptr
  if (root == nullptr) { return nullptr; }

  if (list_length(root) == 1) {
    return FromItemTransform(parse_result, static_cast<Node *>(linitial(root)));
  }

  // FROM a, b, c
  std::vector<std::unique_ptr<TableRef>> refs{};
  for (int i = 0; i < list_length(root); i++) {
    refs.emplace_back(FromItemTransform(parse_result, static_cast<Node *>(list_nth(root, i))));
  }
  return TableRef::CreateTableRefByList(std::move(refs));
}

// Postgres.SelectStmt.groupClause -> noisepage.GroupByDescription
std::unique_ptr<GroupByDescription>
PostgresParser::GroupByTransform(ParseResult *parse_result, List *group, Node *having_node) {
  if (group == nullptr && having_node == nullptr) { return nullptr; }

  std::vector<ManagedPointer<AbstractExpression>> columns;
  for (int i = 0; i < list_length(group); i++) {
    auto *temp = static_cast<Node *>(list_nth(group, i));
    auto expr = ExprTransform(parse_result, temp, nullptr);
    auto expr_ptr = ManagedPointer(expr);
    parse_result->AddExpression(std::move(expr));
    columns.emplace_back(expr_ptr);
  }

  auto having = ManagedPointer<AbstractExpression>(nullptr);
  if (having_node != nullptr) {
    auto expr = ExprTransform(parse_result, having_node, nullptr);
    having = ManagedPointer(expr);
    parse_result->AddExpression(std::move(expr));
  }

  return std::make_unique<GroupByDescription>(std::move(columns), having);
}
std::unique_ptr<OrderByDescription> PostgresParser::OrderByTransform(ParseResult *parse_result,
                                                                     List *order) {
  if (order == nullptr) { return nullptr; }

  std::vector<OrderType> types;
  std::vector<ManagedPointer<AbstractExpression>> exprs;

  for (int i = 0; i < list_length(order); i++) {
    auto *temp = static_cast<Node *>(list_nth(order, i));
    if (nodeTag(temp) != T_SortBy) {
      ThrowUnsupported("OrderByTransform", "ORDER BY item type", static_cast<int>(nodeTag(temp)));
    }
    auto *sort = reinterpret_cast<SortBy *>(temp);
    if (sort->sortby_nulls != SORTBY_NULLS_DEFAULT) {
      throw PARSER_EXCEPTION("NULLS FIRST / NULLS LAST is not supported");
    }

    switch (sort->sortby_dir) {
    case SORTBY_DESC: types.emplace_back(kOrderDesc); break;
    case SORTBY_ASC:
    case SORTBY_DEFAULT: types.emplace_back(kOrderAsc); break;
    default: // SORTBY_USING
      ThrowUnsupported("OrderByTransform", "sort direction", static_cast<int>(sort->sortby_dir));
    }

    auto expr = ExprTransform(parse_result, sort->node, nullptr);
    auto expr_ptr = ManagedPointer(expr);
    parse_result->AddExpression(std::move(expr));
    exprs.emplace_back(expr_ptr);
  }

  return std::make_unique<OrderByDescription>(std::move(types), std::move(exprs));
}

// Postgres.SelectStmt.whereClause -> noisepage.AbstractExpression
ManagedPointer<AbstractExpression> PostgresParser::WhereTransform(ParseResult *parse_result,
                                                                  Node *root) {
  if (root == nullptr) { return nullptr; }
  auto expr = ExprTransform(parse_result, root, nullptr);
  auto result = ManagedPointer(expr);
  parse_result->AddExpression(std::move(expr));
  return result;
}

// Postgres.SelectStmt.limitCount and limitOffset -> noisepage.LimitDescription
std::unique_ptr<LimitDescription> PostgresParser::LimitTransform(ParseResult *parse_result,
                                                                 SelectStmt *root) {
  if (root->limitOption == LIMIT_OPTION_WITH_TIES) {
    throw PARSER_EXCEPTION("FETCH FIRST ... WITH TIES is not supported");
  }
  // LIMIT ALL and LIMIT NULL are the same as no LIMIT
  const auto transform = [&](Node *node) -> ManagedPointer<AbstractExpression> {
    if (node == nullptr) return nullptr;
    if (nodeTag(node) == T_A_Const && reinterpret_cast<A_Const *>(node)->isnull) return nullptr;
    auto expr = ExprTransform(parse_result, node, nullptr);
    const auto result = ManagedPointer(expr);
    parse_result->AddExpression(std::move(expr));
    return result;
  };
  const auto limit = transform(root->limitCount);
  const auto offset = transform(root->limitOffset);
  if (limit == nullptr && offset == nullptr) return nullptr;
  return std::make_unique<LimitDescription>(limit, offset);
}

// Postgres.JoinExpr -> noisepage.JoinDefinition
std::unique_ptr<JoinDefinition> PostgresParser::JoinTransform(ParseResult *parse_result,
                                                              JoinExpr *root) {
  if (root->isNatural) { throw PARSER_EXCEPTION("JoinTransform: NATURAL JOIN is not supported"); }

  JoinType type; // db7's JoinType; root->jointype is Postgres's
  switch (root->jointype) {
  case JOIN_INNER: type = JoinType::INNER; break;
  case JOIN_LEFT: type = JoinType::LEFT; break;
  case JOIN_FULL: type = JoinType::OUTER; break;
  case JOIN_RIGHT: type = JoinType::RIGHT; break;
  case JOIN_SEMI: type = JoinType::SEMI; break;
  default: ThrowUnsupported("JoinTransform", "join type", static_cast<int>(root->jointype));
  }

  auto left = FromItemTransform(parse_result, root->larg);
  auto right = FromItemTransform(parse_result, root->rarg);

  // USING has no ON condition either, so don't mistake it for a CROSS JOIN
  if (root->usingClause != nullptr) {
    throw PARSER_EXCEPTION("JoinTransform: JOIN ... USING is not supported");
  }

  auto expr = ExprTransform(parse_result, root->quals, nullptr);
  auto condition = ManagedPointer(expr);
  parse_result->AddExpression(std::move(expr));

  return std::make_unique<JoinDefinition>(type, std::move(left), std::move(right), condition);
}

AliasType PostgresParser::AliasTransform(Alias *root) {
  if (root == nullptr) { return AliasType(""); }
  return AliasType(root->aliasname);
}

// Postgres.RangeVar -> noisepage.TableRef
std::unique_ptr<TableRef>
PostgresParser::RangeVarTransform(DB7_MAYBE_UNUSED ParseResult *parse_result, RangeVar *root) {
  auto table_name = root->relname == nullptr ? "" : root->relname;
  auto schema_name = root->schemaname == nullptr ? "" : root->schemaname;
  auto database_name = root->catalogname == nullptr ? "" : root->catalogname;

  auto table_info = std::make_unique<TableInfo>(table_name, schema_name, database_name);
  auto alias = AliasTransform(root->alias);
  auto result = TableRef::CreateTableRefByName(alias, std::move(table_info));
  return result;
}

// Postgres.RangeSubselect -> noisepage.TableRef
std::unique_ptr<TableRef> PostgresParser::RangeSubselectTransform(ParseResult *parse_result,
                                                                  RangeSubselect *root) {
  auto select = SelectTransform(parse_result, reinterpret_cast<SelectStmt *>(root->subquery));
  if (select == nullptr) { return nullptr; }
  auto alias = AliasTransform(root->alias);
  auto result = TableRef::CreateTableRefBySelect(alias, std::move(select));
  return result;
}

// // Postgres.CopyStmt -> noisepage.CopyStatement
// std::unique_ptr<CopyStatement>
// PostgresParser::CopyTransform(ParseResult *parse_result, CopyStmt *root) {
//   static constexpr char k_delimiter_tok[] = "delimiter";
//   static constexpr char k_format_tok[] = "format";
//   static constexpr char k_quote_tok[] = "quote";
//   static constexpr char k_escape_tok[] = "escape";

//   std::unique_ptr<TableRef> table;
//   std::unique_ptr<SelectStatement> select_stmt;
//   if (root->relation != nullptr) {
//     table = RangeVarTransform(parse_result, root->relation);
//   } else {
//     select_stmt = SelectTransform(parse_result,
//                                   reinterpret_cast<SelectStmt
//                                   *>(root->query));
//   }

//   auto file_path = root->filename != nullptr ? root->filename : "";
//   auto is_from = root->is_from;

//   char delimiter = ',';
//   ExternalFileFormat format = ExternalFileFormat::CSV;
//   char quote = '"';
//   char escape = '"';
//   if (root->options != nullptr) {
//     for (ListCell *cell = root->options_->head; cell != nullptr;
//          cell = cell->next) {
//       auto def_elem = reinterpret_cast<DefElem *>(cell->data.ptr_value);

//       if (strncmp(def_elem->defname_, k_format_tok, sizeof(k_format_tok)) ==
//           0) {
//         auto format_cstr = reinterpret_cast<value
//         *>(def_elem->arg_)->val_.str_;
//         // lowercase
//         if (strcmp(format_cstr, "csv") == 0) {
//           format = ExternalFileFormat::CSV;
//         } else if (strcmp(format_cstr, "binary") == 0) {
//           format = ExternalFileFormat::BINARY;
//         }
//       }

//       if (strncmp(def_elem->defname_, k_delimiter_tok,
//                   sizeof(k_delimiter_tok)) == 0) {
//         delimiter = *(reinterpret_cast<value *>(def_elem->arg_)->val_.str_);
//       }

//       if (strncmp(def_elem->defname_, k_quote_tok, sizeof(k_quote_tok)) == 0)
//       {
//         quote = *(reinterpret_cast<value *>(def_elem->arg_)->val_.str_);
//       }

//       if (strncmp(def_elem->defname_, k_escape_tok, sizeof(k_escape_tok)) ==
//           0) {
//         escape = *(reinterpret_cast<value *>(def_elem->arg_)->val_.str_);
//       }
//     }
//   }

//   auto result = std::make_unique<CopyStatement>(
//       std::move(table), std::move(select_stmt), file_path, format, is_from,
//       delimiter, quote, escape);
//   return result;
// }
// Postgres uses NULL for "not given"; our constructors want "".
static const char *OrEmpty(const char *s) { return s != nullptr ? s : ""; }

// RangeVar -> TableInfo (table, schema, database)
static std::unique_ptr<TableInfo> MakeTableInfo(const RangeVar *rv) {
  return std::make_unique<TableInfo>(OrEmpty(rv->relname), OrEmpty(rv->schemaname),
                                     OrEmpty(rv->catalogname));
}

// List of String nodes -> vector of std::string. A null list gives {}.
static std::vector<std::string> StringList(const List *list) {
  std::vector<std::string> out;
  for (int i = 0; i < list_length(list); i++) { out.emplace_back(PgStrVal(list_nth(list, i))); }
  return out;
}

// List of String nodes naming columns, tables, ... -> vector of Identifier. A null list gives {}.
static std::vector<Identifier> IdentifierList(const List *list) {
  std::vector<Identifier> out;
  out.reserve(list_length(list));
  for (int i = 0; i < list_length(list); i++) { out.emplace_back(PgStrVal(list_nth(list, i))); }
  return out;
}

// The string value of an option like FORMAT csv or DELIMITER ','.
static const char *DefElemString(const DefElem *def) {
  if (def->arg == nullptr || nodeTag(def->arg) != T_String) {
    throw PARSER_EXCEPTION(fmt::format("option \"{}\" expects a string value", def->defname));
  }
  return PgStrVal(def->arg);
}

// Postgres type name (as the grammar produces it: int4, int8, float8, bpchar,
// ...) -> function parameter / return type.
static BaseFunctionParameter::DataType FuncDataTypeFromPgName(const char *name) {
  std::string_view n{name};
  if (n == "int" || n == "int4") return BaseFunctionParameter::DataType::INT;
  if (n == "varchar") return BaseFunctionParameter::DataType::VARCHAR;
  if (n == "int8") return BaseFunctionParameter::DataType::BIGINT;
  if (n == "int2") return BaseFunctionParameter::DataType::SMALLINT;
  if (n == "double" || n == "float8") return BaseFunctionParameter::DataType::DOUBLE;
  if (n == "real" || n == "float4") return BaseFunctionParameter::DataType::FLOAT;
  if (n == "text") return BaseFunctionParameter::DataType::TEXT;
  if (n == "bpchar") return BaseFunctionParameter::DataType::CHAR;
  if (n == "tinyint") return BaseFunctionParameter::DataType::TINYINT;
  if (n == "bool") return BaseFunctionParameter::DataType::BOOL;
  throw PARSER_EXCEPTION(fmt::format("unsupported function data type \"{}\"", name));
}

// //
// ---------------------------------------------------------------------------
// // COPY
// //
// ---------------------------------------------------------------------------

// // Postgres.CopyStmt -> noisepage.CopyStatement
// std::unique_ptr<CopyStatement>
// PostgresParser::CopyTransform(ParseResult *parse_result, CopyStmt *root) {
//   std::unique_ptr<TableRef> table;
//   std::unique_ptr<SelectStatement> select_stmt;
//   if (root->relation != nullptr) {
//     table = RangeVarTransform(parse_result, root->relation);
//   } else {
//     if (root->query == nullptr || nodeTag(root->query) != T_SelectStmt) {
//       throw PARSER_EXCEPTION("CopyTransform: only COPY (SELECT ...) is
//       supported");
//     }
//     select_stmt = SelectTransform(parse_result,
//                                   reinterpret_cast<SelectStmt
//                                   *>(root->query));
//   }

//   const char *file_path = OrEmpty(root->filename);
//   bool is_from = root->is_from;

//   char delimiter = ',';
//   ExternalFileFormat format = ExternalFileFormat::CSV;
//   char quote = '"';
//   char escape = '"';

//   for (int i = 0; i < list_length(root->options); i++) {
//     auto *def_elem = static_cast<DefElem *>(list_nth(root->options, i));

//     if (std::strcmp(def_elem->defname, "format") == 0) {
//       const char *value = DefElemString(def_elem);
//       if (strcasecmp(value, "csv") == 0) {
//         format = ExternalFileFormat::CSV;
//       } else if (strcasecmp(value, "binary") == 0) {
//         format = ExternalFileFormat::BINARY;
//       } else {
//         throw PARSER_EXCEPTION(
//             fmt::format("CopyTransform: unsupported format \"{}\"", value));
//       }
//     } else if (std::strcmp(def_elem->defname, "delimiter") == 0) {
//       delimiter = DefElemString(def_elem)[0];
//     } else if (std::strcmp(def_elem->defname, "quote") == 0) {
//       quote = DefElemString(def_elem)[0];
//     } else if (std::strcmp(def_elem->defname, "escape") == 0) {
//       escape = DefElemString(def_elem)[0];
//     }
//     // Other options (HEADER, NULL, ...) are ignored, as before.
//   }

//   return std::make_unique<CopyStatement>(std::move(table),
//   std::move(select_stmt),
//                                          file_path, format, is_from,
//                                          delimiter, quote, escape);
// }

// ---------------------------------------------------------------------------
// CREATE
// ---------------------------------------------------------------------------

std::unique_ptr<ForeignKeyDefinition>
PostgresParser::ForeignKeyTransform(std::vector<Identifier> sources, Constraint *constraint) {
  if (constraint->pk_attrs == nullptr) {
    throw NOT_IMPLEMENTED_EXCEPTION("foreign key must list referenced columns");
  }
  auto *ref = constraint->pktable;
  return std::make_unique<ForeignKeyDefinition>(
      std::move(sources), IdentifierList(constraint->pk_attrs), ref->relname,
      OrEmpty(ref->schemaname), CharToActionType(constraint->fk_del_action),
      CharToActionType(constraint->fk_upd_action), CharToMatchType(constraint->fk_matchtype));
}

// Postgres.CreateStmt -> noisepage.CreateStatement
std::unique_ptr<SQLStatement> PostgresParser::CreateTransform(ParseResult *parse_result,
                                                              CreateStmt *root) {
  auto table_info = MakeTableInfo(root->relation);

  std::vector<std::unique_ptr<ColumnDefinition>> columns;
  std::vector<std::unique_ptr<ForeignKeyDefinition>> foreign_keys;
  std::vector<std::vector<Identifier>> unique_keys;
  std::vector<std::vector<Identifier>> primary_keys;
  std::vector<ManagedPointer<AbstractExpression>> checks;

  for (int i = 0; i < list_length(root->tableElts); i++) {
    auto *node = static_cast<Node *>(list_nth(root->tableElts, i));
    switch (nodeTag(node)) {
    case T_ColumnDef: {
      auto res = ColumnDefTransform(parse_result, reinterpret_cast<ColumnDef *>(node));
      const std::vector<Identifier> key{res.col_->GetColumnName()};
      if (res.is_primary_) { primary_keys.push_back(key); }
      if (res.is_unique_) { unique_keys.push_back(key); }
      checks.insert(checks.end(), res.checks_.begin(), res.checks_.end());
      foreign_keys.insert(foreign_keys.end(), std::make_move_iterator(res.fks_.begin()),
                          std::make_move_iterator(res.fks_.end()));
      columns.emplace_back(std::move(res.col_));
      break;
    }
    case T_Constraint: {
      // Table-level constraints, e.g. PRIMARY KEY (a, b)
      auto *constraint = reinterpret_cast<Constraint *>(node);
      switch (constraint->contype) {
      case CONSTR_PRIMARY: {
        primary_keys.emplace_back(IdentifierList(constraint->keys));
        break;
      }
      case CONSTR_UNIQUE: {
        unique_keys.emplace_back(IdentifierList(constraint->keys));
        break;
      }
      case CONSTR_FOREIGN: {
        foreign_keys.emplace_back(
            ForeignKeyTransform(IdentifierList(constraint->fk_attrs), constraint));
        break;
      }
      case CONSTR_CHECK: {
        auto expr = ExprTransform(parse_result, constraint->raw_expr, nullptr);
        checks.emplace_back(ManagedPointer(expr));
        parse_result->AddExpression(std::move(expr));
        break;
      }
      default: {
        fmt::print("CreateTransform: constraint of type {} not supported\n",
                   static_cast<int>(constraint->contype));
        throw NOT_IMPLEMENTED_EXCEPTION("CreateTransform error");
      }
      }
      break;
    }
    default: {
      fmt::print("CreateTransform: tableElt type {} not supported\n",
                 static_cast<int>(nodeTag(node)));
      throw NOT_IMPLEMENTED_EXCEPTION("CreateTransform error");
    }
    }
  }

  return std::make_unique<CreateTableStatement>(
      std::move(table_info), CreateStatement::CreateType::kTable, std::move(columns),
      std::move(foreign_keys), std::move(primary_keys), std::move(unique_keys), std::move(checks),
      root->if_not_exists);
}

// Postgres.CreatedbStmt -> noisepage.CreateStatement
std::unique_ptr<SQLStatement>
PostgresParser::CreateDatabaseTransform(DB7_MAYBE_UNUSED ParseResult *parse_result,
                                        CreatedbStmt *root) {
  auto table_info = std::make_unique<TableInfo>("", "", root->dbname);
  std::vector<std::unique_ptr<ColumnDefinition>> columns;
  std::vector<std::unique_ptr<ColumnDefinition>> foreign_keys;
  // TODO(WAN): per the old system, more options need to be converted
  return std::make_unique<CreateDatabaseStatement>(std::move(table_info),
                                                   CreateStatement::kDatabase);
}

// Postgres.CreateFunctionStmt -> noisepage.CreateFunctionStatement
std::unique_ptr<SQLStatement> PostgresParser::CreateFunctionTransform(ParseResult *parse_result,
                                                                      CreateFunctionStmt *root) {
  if (root->is_procedure) { throw PARSER_EXCEPTION("CREATE PROCEDURE is not supported"); }
  if (root->sql_body != nullptr) {
    throw PARSER_EXCEPTION("BEGIN ATOMIC function bodies are not supported");
  }
  if (root->returnType == nullptr) {
    throw PARSER_EXCEPTION("CreateFunctionTransform: RETURNS type is required");
  }

  bool replace = root->replace;

  std::vector<std::unique_ptr<FuncParameter>> func_parameters;
  for (int i = 0; i < list_length(root->parameters); i++) {
    auto *node = static_cast<Node *>(list_nth(root->parameters, i));
    if (nodeTag(node) == T_FunctionParameter) {
      func_parameters.emplace_back(
          FunctionParameterTransform(parse_result, reinterpret_cast<FunctionParameter *>(node)));
    }
    // TODO(WAN): previous code just ignored other node types
  }

  auto return_type = ReturnTypeTransform(parse_result, root->returnType);

  auto [namespace_name, func_name] = MakeFunctionName(root->funcname, "CreateFunctionTransform");

  std::vector<std::string> func_body;
  AsType as_type = AsType::INVALID;
  PLType pl_type = PLType::INVALID;

  for (int i = 0; i < list_length(root->options); i++) {
    auto *def_elem = static_cast<DefElem *>(list_nth(root->options, i));
    if (std::strcmp(def_elem->defname, "as") == 0) {
      // AS 'body'  or  AS 'obj_file', 'link_symbol'
      func_body = StringList(reinterpret_cast<List *>(def_elem->arg));
      as_type = func_body.size() > 1 ? AsType::EXECUTABLE : AsType::QUERY_STRING;
    } else if (std::strcmp(def_elem->defname, "language") == 0) {
      const char *lang = DefElemString(def_elem);
      if (std::strcmp(lang, "plpgsql") == 0) {
        pl_type = PLType::PL_PGSQL;
      } else if (std::strcmp(lang, "c") == 0) {
        pl_type = PLType::PL_C;
      } else {
        throw PARSER_EXCEPTION(
            fmt::format("CreateFunctionTransform: language \"{}\" not supported", lang));
      }
    }
  }

  return std::make_unique<CreateFunctionStatement>(
      replace, std::move(func_name), std::move(namespace_name), std::move(func_body),
      std::move(return_type), std::move(func_parameters), pl_type, as_type);
}

// Postgres.IndexStmt -> noisepage.CreateStatement
std::unique_ptr<SQLStatement> PostgresParser::CreateIndexTransform(ParseResult *parse_result,
                                                                   IndexStmt *root) {
  auto unique = root->unique;
  (void)unique;
  assert(root->relation->relname != nullptr && "It can't be empty. See postgres spec.");

  const char *table_name = root->relation->relname;
  auto table_info = MakeTableInfo(root->relation);

  const bool no_name = root->idxname == nullptr;
  std::string index_name = no_name ? table_name : root->idxname;

  std::vector<IndexAttr> index_attrs;
  for (int i = 0; i < list_length(root->indexParams); i++) {
    auto *index_elem = static_cast<IndexElem *>(list_nth(root->indexParams, i));
    if (index_elem->expr == nullptr) {
      index_attrs.emplace_back(index_elem->name);
      if (no_name) { index_name += "_" + std::string(index_elem->name); }
    } else {
      auto expr = ExprTransform(parse_result, index_elem->expr, nullptr);
      auto expr_ptr = ManagedPointer(expr);
      parse_result->AddExpression(std::move(expr));
      index_attrs.emplace_back(expr_ptr);
    }
  }

  if (no_name) { index_name += "_idx"; }

  // The grammar fills in "btree" when there is no USING clause.
  const char *access_method = root->accessMethod;
  IndexType index_type;
  if (std::strcmp(access_method, "invalid") == 0) {
    index_type = IndexType::INVALID;
  } else if (std::strcmp(access_method, "bwtree") == 0) {
    index_type = IndexType::BWTREE;
  } else if (std::strcmp(access_method, "btree") == 0 ||
             std::strcmp(access_method, "bplustree") == 0) {
    index_type = IndexType::BPLUSTREE;
  } else if (std::strcmp(access_method, "hash") == 0) {
    index_type = IndexType::HASH;
  } else {
    fmt::print("CreateIndexTransform: IndexType {} not supported\n", access_method);
    throw NOT_IMPLEMENTED_EXCEPTION("CreateIndexTransform error");
  }

  // return std::make_unique<CreateIndexStatement>(std::move(table_info), index_type, unique,
  //                                          Identifier(std::move(index_name)),
  //                                          std::move(index_attrs));
  return std::make_unique<CreateIndexStatement>(std::move(table_info), CreateStatement::kIndex,
                                                false);
}

// Postgres.CreateSchemaStmt -> noisepage.CreateStatement
std::unique_ptr<SQLStatement>
PostgresParser::CreateSchemaTransform(DB7_MAYBE_UNUSED ParseResult *parse_result,
                                      CreateSchemaStmt *root) {
  const char *schema_name = nullptr;
  if (root->schemaname != nullptr) {
    schema_name = root->schemaname;
  } else {
    // CREATE SCHEMA AUTHORIZATION role: schema is named after the role
    assert(root->authrole != nullptr && "We need a schema name.");
    if (root->authrole->rolename == nullptr) {
      // AUTHORIZATION CURRENT_USER / SESSION_USER has no literal name
      throw PARSER_EXCEPTION("CreateSchemaTransform: schema name required");
    }
    schema_name = root->authrole->rolename;
  }

  if (root->schemaElts != nullptr) {
    throw PARSER_EXCEPTION("CreateSchemaTransform schema_element unsupported");
  }

  auto table_info = std::make_unique<TableInfo>("", schema_name, "");
  // return std::make_unique<CreateStatement>(std::move(table_info), root->if_not_exists);
  return std::make_unique<CreateSchemaStatement>(std::move(table_info), CreateStatement::kSchema,
                                                 root->if_not_exists);
}

// Postgres.CreateTrigStmt -> noisepage.CreateStatement
std::unique_ptr<SQLStatement> PostgresParser::CreateTriggerTransform(ParseResult *parse_result,
                                                                     CreateTrigStmt *root) {
  auto table_info = MakeTableInfo(root->relation);
  auto trigger_name = root->trigname;
  (void)trigger_name;

  std::vector<Identifier> trigger_funcnames = IdentifierList(root->funcname);
  std::vector<std::string> trigger_args = StringList(root->args);
  std::vector<Identifier> trigger_columns = IdentifierList(root->columns);

  auto trigger_when = WhenTransform(parse_result, root->whenClause);
  auto trigger_when_ptr = ManagedPointer(trigger_when);
  (void)trigger_when_ptr;
  if (trigger_when != nullptr) { parse_result->AddExpression(std::move(trigger_when)); }

  // Same bit layout as Postgres's catalog/pg_trigger.h: TRIGGER_TYPE_ROW is
  // bit 0, and root->timing / root->events already use TRIGGER_TYPE_* bits.
  constexpr int16_t kTriggerTypeRow = 1 << 0;
  int16_t trigger_type = 0;
  if (root->row) { trigger_type |= kTriggerTypeRow; }
  trigger_type |= root->timing;
  trigger_type |= root->events;

  // return std::make_unique<CreateStatement>(
  //     std::move(table_info), trigger_name, std::move(trigger_funcnames), std::move(trigger_args),
  //     std::move(trigger_columns), trigger_when_ptr, trigger_type);

  return std::make_unique<CreateTriggerStatement>(std::move(table_info), CreateStatement::kTrigger);
}

// Postgres.ViewStmt -> noisepage.CreateStatement
std::unique_ptr<SQLStatement> PostgresParser::CreateViewTransform(ParseResult *parse_result,
                                                                  ViewStmt *root) {
  auto view_name = root->view->relname;
  (void)view_name;

  if (nodeTag(root->query) != T_SelectStmt) {
    throw PARSER_EXCEPTION("CREATE VIEW as query only supports SELECT");
  }
  auto view_query = SelectTransform(parse_result, reinterpret_cast<SelectStmt *>(root->query));

  // return std::make_unique<CreateStatement>(view_name, std::move(view_query));
  return std::make_unique<CreateViewStatement>(nullptr, CreateStatement::kView);
}

// Postgres.ColumnDef -> noisepage.ColumnDefinition
PostgresParser::ColumnDefTransResult PostgresParser::ColumnDefTransform(ParseResult *parse_result,
                                                                        ColumnDef *root) {
  TypeName *type_name = root->typeName;

  // varchar(32) -> typmods = [A_Const 32], decimal(10, 2) -> [10, 2]
  const std::vector<int64_t> mods = TypeModifiersTransform(type_name);
  const int32_t varlen = mods.empty() ? -1 : static_cast<int32_t>(mods[0]);

  const char *datatype_name = PgStrVal(llast(type_name->names));
  auto datatype = ColumnDefinition::StrToDataType(datatype_name);

  u8 precision = 0;
  u8 scale = 0;
  if (datatype == ColumnDefinition::DataType::DECIMAL) {
    std::tie(precision, scale) = DecimalParams(mods);
  }

  std::vector<std::unique_ptr<ColumnDefinition>> foreign_keys;

  bool is_not_null = false;
  ColumnDefTransResult res;
  auto default_expr = ManagedPointer<AbstractExpression>(nullptr);

  for (int i = 0; i < list_length(root->constraints); i++) {
    auto *node = static_cast<Node *>(list_nth(root->constraints, i));
    // COLLATE clauses also show up in this list
    if (nodeTag(node) != T_Constraint) {
      ThrowUnsupported("ColumnDefTransform", "column option", static_cast<int>(nodeTag(node)));
    }
    auto *constraint = reinterpret_cast<Constraint *>(node);

    switch (constraint->contype) {
    case CONSTR_NULL: break;
    case CONSTR_NOTNULL: is_not_null = true; break;
    case CONSTR_PRIMARY: res.is_primary_ = true; break;
    case CONSTR_UNIQUE: res.is_unique_ = true; break;
    case CONSTR_FOREIGN: {
      std::vector<Identifier> sources;
      sources.emplace_back(root->colname);
      res.fks_.emplace_back(ForeignKeyTransform(std::move(sources), constraint));
      break;
    }
    case CONSTR_DEFAULT: {
      auto expr = ExprTransform(parse_result, constraint->raw_expr, nullptr);
      default_expr = ManagedPointer(expr);
      parse_result->AddExpression(std::move(expr));
      break;
    }
    case CONSTR_CHECK: {
      auto expr = ExprTransform(parse_result, constraint->raw_expr, nullptr);
      res.checks_.emplace_back(ManagedPointer(expr));
      parse_result->AddExpression(std::move(expr));
      break;
    }
    default:
      ThrowUnsupported("ColumnDefTransform", "constraint", static_cast<int>(constraint->contype));
    }
  }

  res.col_ = std::make_unique<ColumnDefinition>(root->colname, datatype, is_not_null, default_expr,
                                                varlen, precision, scale);
  return res;
}

// Postgres.FunctionParameter -> noisepage.FuncParameter
std::unique_ptr<FuncParameter>
PostgresParser::FunctionParameterTransform(DB7_MAYBE_UNUSED ParseResult *parse_result,
                                           FunctionParameter *root) {
  auto data_type = FuncDataTypeFromPgName(PgStrVal(llast(root->argType->names)));
  const char *param_name = OrEmpty(root->name);
  return std::make_unique<FuncParameter>(data_type, param_name);
}

// Postgres.TypeName -> noisepage.ReturnType
std::unique_ptr<ReturnType>
PostgresParser::ReturnTypeTransform(DB7_MAYBE_UNUSED ParseResult *parse_result, TypeName *root) {
  auto data_type = FuncDataTypeFromPgName(PgStrVal(llast(root->names)));
  return std::make_unique<ReturnType>(data_type);
}

// Postgres.Node -> noisepage.AbstractExpression (trigger WHEN condition)
std::unique_ptr<AbstractExpression> PostgresParser::WhenTransform(ParseResult *parse_result,
                                                                  Node *root) {
  return ExprTransform(parse_result, root, nullptr); // nullptr stays nullptr
}

// ---------------------------------------------------------------------------
// DELETE / DROP / TRUNCATE
// ---------------------------------------------------------------------------

// Postgres.DeleteStmt -> noisepage.DeleteStatement
// std::unique_ptr<DeleteStatement>
// PostgresParser::DeleteTransform(ParseResult *parse_result, DeleteStmt *root)
// {
//   if (root->usingClause != nullptr) {
//     throw PARSER_EXCEPTION(
//         "DeleteTransform: DELETE ... USING is not supported");
//   }
//   auto table = RangeVarTransform(parse_result, root->relation);
//   auto where = WhereTransform(parse_result, root->whereClause);
//   return std::make_unique<DeleteStatement>(std::move(table), where);
// }

// Postgres.DropStmt -> noisepage.DropStatement
// std::unique_ptr<DropStatement>
// PostgresParser::DropTransform(ParseResult *parse_result, DropStmt *root) {
//   switch (root->removeType) {
//   case OBJECT_INDEX:
//     return DropIndexTransform(parse_result, root);
//   case OBJECT_SCHEMA:
//     return DropSchemaTransform(parse_result, root);
//   case OBJECT_TABLE:
//     return DropTableTransform(parse_result, root);
//   case OBJECT_TRIGGER:
//     return DropTriggerTransform(parse_result, root);
//   default:
//     ThrowUnsupported("DropTransform", "object type",
//                      static_cast<int>(root->removeType));
//   }
// }

// Postgres.DropdbStmt -> noisepage.DropStatement
// std::unique_ptr<DropStatement>
// PostgresParser::DropDatabaseTransform(ParseResult *parse_result,
//                                       DropdbStmt *root) {
//   auto table_info = std::make_unique<TableInfo>("", "", root->dbname);
//   return std::make_unique<DropStatement>(std::move(table_info),
//                                          DropStatement::DropType::kDatabase,
//                                          root->missing_ok);
// }

// DROP INDEX [schema.]name
// std::unique_ptr<DropStatement>
// PostgresParser::DropIndexTransform(ParseResult *parse_result, DropStmt *root)
// {
//   // objects is a list of name lists; we only handle the first one
//   auto *names = static_cast<List *>(linitial(root->objects));

//   std::string schema_name;
//   std::string index_name = PgStrVal(llast(names));
//   if (list_length(names) >= 2) {
//     schema_name = PgStrVal(list_nth(names, list_length(names) - 2));
//   }

//   auto table_info = std::make_unique<TableInfo>("", schema_name, "");
//   return std::make_unique<DropStatement>(std::move(table_info), index_name);
// }

// // DROP SCHEMA name [CASCADE]
// std::unique_ptr<DropStatement>
// PostgresParser::DropSchemaTransform(ParseResult *parse_result, DropStmt
// *root) {
//   auto if_exists = root->missing_ok;
//   auto cascade = root->behavior == DROP_CASCADE;

//   // For schemas, objects is a flat list of String nodes (not a list of
//   lists) std::string schema_name = PgStrVal(linitial(root->objects));

//   auto table_info = std::make_unique<TableInfo>("", schema_name, "");
//   return std::make_unique<DropStatement>(std::move(table_info), if_exists,
//                                          cascade);
// }

// // DROP TABLE [schema.]name
// std::unique_ptr<DropStatement>
// PostgresParser::DropTableTransform(ParseResult *parse_result, DropStmt *root)
// {
//   auto *names = static_cast<List *>(linitial(root->objects));

//   std::string schema_name;
//   std::string table_name = PgStrVal(llast(names));
//   if (list_length(names) >= 2) {
//     schema_name = PgStrVal(list_nth(names, list_length(names) - 2));
//   }

//   auto table_info = std::make_unique<TableInfo>(table_name, schema_name, "");
//   return std::make_unique<DropStatement>(
//       std::move(table_info), DropStatement::DropType::kTable,
//       root->missing_ok);
// }

// // TRUNCATE table -> DELETE without WHERE
// std::unique_ptr<DeleteStatement>
// PostgresParser::TruncateTransform(ParseResult *parse_result,
//                                   TruncateStmt *truncate_stmt) {
//   if (list_length(truncate_stmt->relations) != 1) {
//     throw PARSER_EXCEPTION("TruncateTransform: exactly one table is
//     supported");
//   }
//   auto table_ref = RangeVarTransform(
//       parse_result,
//       static_cast<RangeVar *>(linitial(truncate_stmt->relations)));
//   return std::make_unique<DeleteStatement>(std::move(table_ref));
// }

// // DROP TRIGGER name ON [schema.]table
// std::unique_ptr<DropStatement>
// PostgresParser::DropTriggerTransform(ParseResult *parse_result,
//                                      DropStmt *root) {
//   // objects = [[schema,] table, trigger]
//   auto *names = static_cast<List *>(linitial(root->objects));

//   std::string trigger_name = PgStrVal(llast(names));
//   std::string table_name;
//   std::string schema_name;
//   if (list_length(names) == 3) {
//     schema_name = PgStrVal(linitial(names));
//     table_name = PgStrVal(lsecond(names));
//   } else {
//     table_name = PgStrVal(linitial(names));
//   }

//   auto table_info = std::make_unique<TableInfo>(table_name, schema_name, "");
//   return std::make_unique<DropStatement>(
//       std::move(table_info), DropStatement::DropType::kTrigger,
//       trigger_name);
// }

// //
// ---------------------------------------------------------------------------
// // EXECUTE / EXPLAIN / PREPARE
// //
// ---------------------------------------------------------------------------

// std::unique_ptr<ExecuteStatement>
// PostgresParser::ExecuteTransform(ParseResult *parse_result, ExecuteStmt
// *root) {
//   auto params = ParamListTransform(parse_result, root->params);
//   return std::make_unique<ExecuteStatement>(root->name, std::move(params));
// }

// // List of expressions (EXECUTE parameters, SET values) -> managed
// expressions std::vector<ManagedPointer<AbstractExpression>>
// PostgresParser::ParamListTransform(ParseResult *parse_result, List *root) {
//   std::vector<ManagedPointer<AbstractExpression>> result;
//   for (int i = 0; i < list_length(root); i++) {
//     auto expr = ExprTransform(parse_result,
//                               static_cast<Node *>(list_nth(root, i)),
//                               nullptr);
//     result.emplace_back(ManagedPointer(expr));
//     parse_result->AddExpression(std::move(expr));
//   }
//   return result;
// }

// std::unique_ptr<ExplainStatement>
// PostgresParser::ExplainTransform(ParseResult *parse_result, ExplainStmt
// *root) {
//   auto query = NodeTransform(parse_result, root->query);
//   auto result = std::make_unique<ExplainStatement>(std::move(query));

//   for (int i = 0; i < list_length(root->options); i++) {
//     auto *def_elem = static_cast<DefElem *>(list_nth(root->options, i));
//     auto cursorpos = static_cast<uint32_t>(std::max(def_elem->location, 0));

//     if (std::strcmp(def_elem->defname, "format") != 0) {
//       throw ParserException("Unsupported option string for EXPLAIN.",
//       __FILE__,
//                             __LINE__, cursorpos);
//     }

//     const char *format = DefElemString(def_elem);
//     if (strcasecmp(format, "tpl") == 0) {
//       result->SetFormat(ExplainStatementFormat::TPL);
//     } else if (strcasecmp(format, "tbc") == 0) {
//       result->SetFormat(ExplainStatementFormat::TBC);
//     } else if (strcasecmp(format, "json") == 0) {
//       // this is the default format for us anyway so it's a noop
//       assert(result->GetFormat() == ExplainStatementFormat::JSON &&
//              "We assume this is the default format.");
//     } else {
//       throw ParserException("Unsupported format string for EXPLAIN.",
//       __FILE__,
//                             __LINE__, cursorpos);
//     }
//   }
//   return result;
// }

// std::unique_ptr<PrepareStatement>
// PostgresParser::PrepareTransform(ParseResult *parse_result, PrepareStmt
// *root) {
//   auto query = NodeTransform(parse_result, root->query);

//   // TODO(WAN): This should probably be populated?
//   std::vector<ManagedPointer<ParameterValueExpression>> placeholders;

//   return std::make_unique<PrepareStatement>(root->name, std::move(query),
//                                             std::move(placeholders));
// }

// ---------------------------------------------------------------------------
// INSERT
// ---------------------------------------------------------------------------

// Postgres.InsertStmt -> noisepage.InsertStatement
// std::unique_ptr<InsertStatement>
// PostgresParser::InsertTransform(ParseResult *parse_result, InsertStmt *root)
// {
//   if (root->selectStmt == nullptr) {
//     throw PARSER_EXCEPTION(
//         "InsertTransform: INSERT ... DEFAULT VALUES is not supported");
//   }
//   if (root->onConflictClause != nullptr) {
//     throw PARSER_EXCEPTION("InsertTransform: ON CONFLICT is not supported");
//   }

//   auto column_names = ColumnNameTransform(root->cols);
//   auto table_ref = RangeVarTransform(parse_result, root->relation);
//   auto *select_stmt = reinterpret_cast<SelectStmt *>(root->selectStmt);

//   if (select_stmt->valuesLists != nullptr) {
//     // INSERT ... VALUES (...), (...)
//     auto insert_values =
//         ValueListsTransform(parse_result, select_stmt->valuesLists);
//     return std::make_unique<InsertStatement>(std::move(column_names),
//                                              std::move(table_ref),
//                                              std::move(insert_values));
//   }

//   // INSERT ... SELECT ...
//   auto select_trans = SelectTransform(parse_result, select_stmt);
//   return std::make_unique<InsertStatement>(
//       std::move(column_names), std::move(table_ref),
//       std::move(select_trans));
// }

// INSERT column list (ResTarget nodes) -> column names
std::unique_ptr<std::vector<Identifier>> PostgresParser::ColumnNameTransform(List *root) {
  auto result = std::make_unique<std::vector<Identifier>>();
  for (int i = 0; i < list_length(root); i++) {
    auto *target = static_cast<ResTarget *>(list_nth(root, i));
    result->emplace_back(target->name);
  }
  return result;
}

// VALUES lists -> one vector of expressions per row
std::unique_ptr<std::vector<std::vector<ManagedPointer<AbstractExpression>>>>
PostgresParser::ValueListsTransform(ParseResult *parse_result, List *root) {
  auto result = std::make_unique<std::vector<std::vector<ManagedPointer<AbstractExpression>>>>();

  for (int i = 0; i < list_length(root); i++) {
    auto *row = static_cast<List *>(list_nth(root, i));
    std::vector<ManagedPointer<AbstractExpression>> cur_result;

    for (int j = 0; j < list_length(row); j++) {
      auto *node = static_cast<Node *>(list_nth(row, j));
      std::unique_ptr<AbstractExpression> expr;
      if (nodeTag(node) == T_SetToDefault) {
        expr = std::make_unique<DefaultValueExpression>();
      } else {
        expr = ExprTransform(parse_result, node, nullptr);
      }
      cur_result.emplace_back(ManagedPointer(expr));
      parse_result->AddExpression(std::move(expr));
    }
    result->emplace_back(std::move(cur_result));
  }

  return result;
}

// ---------------------------------------------------------------------------
// Transactions
// ---------------------------------------------------------------------------

// std::unique_ptr<TransactionStatement>
// PostgresParser::TransactionTransform(TransactionStmt *transaction_stmt) {
//   switch (transaction_stmt->kind) {
//   case TRANS_STMT_BEGIN:
//   case TRANS_STMT_START: // START TRANSACTION == BEGIN
//     return
//     std::make_unique<TransactionStatement>(TransactionStatement::kBegin);
//   case TRANS_STMT_COMMIT:
//     return std::make_unique<TransactionStatement>(
//         TransactionStatement::kCommit);
//   case TRANS_STMT_ROLLBACK:
//     return std::make_unique<TransactionStatement>(
//         TransactionStatement::kRollback);
//   default:
//     ThrowUnsupported("TransactionTransform", "transaction statement type",
//                      static_cast<int>(transaction_stmt->kind));
//   }
// }

// ---------------------------------------------------------------------------
// UPDATE
// ---------------------------------------------------------------------------

// SET col = expr, ... -> UpdateClauses
// std::vector<std::unique_ptr<UpdateClause>>
// PostgresParser::UpdateTargetTransform(ParseResult *parse_result, List *root)
// {
//   std::vector<std::unique_ptr<UpdateClause>> result;
//   for (int i = 0; i < list_length(root); i++) {
//     auto *target = static_cast<ResTarget *>(list_nth(root, i));
//     auto expr = ExprTransform(parse_result, target->val, nullptr);
//     auto expr_ptr = ManagedPointer(expr);
//     parse_result->AddExpression(std::move(expr));
//     result.emplace_back(std::make_unique<UpdateClause>(target->name,
//     expr_ptr));
//   }
//   return result;
// }

// // Postgres.UpdateStmt -> noisepage.UpdateStatement
// std::unique_ptr<UpdateStatement>
// PostgresParser::UpdateTransform(ParseResult *parse_result,
//                                 UpdateStmt *update_stmt) {
//   if (update_stmt->fromClause != nullptr) {
//     throw PARSER_EXCEPTION("UpdateTransform: UPDATE ... FROM is not
//     supported");
//   }
//   auto table = RangeVarTransform(parse_result, update_stmt->relation);
//   auto clauses = UpdateTargetTransform(parse_result,
//   update_stmt->targetList); auto where = WhereTransform(parse_result,
//   update_stmt->whereClause); return
//   std::make_unique<UpdateStatement>(std::move(table), std::move(clauses),
//                                            where);
// }

// ---------------------------------------------------------------------------
// ANALYZE / SET / SHOW
// ---------------------------------------------------------------------------

// ANALYZE [table [(col, ...)]] -> noisepage.AnalyzeStatement
// std::unique_ptr<AnalyzeStatement>
// PostgresParser::VacuumTransform(ParseResult *parse_result, VacuumStmt *root)
// {
//   if (root->is_vacuumcmd) {
//     throw PARSER_EXCEPTION(
//         "VacuumTransform: VACUUM is not supported, only ANALYZE");
//   }
//   if (list_length(root->rels) > 1) {
//     throw PARSER_EXCEPTION(
//         "VacuumTransform: ANALYZE supports one table at a time");
//   }

//   std::unique_ptr<TableRef> analyze_table;
//   auto analyze_columns = std::make_unique<std::vector<std::string>>();
//   if (list_length(root->rels) == 1) {
//     auto *rel = static_cast<VacuumRelation *>(linitial(root->rels));
//     analyze_table = RangeVarTransform(parse_result, rel->relation);
//     *analyze_columns =
//         StringList(rel->va_cols); // column names are String nodes
//   }

//   return std::make_unique<AnalyzeStatement>(std::move(analyze_table),
//                                             std::move(analyze_columns));
// }

// // Postgres.VariableSetStmt -> noisepage.VariableSetStatement
// std::unique_ptr<VariableSetStatement>
// PostgresParser::VariableSetTransform(ParseResult *parse_result,
//                                      VariableSetStmt *root) {
//   if (root->name == nullptr) {
//     throw PARSER_EXCEPTION("VariableSetTransform: RESET ALL is not
//     supported");
//   }
//   std::string name = root->name;

//   std::vector<ManagedPointer<AbstractExpression>> values;
//   if (name == "SESSION CHARACTERISTICS") {
//     // SET SESSION CHARACTERISTICS AS TRANSACTION ISOLATION LEVEL ...
//     // args is a list of DefElem, each with an A_Const value
//     if (list_length(root->args) != 1) {
//       throw PARSER_EXCEPTION(
//           "VariableSetTransform: set one session characteristic at a time");
//     }
//     auto *def_elem = static_cast<DefElem *>(linitial(root->args));
//     if (def_elem->arg == nullptr || nodeTag(def_elem->arg) != T_A_Const) {
//       throw PARSER_EXCEPTION(
//           "VariableSetTransform: unexpected characteristic value");
//     }
//     name = def_elem->defname;
//     auto expr = ConstTransform(parse_result,
//                                reinterpret_cast<A_Const *>(def_elem->arg));
//     values.emplace_back(ManagedPointer(expr));
//     parse_result->AddExpression(std::move(expr));
//   } else {
//     values = ParamListTransform(parse_result, root->args);
//   }

//   bool is_set_default = root->kind == VAR_SET_DEFAULT;
//   return std::make_unique<VariableSetStatement>(name, std::move(values),
//                                                 is_set_default);
// }

// // Postgres.VariableShowStmt -> noisepage.VariableShowStatement
// std::unique_ptr<VariableShowStatement>
// PostgresParser::VariableShowTransform(ParseResult *parse_result,
//                                       VariableShowStmt *root) {
//   std::string name = root->name;
//   return std::make_unique<VariableShowStatement>(name);
// }

// ---------------------------------------------------------------------------
// WITH (CTEs)
// ---------------------------------------------------------------------------

// Postgres.SelectStmt.withClause -> noisepage.TableRef (one per CTE)
std::vector<std::unique_ptr<TableRef>> PostgresParser::WithTransform(ParseResult *parse_result,
                                                                     WithClause *root) {
  std::vector<std::unique_ptr<TableRef>> ctes{};
  if (root == nullptr) { return ctes; }

  // For now we ignore the ctes
  DB7_UNIMPLEMENTED();

  for (int i = 0; i < list_length(root->ctes); i++) {
    auto *cte = static_cast<CommonTableExpr *>(list_nth(root->ctes, i));
    if (cte->ctequery == nullptr || nodeTag(cte->ctequery) != T_SelectStmt) {
      ThrowUnsupported("WithTransform", "CTE query type",
                       cte->ctequery ? static_cast<int>(nodeTag(cte->ctequery)) : -1);
    }
    auto *cte_select_query = reinterpret_cast<SelectStmt *>(cte->ctequery);

    if (root->recursive) {
      // Make left argument the recursive case and right argument the base
      // case, so it is possible to visit the base case without visiting the
      // recursive case (which would otherwise be visited recursively by the
      // visitor in the binder)
      std::swap(cte_select_query->larg, cte_select_query->rarg);
    }

    auto select = SelectTransform(parse_result, cte_select_query);
    if (select == nullptr) { continue; }

    std::vector<AliasType> colnames{};
    for (int j = 0; j < list_length(cte->aliascolnames); j++) {
      colnames.emplace_back(PgStrVal(list_nth(cte->aliascolnames, j)),
                            alias_oid_t(static_cast<size_t>(j)));
    }

    // WITH ITERATIVE was a NoisePage grammar extension; Postgres only has
    // WITH and WITH RECURSIVE.
    const CteType cte_type = root->recursive ? CteType::RECURSIVE : CteType::SIMPLE;

    ctes.push_back(TableRef::CreateCTETableRefBySelect(cte->ctename, std::move(select),
                                                       std::move(colnames), cte_type));
  }
  return ctes;
}

// Postgres.RowExpr -> noisepage.OperatorExpression
std::unique_ptr<AbstractExpression> PostgresParser::RowExprTransform(ParseResult *parse_result,
                                                                     RowExpr *root) {
  std::vector<std::unique_ptr<AbstractExpression>> fields;
  for (int i = 0; i < list_length(root->args); i++) {
    auto *field = static_cast<Node *>(list_nth(root->args, i));
    fields.emplace_back(ExprTransform(parse_result, field, nullptr));
  }
  return std::make_unique<OperatorExpression>(ExpressionType::OPERATOR_ROW,
                                              SqlType(SqlTypeId::Invalid), std::move(fields));
}

} // namespace db7::parser