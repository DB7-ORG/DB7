#include <gtest/gtest.h>

#include "parser/expressions/aggregate_expression.hpp"
#include "parser/expressions/case_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/function_expression.hpp"
#include "parser/expressions/parameter_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/expressions/table_star_expression.hpp"
#include "parser/postgres_parser.hpp"
#include "parser/select_statement.hpp"

#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <vector>

using namespace db7;
using namespace db7::parser;

namespace {

// =========================================================================
// 1. PRINTER
//
//    Every expression is printed as an S-expression, operator first:
//        a + b * c   ->   (+ a (* b c))
//    so precedence, associativity and node kinds are all visible in one
//    string, and a whole tree is checked with a single EXPECT_EQ.
// =========================================================================

std::string TypeToString(const SqlType &t) {
  switch (t.id) {
  case SqlTypeId::Boolean: return "BOOLEAN";
  case SqlTypeId::TinyInt: return "TINYINT";
  case SqlTypeId::SmallInt: return "SMALLINT";
  case SqlTypeId::Integer: return "INTEGER";
  case SqlTypeId::BigInt: return "BIGINT";
  case SqlTypeId::Double: return "DOUBLE";
  case SqlTypeId::Decimal:
    return "DECIMAL(" + std::to_string(t.precision) + "," + std::to_string(t.scale) + ")";
  case SqlTypeId::Date: return "DATE";
  case SqlTypeId::Timestamp: return "TIMESTAMP";
  case SqlTypeId::Varchar: return "VARCHAR";
  case SqlTypeId::Varbinary: return "VARBINARY";
  case SqlTypeId::Unknown: return "UNKNOWN";
  case SqlTypeId::Invalid: return "INVALID";
  }
  return "?";
}

/// Our own short names, so expected strings don't depend on the enum's ToString.
std::string OpName(ExpressionType type) {
  switch (type) {
  case ExpressionType::OPERATOR_PLUS: return "+";
  case ExpressionType::OPERATOR_MINUS: return "-";
  case ExpressionType::OPERATOR_MULTIPLY: return "*";
  case ExpressionType::OPERATOR_DIVIDE: return "/";
  case ExpressionType::OPERATOR_MOD: return "%";
  case ExpressionType::OPERATOR_CONCAT: return "||";
  case ExpressionType::OPERATOR_UNARY_MINUS: return "NEG";
  case ExpressionType::OPERATOR_NOT: return "NOT";
  case ExpressionType::OPERATOR_IS_NULL: return "IS_NULL";
  case ExpressionType::OPERATOR_IS_NOT_NULL: return "IS_NOT_NULL";
  case ExpressionType::OPERATOR_EXISTS: return "EXISTS";
  case ExpressionType::OPERATOR_NULL_IF: return "NULLIF";
  case ExpressionType::OPERATOR_COALESCE: return "COALESCE";
  case ExpressionType::COMPARE_EQUAL: return "=";
  case ExpressionType::COMPARE_NOT_EQUAL: return "!=";
  case ExpressionType::COMPARE_LESS_THAN: return "<";
  case ExpressionType::COMPARE_GREATER_THAN: return ">";
  case ExpressionType::COMPARE_LESS_THAN_OR_EQUAL_TO: return "<=";
  case ExpressionType::COMPARE_GREATER_THAN_OR_EQUAL_TO: return ">=";
  case ExpressionType::COMPARE_LIKE: return "LIKE";
  case ExpressionType::COMPARE_NOT_LIKE: return "NOT_LIKE";
  case ExpressionType::COMPARE_IN: return "IN";
  case ExpressionType::COMPARE_IS_DISTINCT_FROM: return "IS_DISTINCT_FROM";
  case ExpressionType::CONJUNCTION_AND: return "AND";
  case ExpressionType::CONJUNCTION_OR: return "OR";
  case ExpressionType::AGGREGATE_COUNT: return "COUNT";
  case ExpressionType::AGGREGATE_SUM: return "SUM";
  case ExpressionType::AGGREGATE_MIN: return "MIN";
  case ExpressionType::AGGREGATE_MAX: return "MAX";
  case ExpressionType::AGGREGATE_AVG: return "AVG";
  default: return ExpressionTypeToString(type);
  }
}

std::string SelectToString(ManagedPointer<SelectStatement> s);

/// Strings are quoted so they can't be confused with columns; doubles use %g
/// (2.5, not 2.500000).
std::string ConstantToString(ManagedPointer<ConstantValueExpression> c) {
  if (c->IsNull()) return "NULL";
  switch (c->GetReturnValueType().id) {
  case SqlTypeId::Varchar:
  case SqlTypeId::Unknown: return "'" + std::string(c->Peek<std::string_view>()) + "'";
  case SqlTypeId::Double: {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%g", c->Peek<double>());
    return buf;
  }
  default: return c->ToString();
  }
}

std::string ToSExpr(ManagedPointer<AbstractExpression> e) {
  if (e == nullptr) return "<null>"; // a missing operand is a parser bug: make it visible

  switch (e->GetExpressionType()) {
  case ExpressionType::COLUMN_VALUE: {
    auto col = e.CastManagedPointerTo<ColumnValueExpression>();
    // Print the names exactly as stored: Identifier's == ignores case, the tests below must not.
    const auto alias = col->GetTableAlias(); // returned by value: keep the copy alive
    const std::string &column = col->GetColumnName().GetIdentifierName();
    return alias.Empty() ? column : alias.GetName().GetIdentifierName() + "." + column;
  }
  case ExpressionType::VALUE_CONSTANT:
    return ConstantToString(e.CastManagedPointerTo<ConstantValueExpression>());
  case ExpressionType::VALUE_PARAMETER:
    return "$" +
           std::to_string(e.CastManagedPointerTo<ParameterValueExpression>()->GetValueIdx() + 1);
  case ExpressionType::STAR: return "*";
  case ExpressionType::TABLE_STAR: {
    auto star = e.CastManagedPointerTo<TableStarExpression>();
    return star->IsTargetTableSpecified() ? star->GetTargetTable().GetIdentifierName() + ".*" : "*";
  }
  case ExpressionType::OPERATOR_CAST:
    return "(CAST " + ToSExpr(e->GetChild(0)) + " " + TypeToString(e->GetReturnValueType()) + ")";
  case ExpressionType::FUNCTION: {
    std::string s = "(" + e.CastManagedPointerTo<FunctionExpression>()->GetFuncName();
    for (auto child : e->GetChildren()) s += " " + ToSExpr(child);
    return s + ")";
  }
  case ExpressionType::AGGREGATE_COUNT:
  case ExpressionType::AGGREGATE_SUM:
  case ExpressionType::AGGREGATE_MIN:
  case ExpressionType::AGGREGATE_MAX:
  case ExpressionType::AGGREGATE_AVG: {
    std::string s = "(" + OpName(e->GetExpressionType());
    if (e.CastManagedPointerTo<AggregateExpression>()->IsDistinct()) s += " DISTINCT";
    for (auto child : e->GetChildren()) s += " " + ToSExpr(child);
    return s + ")";
  }
  case ExpressionType::OPERATOR_CASE_EXPR: {
    auto c = e.CastManagedPointerTo<CaseExpression>();
    std::string s = "(CASE";
    for (size_t i = 0; i < c->GetWhenClauseSize(); i++) {
      s += " (WHEN " + ToSExpr(c->GetWhenClauseCondition(i)) + " " +
           ToSExpr(c->GetWhenClauseResult(i)) + ")";
    }
    if (c->GetDefaultClause() != nullptr) s += " (ELSE " + ToSExpr(c->GetDefaultClause()) + ")";
    return s + ")";
  }
  case ExpressionType::ROW_SUBQUERY:
    return "(" + SelectToString(e.CastManagedPointerTo<SubqueryExpression>()->GetSubselect()) + ")";
  default: break;
  }

  std::string s = "(" + OpName(e->GetExpressionType());
  for (auto child : e->GetChildren()) s += " " + ToSExpr(child);
  return s + ")";
}

std::string SelectToString(ManagedPointer<SelectStatement> s) {
  std::string out = "SELECT";
  bool first = true;
  for (auto col : s->GetSelectColumns()) {
    out += first ? " " : ", ";
    first = false;
    out += ToSExpr(col);
    if (!col->GetAliasName().empty()) out += " AS " + col->GetAliasName().GetIdentifierName();
  }
  if (s->GetSelectTable() != nullptr) {
    out += " FROM " + s->GetSelectTable()->GetTableName().GetIdentifierName();
  }
  if (s->GetSelectCondition() != nullptr) out += " WHERE " + ToSExpr(s->GetSelectCondition());
  return out;
}

// =========================================================================
// 2. FIXTURE
// =========================================================================

/// One query and the tree it must print as.
struct TreeCase {
  const char *sql;
  const char *expected;
};

/// One query and the type of its first SELECT column.
struct TypeCase {
  const char *sql;
  const char *type;
  bool nullable;
};

class ParserExpressionTest : public ::testing::Test {
protected:
  /// Keeps the ParseResult alive: the statement and its expressions belong to it.
  struct ParsedSelect {
    std::unique_ptr<ParseResult> result;
    ManagedPointer<SelectStatement> select;
  };

  static ParsedSelect Parse(const std::string &sql) {
    ParsedSelect p{PostgresParser::BuildParseTree(sql), nullptr};
    if (p.result->GetStatements().size() != 1) throw std::runtime_error("expected one statement");
    auto stmt = p.result->GetStatement(0);
    if (stmt->GetType() != StatementType::SELECT) throw std::runtime_error("expected a SELECT");
    p.select = stmt.CastManagedPointerTo<SelectStatement>();
    return p;
  }

  /// Each case is checked on its own: one failing query doesn't hide the rest.
  static void ExpectTrees(const std::vector<TreeCase> &cases) {
    for (const auto &c : cases) {
      SCOPED_TRACE(c.sql);
      try {
        EXPECT_EQ(SelectToString(Parse(c.sql).select), c.expected);
      } catch (const std::exception &ex) { ADD_FAILURE() << "threw: " << ex.what(); }
    }
  }

  /// Each query must be rejected.
  static void ExpectErrors(const std::vector<const char *> &queries) {
    for (const char *sql : queries) {
      SCOPED_TRACE(sql);
      EXPECT_ANY_THROW(Parse(sql));
    }
  }

  /// With `derive`, the column's DeriveReturnValueType() runs first, as the
  /// binder would do: aggregates and operators only get their type then.
  static void ExpectTypes(const std::vector<TypeCase> &cases, bool derive = false) {
    for (const auto &c : cases) {
      SCOPED_TRACE(c.sql);
      try {
        auto p = Parse(c.sql);
        auto col = p.select->GetSelectColumns()[0];
        if (derive) col->DeriveReturnValueType();
        EXPECT_EQ(TypeToString(col->GetReturnValueType()), c.type);
      } catch (const std::exception &ex) { ADD_FAILURE() << "threw: " << ex.what(); }
    }
  }
};

// =========================================================================
// 3. ARITHMETIC
// =========================================================================

TEST_F(ParserExpressionTest, BinaryOperators) {
  ExpectTrees({
      {"SELECT a + b FROM t", "SELECT (+ a b) FROM t"},
      {"SELECT a - b FROM t", "SELECT (- a b) FROM t"},
      {"SELECT a * b FROM t", "SELECT (* a b) FROM t"},
      {"SELECT a / b FROM t", "SELECT (/ a b) FROM t"},
      {"SELECT a % b FROM t", "SELECT (% a b) FROM t"},
  });
}

/// * / % bind tighter than + -
TEST_F(ParserExpressionTest, MultiplicativeBindsTighterThanAdditive) {
  ExpectTrees({
      {"SELECT a + b * c FROM t", "SELECT (+ a (* b c)) FROM t"},
      {"SELECT a * b + c FROM t", "SELECT (+ (* a b) c) FROM t"},
      {"SELECT a - b / c FROM t", "SELECT (- a (/ b c)) FROM t"},
      {"SELECT a + b % c FROM t", "SELECT (+ a (% b c)) FROM t"},
      {"SELECT a % b - c FROM t", "SELECT (- (% a b) c) FROM t"},
  });
}

TEST_F(ParserExpressionTest, LeftAssociativity) {
  ExpectTrees({
      {"SELECT a - b - c FROM t", "SELECT (- (- a b) c) FROM t"},
      {"SELECT a / b / c FROM t", "SELECT (/ (/ a b) c) FROM t"},
      {"SELECT a / b * c FROM t", "SELECT (* (/ a b) c) FROM t"},
      {"SELECT a + b - c + d FROM t", "SELECT (+ (- (+ a b) c) d) FROM t"},
  });
}

TEST_F(ParserExpressionTest, Parentheses) {
  ExpectTrees({
      {"SELECT (a + b) * c FROM t", "SELECT (* (+ a b) c) FROM t"},
      {"SELECT a * (b + c) FROM t", "SELECT (* a (+ b c)) FROM t"},
      {"SELECT a - (b - c) FROM t", "SELECT (- a (- b c)) FROM t"},
      {"SELECT ((a)) FROM t", "SELECT a FROM t"},
      {"SELECT (a + b) * (c - d) / e FROM t", "SELECT (/ (* (+ a b) (- c d)) e) FROM t"},
  });
}

/// Unary minus binds tighter than everything binary. Postgres folds -1 into a
/// constant, but -a arrives as "-" with no left operand.
TEST_F(ParserExpressionTest, UnaryMinusAndPlus) {
  ExpectTrees({
      {"SELECT -a FROM t", "SELECT (NEG a) FROM t"},
      {"SELECT -a * b FROM t", "SELECT (* (NEG a) b) FROM t"},
      {"SELECT a * -b FROM t", "SELECT (* a (NEG b)) FROM t"},
      {"SELECT -(a + b) FROM t", "SELECT (NEG (+ a b)) FROM t"},
      {"SELECT - -a FROM t", "SELECT (NEG (NEG a)) FROM t"}, // "--" would be a comment
      {"SELECT +a FROM t", "SELECT a FROM t"},
      {"SELECT a - -1 FROM t", "SELECT (- a -1) FROM t"},
  });
}

/// || is looser than + -, tighter than comparisons
TEST_F(ParserExpressionTest, Concatenation) {
  ExpectTrees({
      {"SELECT a || b FROM t", "SELECT (|| a b) FROM t"},
      {"SELECT a || b || c FROM t", "SELECT (|| (|| a b) c) FROM t"},
      {"SELECT a || b + c FROM t", "SELECT (|| a (+ b c)) FROM t"},
      {"SELECT a + b || c FROM t", "SELECT (|| (+ a b) c) FROM t"},
      {"SELECT a || 'x' FROM t", "SELECT (|| a 'x') FROM t"},
  });
}

// =========================================================================
// 4. COMPARISONS
// =========================================================================

TEST_F(ParserExpressionTest, ComparisonOperators) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a = 1", "SELECT a FROM t WHERE (= a 1)"},
      {"SELECT a FROM t WHERE a <> 1", "SELECT a FROM t WHERE (!= a 1)"},
      {"SELECT a FROM t WHERE a != 1", "SELECT a FROM t WHERE (!= a 1)"},
      {"SELECT a FROM t WHERE a < 1", "SELECT a FROM t WHERE (< a 1)"},
      {"SELECT a FROM t WHERE a > 1", "SELECT a FROM t WHERE (> a 1)"},
      {"SELECT a FROM t WHERE a <= 1", "SELECT a FROM t WHERE (<= a 1)"},
      {"SELECT a FROM t WHERE a >= 1", "SELECT a FROM t WHERE (>= a 1)"},
  });
}

TEST_F(ParserExpressionTest, ArithmeticBindsTighterThanComparison) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a + 1 < b * 2", "SELECT a FROM t WHERE (< (+ a 1) (* b 2))"},
      {"SELECT a+b, d-c FROM t WHERE a*b < c-4;",
       "SELECT (+ a b), (- d c) FROM t WHERE (< (* a b) (- c 4))"},
      {"SELECT a FROM t WHERE -a >= -b", "SELECT a FROM t WHERE (>= (NEG a) (NEG b))"},
      {"SELECT a FROM t WHERE a || b = 'xy'", "SELECT a FROM t WHERE (= (|| a b) 'xy')"},
  });
}

TEST_F(ParserExpressionTest, Like) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a LIKE 'x%'", "SELECT a FROM t WHERE (LIKE a 'x%')"},
      {"SELECT a FROM t WHERE a NOT LIKE 'x%'", "SELECT a FROM t WHERE (NOT_LIKE a 'x%')"},
      {"SELECT a FROM t WHERE a || b LIKE 'x%'", "SELECT a FROM t WHERE (LIKE (|| a b) 'x%')"},
  });
}

TEST_F(ParserExpressionTest, InList) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a IN (1, 2, 3)", "SELECT a FROM t WHERE (IN a 1 2 3)"},
      {"SELECT a FROM t WHERE a IN (1)", "SELECT a FROM t WHERE (IN a 1)"},
      {"SELECT a FROM t WHERE a NOT IN (1, 2)", "SELECT a FROM t WHERE (NOT (IN a 1 2))"},
      {"SELECT a FROM t WHERE a + 1 IN (b, c * 2)", "SELECT a FROM t WHERE (IN (+ a 1) b (* c 2))"},
      {"SELECT a FROM t WHERE a IN ('x', 'y')", "SELECT a FROM t WHERE (IN a 'x' 'y')"},
  });
}

/// Rewritten into two comparisons
TEST_F(ParserExpressionTest, Between) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a BETWEEN 1 AND 10",
       "SELECT a FROM t WHERE (AND (>= a 1) (<= a 10))"},
      {"SELECT a FROM t WHERE a NOT BETWEEN 1 AND 10",
       "SELECT a FROM t WHERE (OR (< a 1) (> a 10))"},
      {"SELECT a FROM t WHERE a + 1 BETWEEN b AND c * 2",
       "SELECT a FROM t WHERE (AND (>= (+ a 1) b) (<= (+ a 1) (* c 2)))"},
      {"SELECT a FROM t WHERE a BETWEEN 1 AND 10 AND b = 2",
       "SELECT a FROM t WHERE (AND (AND (>= a 1) (<= a 10)) (= b 2))"},
  });
}

TEST_F(ParserExpressionTest, NullTests) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a IS NULL", "SELECT a FROM t WHERE (IS_NULL a)"},
      {"SELECT a FROM t WHERE a IS NOT NULL", "SELECT a FROM t WHERE (IS_NOT_NULL a)"},
      {"SELECT a FROM t WHERE a ISNULL", "SELECT a FROM t WHERE (IS_NULL a)"},
      {"SELECT a FROM t WHERE a NOTNULL", "SELECT a FROM t WHERE (IS_NOT_NULL a)"},
      {"SELECT a FROM t WHERE a + b IS NULL", "SELECT a FROM t WHERE (IS_NULL (+ a b))"},
  });
}

/// IS NOT DISTINCT FROM must not become plain =: it differs for NULLs.
TEST_F(ParserExpressionTest, DistinctFrom) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a IS DISTINCT FROM b",
       "SELECT a FROM t WHERE (IS_DISTINCT_FROM a b)"},
      {"SELECT a FROM t WHERE a IS NOT DISTINCT FROM b",
       "SELECT a FROM t WHERE (NOT (IS_DISTINCT_FROM a b))"},
  });
}

// =========================================================================
// 5. BOOLEAN LOGIC
// =========================================================================

/// AND binds tighter than OR
TEST_F(ParserExpressionTest, AndBindsTighterThanOr) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a = 1 AND b = 2", "SELECT a FROM t WHERE (AND (= a 1) (= b 2))"},
      {"SELECT a FROM t WHERE a = 1 OR b = 2", "SELECT a FROM t WHERE (OR (= a 1) (= b 2))"},
      {"SELECT a FROM t WHERE a = 1 OR b = 2 AND c = 3",
       "SELECT a FROM t WHERE (OR (= a 1) (AND (= b 2) (= c 3)))"},
      {"SELECT a FROM t WHERE a = 1 AND b = 2 OR c = 3",
       "SELECT a FROM t WHERE (OR (AND (= a 1) (= b 2)) (= c 3))"},
      {"SELECT a FROM t WHERE (a = 1 OR b = 2) AND c = 3",
       "SELECT a FROM t WHERE (AND (OR (= a 1) (= b 2)) (= c 3))"},
  });
}

/// Postgres flattens chains: a AND b AND c is one node with three children,
/// but only when the chain grows on the left.
TEST_F(ParserExpressionTest, AndOrChainsAreFlattened) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a = 1 AND b = 2 AND c = 3",
       "SELECT a FROM t WHERE (AND (= a 1) (= b 2) (= c 3))"},
      {"SELECT a FROM t WHERE a = 1 OR b = 2 OR c = 3",
       "SELECT a FROM t WHERE (OR (= a 1) (= b 2) (= c 3))"},
      {"SELECT a FROM t WHERE (a = 1 AND b = 2) AND c = 3",
       "SELECT a FROM t WHERE (AND (= a 1) (= b 2) (= c 3))"},
      {"SELECT a FROM t WHERE a = 1 AND (b = 2 AND c = 3)",
       "SELECT a FROM t WHERE (AND (= a 1) (AND (= b 2) (= c 3)))"},
  });
}

/// NOT is looser than comparisons and IS, tighter than AND
TEST_F(ParserExpressionTest, Not) {
  ExpectTrees({
      {"SELECT a FROM t WHERE NOT a = 1", "SELECT a FROM t WHERE (NOT (= a 1))"},
      {"SELECT a FROM t WHERE NOT a = 1 AND b = 2",
       "SELECT a FROM t WHERE (AND (NOT (= a 1)) (= b 2))"},
      {"SELECT a FROM t WHERE NOT (a = 1 AND b = 2)",
       "SELECT a FROM t WHERE (NOT (AND (= a 1) (= b 2)))"},
      {"SELECT a FROM t WHERE NOT NOT a = 1", "SELECT a FROM t WHERE (NOT (NOT (= a 1)))"},
      {"SELECT a FROM t WHERE NOT a IS NULL", "SELECT a FROM t WHERE (NOT (IS_NULL a))"},
  });
}

TEST_F(ParserExpressionTest, BooleanColumnsAndLiterals) {
  ExpectTrees({
      {"SELECT a FROM t WHERE flag", "SELECT a FROM t WHERE flag"},
      {"SELECT a FROM t WHERE flag AND NOT other", "SELECT a FROM t WHERE (AND flag (NOT other))"},
      {"SELECT a FROM t WHERE flag = TRUE", "SELECT a FROM t WHERE (= flag true)"},
      {"SELECT a FROM t WHERE flag = FALSE OR TRUE",
       "SELECT a FROM t WHERE (OR (= flag false) true)"},
  });
}

TEST_F(ParserExpressionTest, MixedConditions) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a IS NULL OR b IS NOT NULL",
       "SELECT a FROM t WHERE (OR (IS_NULL a) (IS_NOT_NULL b))"},
      {"SELECT a FROM t WHERE a IN (1, 2) AND b LIKE 'x%' OR NOT c > 3",
       "SELECT a FROM t WHERE (OR (AND (IN a 1 2) (LIKE b 'x%')) (NOT (> c 3)))"},
  });
}

// =========================================================================
// 6. CONSTANTS
// =========================================================================

TEST_F(ParserExpressionTest, ConstantValues) {
  ExpectTrees({
      {"SELECT 1", "SELECT 1"},
      {"SELECT -7", "SELECT -7"},
      {"SELECT 2.5", "SELECT 2.5"},
      {"SELECT -2.5", "SELECT -2.5"},
      {"SELECT 1e3", "SELECT 1000"},
      {"SELECT 10000000000", "SELECT 10000000000"}, // too big for int32
      {"SELECT 'abc'", "SELECT 'abc'"},
      {"SELECT 'it''s'", "SELECT 'it's'"},
      {"SELECT ''", "SELECT ''"},
      {"SELECT NULL", "SELECT NULL"},
      {"SELECT TRUE, FALSE", "SELECT true, false"},
      {"SELECT 1 + 2 * 3", "SELECT (+ 1 (* 2 3))"}, // the parser doesn't fold
  });
}

TEST_F(ParserExpressionTest, ConstantTypes) {
  ExpectTypes({
      {"SELECT 1", "INTEGER", false},
      {"SELECT -7", "INTEGER", false},
      {"SELECT 10000000000", "BIGINT", false},
      {"SELECT 2.5", "DOUBLE", false},
      {"SELECT 1e3", "DOUBLE", false},
      {"SELECT 'abc'", "UNKNOWN", false}, // typed later by the binder
      {"SELECT TRUE", "BOOLEAN", false},
      {"SELECT NULL", "UNKNOWN", true},
  });
}

// =========================================================================
// 7. CASTS
// =========================================================================

TEST_F(ParserExpressionTest, CastTargetTypes) {
  ExpectTrees({
      {"SELECT a::int FROM t", "SELECT (CAST a INTEGER) FROM t"},
      {"SELECT CAST(a AS INTEGER) FROM t", "SELECT (CAST a INTEGER) FROM t"},
      {"SELECT a::bigint FROM t", "SELECT (CAST a BIGINT) FROM t"},
      {"SELECT a::smallint FROM t", "SELECT (CAST a SMALLINT) FROM t"},
      {"SELECT a::boolean FROM t", "SELECT (CAST a BOOLEAN) FROM t"},
      {"SELECT a::real FROM t", "SELECT (CAST a DOUBLE) FROM t"},
      {"SELECT a::double precision FROM t", "SELECT (CAST a DOUBLE) FROM t"},
      {"SELECT a::text FROM t", "SELECT (CAST a VARCHAR) FROM t"},
      {"SELECT a::varchar(20) FROM t", "SELECT (CAST a VARCHAR) FROM t"},
      {"SELECT a::date FROM t", "SELECT (CAST a DATE) FROM t"},
      {"SELECT a::timestamp FROM t", "SELECT (CAST a TIMESTAMP) FROM t"},
      {"SELECT '2024-01-01'::date", "SELECT (CAST '2024-01-01' DATE)"},
  });
}

/// Decimals keep precision and scale
TEST_F(ParserExpressionTest, DecimalCasts) {
  ExpectTrees({
      {"SELECT CAST(a AS DECIMAL(10, 2)) FROM t", "SELECT (CAST a DECIMAL(10,2)) FROM t"},
      {"SELECT a::numeric(5) FROM t", "SELECT (CAST a DECIMAL(5,0)) FROM t"},
      {"SELECT a::numeric FROM t", "SELECT (CAST a DECIMAL(18,3)) FROM t"},
      {"SELECT a::decimal(38, 38) FROM t", "SELECT (CAST a DECIMAL(38,38)) FROM t"},
  });
  ExpectTypes({
      {"SELECT CAST(1.5 AS DECIMAL(10, 2))", "DECIMAL(10,2)", true},
      {"SELECT 1::bigint", "BIGINT", true},
  });
}

/// :: binds tighter than any operator, including unary minus
TEST_F(ParserExpressionTest, CastPrecedence) {
  ExpectTrees({
      {"SELECT a + b::int FROM t", "SELECT (+ a (CAST b INTEGER)) FROM t"},
      {"SELECT (a + b)::bigint FROM t", "SELECT (CAST (+ a b) BIGINT) FROM t"},
      {"SELECT a::int + 1 FROM t", "SELECT (+ (CAST a INTEGER) 1) FROM t"},
      {"SELECT a::int::bigint FROM t", "SELECT (CAST (CAST a INTEGER) BIGINT) FROM t"},
      {"SELECT -a::int FROM t", "SELECT (NEG (CAST a INTEGER)) FROM t"},
      {"SELECT a FROM t WHERE a::int > 5", "SELECT a FROM t WHERE (> (CAST a INTEGER) 5)"},
  });
}

// =========================================================================
// 8. FUNCTIONS AND AGGREGATES
// =========================================================================

TEST_F(ParserExpressionTest, Functions) {
  ExpectTrees({
      {"SELECT lower(a) FROM t", "SELECT (lower a) FROM t"},
      {"SELECT upper(lower(a)) FROM t", "SELECT (upper (lower a)) FROM t"},
      {"SELECT round(a, 2) FROM t", "SELECT (round a 2) FROM t"},
      {"SELECT round(a * 1.5, 2) + 1 FROM t", "SELECT (+ (round (* a 1.5) 2) 1) FROM t"},
      {"SELECT now()", "SELECT (now)"},
  });
}

TEST_F(ParserExpressionTest, Aggregates) {
  ExpectTrees({
      {"SELECT count(*) FROM t", "SELECT (COUNT *) FROM t"},
      {"SELECT count(a) FROM t", "SELECT (COUNT a) FROM t"},
      {"SELECT count(DISTINCT a) FROM t", "SELECT (COUNT DISTINCT a) FROM t"},
      {"SELECT sum(a + b) FROM t", "SELECT (SUM (+ a b)) FROM t"},
      {"SELECT min(a), max(a), avg(a) FROM t", "SELECT (MIN a), (MAX a), (AVG a) FROM t"},
      {"SELECT max(a) - min(a) FROM t", "SELECT (- (MAX a) (MIN a)) FROM t"},
      {"SELECT avg(a) * 2 FROM t", "SELECT (* (AVG a) 2) FROM t"},
      {"SELECT COUNT(*) FROM t", "SELECT (COUNT *) FROM t"}, // names are lowercased
  });
}

TEST_F(ParserExpressionTest, CoalesceAndNullif) {
  ExpectTrees({
      {"SELECT coalesce(a, b, 0) FROM t", "SELECT (COALESCE a b 0) FROM t"},
      {"SELECT coalesce(a, 0) + 1 FROM t", "SELECT (+ (COALESCE a 0) 1) FROM t"},
      {"SELECT nullif(a, 0) FROM t", "SELECT (NULLIF a 0) FROM t"},
      {"SELECT a / nullif(b, 0) FROM t", "SELECT (/ a (NULLIF b 0)) FROM t"},
  });
}

/// Types derived the way the binder does it
TEST_F(ParserExpressionTest, DerivedTypes) {
  ExpectTypes(
      {
          {"SELECT count(*) FROM t", "BIGINT", false},
          {"SELECT avg(a) FROM t", "DOUBLE", true},
          {"SELECT 1 + 2.5", "DOUBLE", false},
          {"SELECT 1 + 10000000000", "BIGINT", false},
          {"SELECT 1 + NULL", "INTEGER", true},
      },
      /*derive=*/true);
}

// =========================================================================
// 9. CASE
// =========================================================================

TEST_F(ParserExpressionTest, SearchedCase) {
  ExpectTrees({
      {"SELECT CASE WHEN a > 1 THEN 'big' ELSE 'small' END FROM t",
       "SELECT (CASE (WHEN (> a 1) 'big') (ELSE 'small')) FROM t"},
      {"SELECT CASE WHEN a > 1 THEN 1 WHEN a < 0 THEN -1 END FROM t",
       "SELECT (CASE (WHEN (> a 1) 1) (WHEN (< a 0) -1)) FROM t"},
      {"SELECT CASE WHEN a IS NULL THEN 0 ELSE a + 1 END * 2 FROM t",
       "SELECT (* (CASE (WHEN (IS_NULL a) 0) (ELSE (+ a 1))) 2) FROM t"},
      {"SELECT CASE WHEN a = 1 AND b = 2 THEN a || b ELSE NULL END FROM t",
       "SELECT (CASE (WHEN (AND (= a 1) (= b 2)) (|| a b)) (ELSE NULL)) FROM t"},
  });
}

/// Simple CASE: each WHEN becomes a comparison with the CASE operand
TEST_F(ParserExpressionTest, SimpleCase) {
  ExpectTrees({
      {"SELECT CASE a WHEN 1 THEN 'one' WHEN 2 THEN 'two' END FROM t",
       "SELECT (CASE (WHEN (= a 1) 'one') (WHEN (= a 2) 'two')) FROM t"},
  });
}

// =========================================================================
// 10. SUBQUERIES
// =========================================================================

TEST_F(ParserExpressionTest, Subqueries) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a IN (SELECT b FROM u)",
       "SELECT a FROM t WHERE (IN a (SELECT b FROM u))"},
      {"SELECT a FROM t WHERE a = ANY (SELECT b FROM u)",
       "SELECT a FROM t WHERE (IN a (SELECT b FROM u))"},
      {"SELECT a FROM t WHERE a NOT IN (SELECT b FROM u)",
       "SELECT a FROM t WHERE (NOT (IN a (SELECT b FROM u)))"},
      {"SELECT a FROM t WHERE EXISTS (SELECT 1 FROM u WHERE u.x = t.x)",
       "SELECT a FROM t WHERE (EXISTS (SELECT 1 FROM u WHERE (= u.x t.x)))"},
      {"SELECT a FROM t WHERE NOT EXISTS (SELECT 1 FROM u)",
       "SELECT a FROM t WHERE (NOT (EXISTS (SELECT 1 FROM u)))"},
      {"SELECT a FROM t WHERE a = (SELECT max(b) FROM u)",
       "SELECT a FROM t WHERE (= a (SELECT (MAX b) FROM u))"},
      {"SELECT a + (SELECT min(b) FROM u) FROM t", "SELECT (+ a (SELECT (MIN b) FROM u)) FROM t"},
  });
}

// =========================================================================
// 11. COLUMNS AND PARAMETERS
// =========================================================================

TEST_F(ParserExpressionTest, ColumnReferences) {
  ExpectTrees({
      {"SELECT t.a FROM t", "SELECT t.a FROM t"},
      {"SELECT T.A FROM t", "SELECT t.a FROM t"}, // identifiers are lowercased
      {"SELECT \"A\" FROM t", "SELECT A FROM t"}, // ...unless quoted
      {"SELECT * FROM t", "SELECT * FROM t"},
      {"SELECT t.* FROM t", "SELECT t.* FROM t"},
      {"SELECT a, b, c FROM t", "SELECT a, b, c FROM t"},
      {"SELECT a + 1 AS x, b AS y FROM t", "SELECT (+ a 1) AS x, b AS y FROM t"},
      {"SELECT t.a + u.b FROM t", "SELECT (+ t.a u.b) FROM t"},
  });
}

TEST_F(ParserExpressionTest, Parameters) {
  ExpectTrees({
      {"SELECT a FROM t WHERE a = $1", "SELECT a FROM t WHERE (= a $1)"},
      {"SELECT a FROM t WHERE a = $1 AND b < $2 + 1",
       "SELECT a FROM t WHERE (AND (= a $1) (< b (+ $2 1)))"},
  });
}

// =========================================================================
// 12. ERRORS
// =========================================================================

TEST_F(ParserExpressionTest, SyntaxErrors) {
  ExpectErrors({
      "SELECT a FROM table", // TABLE is a reserved word
      "SELECT a +",
      "SELECT (a + b FROM t",
      "SELECT a FROM t WHERE",
      "SELECT a FROM t WHERE a < b < c", // comparisons don't chain
      "SELECT a FROM t WHERE a = b = c",
  });
}

/// Valid SQL this parser doesn't support (yet)
TEST_F(ParserExpressionTest, UnsupportedSyntax) {
  ExpectErrors({
      "SELECT a FROM t WHERE a ILIKE 'x'",
      "SELECT a ^ 2 FROM t",
      "SELECT a & b FROM t",
      "SELECT ~a FROM t",
      "SELECT a FROM t WHERE a BETWEEN SYMMETRIC 1 AND 2",
      "SELECT a FROM t WHERE a > ANY (SELECT b FROM u)",
      "SELECT a FROM t WHERE a IS TRUE",
      "SELECT sum(a, b) FROM t", // aggregates take one argument
  });
}

TEST_F(ParserExpressionTest, InvalidTypes) {
  ExpectErrors({
      "SELECT CAST(a AS DECIMAL(50, 2)) FROM t", // precision > 38
      "SELECT CAST(a AS DECIMAL(5, 6)) FROM t",  // scale > precision
      "SELECT CAST(a AS DECIMAL(0)) FROM t",
      "SELECT a::geometry FROM t", // unknown type
  });
}

} // namespace