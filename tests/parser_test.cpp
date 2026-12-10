#include <gtest/gtest.h>

#include "parser/create_statement.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "parser/expressions/aggregate_expression.hpp"
#include "parser/expressions/case_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/function_expression.hpp"
#include "parser/expressions/parameter_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/expressions/table_star_expression.hpp"
#include "parser/parse_result.hpp"
#include "parser/postgres_parser.hpp"
#include "parser/select_statement.hpp"
#include "parser/table_ref.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace db7;
using parser::ExpressionType;

namespace {

// =========================================================================
// HELPERS
// =========================================================================

std::unique_ptr<parser::ParseResult> Parse(const std::string &sql) {
  return parser::PostgresParser::BuildParseTree(sql);
}

/// Parses a single SELECT. The ParseResult owns the tree, so keep it alive in the test.
ManagedPointer<parser::SelectStatement> SelectOf(parser::ParseResult &result) {
  EXPECT_EQ(result.NumStatements(), 1u);
  EXPECT_EQ(result.GetStatement(0)->GetType(), parser::StatementType::SELECT);
  return result.GetStatement(0).CastManagedPointerTo<parser::SelectStatement>();
}

ManagedPointer<parser::CreateStatement> CreateOf(parser::ParseResult &result) {
  EXPECT_EQ(result.NumStatements(), 1u);
  EXPECT_EQ(result.GetStatement(0)->GetType(), parser::StatementType::CREATE);
  return result.GetStatement(0).CastManagedPointerTo<parser::CreateStatement>();
}

ManagedPointer<parser::AbstractExpression> Col(ManagedPointer<parser::SelectStatement> s,
                                               size_t i) {
  return s->GetSelectColumns().at(i);
}

template <typename T>
ManagedPointer<T> As(ManagedPointer<parser::AbstractExpression> e) {
  return e.CastManagedPointerTo<T>();
}

SqlTypeId TypeOf(ManagedPointer<parser::AbstractExpression> e) {
  return e->GetReturnValueType().GetTypeId();
}

/// Integer::val_ is a u64; read it back as signed.
int64_t IntOf(ManagedPointer<parser::AbstractExpression> e) {
  EXPECT_EQ(e->GetExpressionType(), ExpressionType::VALUE_CONSTANT);
  return static_cast<int64_t>(As<parser::ConstantValueExpression>(e)->GetInteger().val_);
}

/// WHERE clause of "SELECT * FROM t WHERE <predicate>".
ManagedPointer<parser::AbstractExpression> WhereOf(parser::ParseResult &result) {
  return SelectOf(result)->GetSelectCondition();
}

/// A name exactly as the parser stored it. Comparing an Identifier with a string ignores case,
/// which would hide lowercasing bugs, so the tests compare the raw text instead.
const std::string &Name(const Identifier &id) { return id.GetIdentifierName(); }

std::vector<std::string> Names(const std::vector<Identifier> &ids) {
  std::vector<std::string> out;
  for (const auto &id : ids) out.push_back(id.GetIdentifierName());
  return out;
}

// =========================================================================
// STATEMENTS
// =========================================================================

TEST(ParserTest, MultipleStatements) {
  auto r = Parse("SELECT 1; SELECT 2;");
  ASSERT_EQ(r->NumStatements(), 2u);
  EXPECT_EQ(r->GetStatement(0)->GetType(), parser::StatementType::SELECT);
  EXPECT_EQ(r->GetStatement(1)->GetType(), parser::StatementType::SELECT);
}

TEST(ParserTest, SyntaxErrorsThrow) {
  EXPECT_ANY_THROW(Parse("SELEC 1"));
  EXPECT_ANY_THROW(Parse("SELECT FROM WHERE"));
  EXPECT_ANY_THROW(Parse("SELECT 1 +"));
  EXPECT_ANY_THROW(Parse("CREATE TABLE (a INT)"));
}

// INSERT has no transform yet. Update this test when it's added.
TEST(ParserTest, UnsupportedStatementIsRejected) {
  EXPECT_ANY_THROW(Parse("INSERT INTO t VALUES (1)"));
}

// =========================================================================
// CONSTANTS
// =========================================================================

TEST(ParserTest, IntegerConstants) {
  auto r = Parse("SELECT 1, -5, 3000000000");
  auto s = SelectOf(*r);
  ASSERT_EQ(s->GetSelectColumns().size(), 3u);

  EXPECT_EQ(TypeOf(Col(s, 0)), SqlTypeId::Integer);
  EXPECT_EQ(IntOf(Col(s, 0)), 1);

  // Postgres folds the minus sign into the constant.
  EXPECT_EQ(IntOf(Col(s, 1)), -5);

  // Doesn't fit in 32 bits, so it can't be an INTEGER.
  EXPECT_EQ(TypeOf(Col(s, 2)), SqlTypeId::BigInt);
  EXPECT_EQ(IntOf(Col(s, 2)), 3000000000LL);
}

TEST(ParserTest, StringNullAndFloatConstants) {
  auto r = Parse("SELECT 'abc', NULL, 1.5");
  auto s = SelectOf(*r);

  auto str = As<parser::ConstantValueExpression>(Col(s, 0));
  EXPECT_EQ(TypeOf(Col(s, 0)), SqlTypeId::Varchar);
  EXPECT_EQ(str->Peek<std::string_view>(), "abc");

  EXPECT_EQ(Col(s, 1)->GetExpressionType(), ExpressionType::VALUE_CONSTANT);
  EXPECT_TRUE(As<parser::ConstantValueExpression>(Col(s, 1))->IsNull());

  // Either representation is fine for a literal with a decimal point.
  const auto f = TypeOf(Col(s, 2));
  EXPECT_TRUE(f == SqlTypeId::Double || f == SqlTypeId::Decimal);
}

// =========================================================================
// SELECT LIST
// =========================================================================

TEST(ParserTest, ColumnReferences) {
  auto r = Parse("SELECT a, t.b FROM t");
  auto s = SelectOf(*r);

  auto a = As<parser::ColumnValueExpression>(Col(s, 0));
  EXPECT_EQ(Col(s, 0)->GetExpressionType(), ExpressionType::COLUMN_VALUE);
  EXPECT_EQ(Name(a->GetColumnName()), "a");
  EXPECT_TRUE(a->GetTableAlias().Empty());

  auto b = As<parser::ColumnValueExpression>(Col(s, 1));
  EXPECT_EQ(Name(b->GetColumnName()), "b");
  EXPECT_EQ(Name(b->GetTableAlias().GetName()), "t");
}

TEST(ParserTest, StarAndTableStar) {
  {
    auto r = Parse("SELECT * FROM t");
    auto s = SelectOf(*r);
    ASSERT_EQ(Col(s, 0)->GetExpressionType(), ExpressionType::TABLE_STAR);
    EXPECT_FALSE(As<parser::TableStarExpression>(Col(s, 0))->IsTargetTableSpecified());
  }
  {
    auto r = Parse("SELECT t.* FROM t");
    auto s = SelectOf(*r);
    ASSERT_EQ(Col(s, 0)->GetExpressionType(), ExpressionType::TABLE_STAR);
    EXPECT_TRUE(As<parser::TableStarExpression>(Col(s, 0))->IsTargetTableSpecified());
  }
}

TEST(ParserTest, ColumnAliasAndDistinct) {
  auto r = Parse("SELECT DISTINCT a AS x FROM t");
  auto s = SelectOf(*r);
  EXPECT_TRUE(s->IsSelectDistinct());
  EXPECT_EQ(Name(Col(s, 0)->GetAliasName()), "x");

  auto r2 = Parse("SELECT a FROM t");
  EXPECT_FALSE(SelectOf(*r2)->IsSelectDistinct());
}

TEST(ParserTest, ArithmeticOperatorsAndPrecedence) {
  auto r = Parse("SELECT a + b * 2, a - 1, a / 2, a % 3 FROM t");
  auto s = SelectOf(*r);

  // * binds tighter than +: (a + (b * 2))
  ASSERT_EQ(Col(s, 0)->GetExpressionType(), ExpressionType::OPERATOR_PLUS);
  ASSERT_EQ(Col(s, 0)->GetChildrenSize(), 2u);
  EXPECT_EQ(Col(s, 0)->GetChild(0)->GetExpressionType(), ExpressionType::COLUMN_VALUE);
  EXPECT_EQ(Col(s, 0)->GetChild(1)->GetExpressionType(), ExpressionType::OPERATOR_MULTIPLY);

  EXPECT_EQ(Col(s, 1)->GetExpressionType(), ExpressionType::OPERATOR_MINUS);
  EXPECT_EQ(Col(s, 2)->GetExpressionType(), ExpressionType::OPERATOR_DIVIDE);
  EXPECT_EQ(Col(s, 3)->GetExpressionType(), ExpressionType::OPERATOR_MOD);
}

TEST(ParserTest, CaseExpressions) {
  auto r = Parse("SELECT CASE WHEN a = 1 THEN 'x' WHEN a = 2 THEN 'y' ELSE 'z' END, "
                 "CASE a WHEN 1 THEN 'one' END FROM t");
  auto s = SelectOf(*r);

  ASSERT_EQ(Col(s, 0)->GetExpressionType(), ExpressionType::OPERATOR_CASE_EXPR);
  auto searched = As<parser::CaseExpression>(Col(s, 0));
  ASSERT_EQ(searched->GetWhenClauseSize(), 2u);
  EXPECT_EQ(searched->GetWhenClauseCondition(0)->GetExpressionType(),
            ExpressionType::COMPARE_EQUAL);
  EXPECT_NE(searched->GetDefaultClause(), nullptr);

  ASSERT_EQ(Col(s, 1)->GetExpressionType(), ExpressionType::OPERATOR_CASE_EXPR);
  auto simple = As<parser::CaseExpression>(Col(s, 1));
  EXPECT_EQ(simple->GetWhenClauseSize(), 1u);
  EXPECT_EQ(simple->GetDefaultClause(), nullptr);
}

TEST(ParserTest, TypeCasts) {
  auto r = Parse("SELECT CAST('1' AS INTEGER), '2'::BIGINT, CAST('1.25' AS DECIMAL(10, 2))");
  auto s = SelectOf(*r);

  ASSERT_EQ(Col(s, 0)->GetExpressionType(), ExpressionType::OPERATOR_CAST);
  EXPECT_EQ(TypeOf(Col(s, 0)), SqlTypeId::Integer);
  ASSERT_EQ(Col(s, 0)->GetChildrenSize(), 1u);
  EXPECT_EQ(TypeOf(Col(s, 0)->GetChild(0)), SqlTypeId::Varchar); // converted later by the binder

  ASSERT_EQ(Col(s, 1)->GetExpressionType(), ExpressionType::OPERATOR_CAST);
  EXPECT_EQ(TypeOf(Col(s, 1)), SqlTypeId::BigInt);

  ASSERT_EQ(Col(s, 2)->GetExpressionType(), ExpressionType::OPERATOR_CAST);
  const SqlType dec = Col(s, 2)->GetReturnValueType();
  EXPECT_EQ(dec.GetTypeId(), SqlTypeId::Decimal);
  EXPECT_EQ(dec.precision, 10);
  EXPECT_EQ(dec.scale, 2);
}

TEST(ParserTest, Parameters) {
  auto r = Parse("SELECT * FROM t WHERE a = $1 AND b = $2");
  auto where = WhereOf(*r);
  ASSERT_EQ(where->GetExpressionType(), ExpressionType::CONJUNCTION_AND);

  auto p1 = where->GetChild(0)->GetChild(1);
  auto p2 = where->GetChild(1)->GetChild(1);
  ASSERT_EQ(p1->GetExpressionType(), ExpressionType::VALUE_PARAMETER);
  ASSERT_EQ(p2->GetExpressionType(), ExpressionType::VALUE_PARAMETER);
  EXPECT_EQ(As<parser::ParameterValueExpression>(p1)->GetValueIdx(), 0u); // $1 is index 0
  EXPECT_EQ(As<parser::ParameterValueExpression>(p2)->GetValueIdx(), 1u);
}

TEST(ParserTest, Aggregates) {
  auto r = Parse("SELECT COUNT(*), COUNT(DISTINCT a), SUM(a), MIN(a), MAX(a), AVG(a) FROM t");
  auto s = SelectOf(*r);

  EXPECT_EQ(Col(s, 0)->GetExpressionType(), ExpressionType::AGGREGATE_COUNT);
  ASSERT_EQ(Col(s, 0)->GetChildrenSize(), 1u);
  EXPECT_EQ(Col(s, 0)->GetChild(0)->GetExpressionType(), ExpressionType::STAR);
  EXPECT_FALSE(As<parser::AggregateExpression>(Col(s, 0))->IsDistinct());

  EXPECT_EQ(Col(s, 1)->GetExpressionType(), ExpressionType::AGGREGATE_COUNT);
  EXPECT_TRUE(As<parser::AggregateExpression>(Col(s, 1))->IsDistinct());

  EXPECT_EQ(Col(s, 2)->GetExpressionType(), ExpressionType::AGGREGATE_SUM);
  EXPECT_EQ(Col(s, 3)->GetExpressionType(), ExpressionType::AGGREGATE_MIN);
  EXPECT_EQ(Col(s, 4)->GetExpressionType(), ExpressionType::AGGREGATE_MAX);
  EXPECT_EQ(Col(s, 5)->GetExpressionType(), ExpressionType::AGGREGATE_AVG);
}

TEST(ParserTest, FunctionCall) {
  auto r = Parse("SELECT lower(a) FROM t");
  auto s = SelectOf(*r);
  ASSERT_EQ(Col(s, 0)->GetExpressionType(), ExpressionType::FUNCTION);
  EXPECT_EQ(As<parser::FunctionExpression>(Col(s, 0))->GetFuncName(), "lower");
  EXPECT_EQ(Col(s, 0)->GetChildrenSize(), 1u);
}

// =========================================================================
// WHERE PREDICATES
// =========================================================================

TEST(ParserTest, ComparisonOperators) {
  const std::vector<std::pair<std::string, ExpressionType>> cases = {
      {"a = 1", ExpressionType::COMPARE_EQUAL},
      {"a <> 1", ExpressionType::COMPARE_NOT_EQUAL},
      {"a != 1", ExpressionType::COMPARE_NOT_EQUAL},
      {"a < 1", ExpressionType::COMPARE_LESS_THAN},
      {"a > 1", ExpressionType::COMPARE_GREATER_THAN},
      {"a <= 1", ExpressionType::COMPARE_LESS_THAN_OR_EQUAL_TO},
      {"a >= 1", ExpressionType::COMPARE_GREATER_THAN_OR_EQUAL_TO},
      {"a LIKE 'x%'", ExpressionType::COMPARE_LIKE},
      {"a NOT LIKE 'x%'", ExpressionType::COMPARE_NOT_LIKE},
      {"a IN (1, 2, 3)", ExpressionType::COMPARE_IN},
  };
  for (const auto &[pred, expected] : cases) {
    SCOPED_TRACE(pred);
    auto r = Parse("SELECT * FROM t WHERE " + pred);
    auto where = WhereOf(*r);
    ASSERT_NE(where, nullptr);
    EXPECT_EQ(where->GetExpressionType(), expected);
    EXPECT_EQ(TypeOf(where), SqlTypeId::Boolean);
  }
}

TEST(ParserTest, BooleanLogicAndPrecedence) {
  // AND binds tighter than OR: (a = 1 AND b = 2) OR c = 3
  auto r = Parse("SELECT * FROM t WHERE a = 1 AND b = 2 OR c = 3");
  auto where = WhereOf(*r);
  ASSERT_EQ(where->GetExpressionType(), ExpressionType::CONJUNCTION_OR);
  EXPECT_EQ(where->GetChild(0)->GetExpressionType(), ExpressionType::CONJUNCTION_AND);
  EXPECT_EQ(where->GetChild(1)->GetExpressionType(), ExpressionType::COMPARE_EQUAL);

  auto r2 = Parse("SELECT * FROM t WHERE NOT a = 1");
  EXPECT_EQ(WhereOf(*r2)->GetExpressionType(), ExpressionType::OPERATOR_NOT);
}

TEST(ParserTest, NullTests) {
  auto r = Parse("SELECT * FROM t WHERE a IS NULL");
  EXPECT_EQ(WhereOf(*r)->GetExpressionType(), ExpressionType::OPERATOR_IS_NULL);

  auto r2 = Parse("SELECT * FROM t WHERE a IS NOT NULL");
  EXPECT_EQ(WhereOf(*r2)->GetExpressionType(), ExpressionType::OPERATOR_IS_NOT_NULL);
}

TEST(ParserTest, Subqueries) {
  {
    auto r = Parse("SELECT * FROM t WHERE a IN (SELECT b FROM u)");
    auto where = WhereOf(*r);
    ASSERT_EQ(where->GetExpressionType(), ExpressionType::COMPARE_IN);
    ASSERT_EQ(where->GetChildrenSize(), 2u);
    ASSERT_EQ(where->GetChild(1)->GetExpressionType(), ExpressionType::ROW_SUBQUERY);
    EXPECT_NE(As<parser::SubqueryExpression>(where->GetChild(1))->GetSubselect(), nullptr);
  }
  {
    auto r = Parse("SELECT * FROM t WHERE EXISTS (SELECT 1 FROM u)");
    auto where = WhereOf(*r);
    ASSERT_EQ(where->GetExpressionType(), ExpressionType::OPERATOR_EXISTS);
    EXPECT_EQ(where->GetChild(0)->GetExpressionType(), ExpressionType::ROW_SUBQUERY);
  }
  {
    auto r = Parse("SELECT (SELECT 1)");
    auto s = SelectOf(*r);
    ASSERT_EQ(Col(s, 0)->GetExpressionType(), ExpressionType::ROW_SUBQUERY);
    EXPECT_NE(As<parser::SubqueryExpression>(Col(s, 0))->GetSubselect(), nullptr);
  }
}

// =========================================================================
// FROM CLAUSE
// =========================================================================

TEST(ParserTest, NoFromClause) {
  auto r = Parse("SELECT 1");
  EXPECT_EQ(SelectOf(*r)->GetSelectTable(), nullptr);
}

TEST(ParserTest, TableWithAndWithoutAlias) {
  {
    auto r = Parse("SELECT * FROM orders");
    auto table = SelectOf(*r)->GetSelectTable();
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->GetTableReferenceType(), parser::TableReferenceType::NAME);
    EXPECT_EQ(Name(table->GetTableName()), "orders");
    EXPECT_EQ(Name(table->GetAlias().GetName()), "orders"); // no alias: defaults to the table name
  }
  {
    auto r = Parse("SELECT * FROM orders AS o");
    auto table = SelectOf(*r)->GetSelectTable();
    EXPECT_EQ(Name(table->GetTableName()), "orders");
    EXPECT_EQ(Name(table->GetAlias().GetName()), "o");
  }
}

TEST(ParserTest, CrossProduct) {
  auto r = Parse("SELECT * FROM t, u");
  auto table = SelectOf(*r)->GetSelectTable();
  ASSERT_EQ(table->GetTableReferenceType(), parser::TableReferenceType::CROSS_PRODUCT);
  ASSERT_EQ(table->GetList().size(), 2u);
  EXPECT_EQ(Name(table->GetList()[0]->GetTableName()), "t");
  EXPECT_EQ(Name(table->GetList()[1]->GetTableName()), "u");
}

TEST(ParserTest, JoinTypes) {
  const std::vector<std::pair<std::string, parser::JoinType>> cases = {
      {"JOIN", parser::JoinType::INNER},
      {"INNER JOIN", parser::JoinType::INNER},
      {"LEFT JOIN", parser::JoinType::LEFT},
      {"RIGHT JOIN", parser::JoinType::RIGHT},
      {"FULL OUTER JOIN", parser::JoinType::OUTER},
  };
  for (const auto &[kw, expected] : cases) {
    SCOPED_TRACE(kw);
    auto r = Parse("SELECT * FROM t " + kw + " u ON t.a = u.b");
    auto table = SelectOf(*r)->GetSelectTable();
    ASSERT_EQ(table->GetTableReferenceType(), parser::TableReferenceType::JOIN);
    auto join = table->GetJoin();
    ASSERT_NE(join, nullptr);
    EXPECT_EQ(join->GetJoinType(), expected);
    EXPECT_EQ(Name(join->GetLeftTable()->GetTableName()), "t");
    EXPECT_EQ(Name(join->GetRightTable()->GetTableName()), "u");
    ASSERT_NE(join->GetJoinCondition(), nullptr);
    EXPECT_EQ(join->GetJoinCondition()->GetExpressionType(), ExpressionType::COMPARE_EQUAL);
  }
}

TEST(ParserTest, DerivedTable) {
  auto r = Parse("SELECT s.x FROM (SELECT 1 AS x) AS s");
  auto table = SelectOf(*r)->GetSelectTable();
  ASSERT_EQ(table->GetTableReferenceType(), parser::TableReferenceType::SELECT);
  EXPECT_EQ(Name(table->GetAlias().GetName()), "s");
  ASSERT_NE(table->GetSelect(), nullptr);
  EXPECT_EQ(table->GetSelect()->GetSelectColumns().size(), 1u);
}

// =========================================================================
// GROUP BY / HAVING / ORDER BY / LIMIT / UNION / WITH
// =========================================================================

TEST(ParserTest, GroupByHaving) {
  auto r = Parse("SELECT a, b, COUNT(*) FROM t GROUP BY a, b HAVING COUNT(*) > 1");
  auto group_by = SelectOf(*r)->GetSelectGroupBy();
  ASSERT_NE(group_by, nullptr);
  EXPECT_EQ(group_by->GetColumns().size(), 2u);
  ASSERT_NE(group_by->GetHaving(), nullptr);
  EXPECT_EQ(group_by->GetHaving()->GetExpressionType(), ExpressionType::COMPARE_GREATER_THAN);

  auto r2 = Parse("SELECT a FROM t GROUP BY a");
  EXPECT_EQ(SelectOf(*r2)->GetSelectGroupBy()->GetHaving(), nullptr);
}

TEST(ParserTest, OrderBy) {
  auto r = Parse("SELECT a, b FROM t ORDER BY a DESC, b");
  auto order_by = SelectOf(*r)->GetSelectOrderBy();
  ASSERT_NE(order_by, nullptr);
  ASSERT_EQ(order_by->GetOrderByExpressionsSize(), 2u);
  const auto types = order_by->GetOrderByTypes();
  EXPECT_EQ(types[0], parser::OrderType::kOrderDesc);
  EXPECT_EQ(types[1], parser::OrderType::kOrderAsc); // ASC is the default
}

TEST(ParserTest, LimitOffset) {
  {
    auto r = Parse("SELECT a FROM t LIMIT 10 OFFSET 5");
    auto limit = SelectOf(*r)->GetSelectLimit();
    ASSERT_NE(limit, nullptr);
    EXPECT_EQ(limit->GetLimit(), 10);
    EXPECT_EQ(limit->GetOffset(), 5);
  }
  {
    auto r = Parse("SELECT a FROM t LIMIT 10");
    auto limit = SelectOf(*r)->GetSelectLimit();
    ASSERT_NE(limit, nullptr);
    EXPECT_EQ(limit->GetLimit(), 10);
    EXPECT_EQ(limit->GetOffset(), parser::LimitDescription::NO_OFFSET);
  }
  {
    // No LIMIT clause: the parser still creates a LimitDescription, with both values unset.
    auto r = Parse("SELECT a FROM t");
    auto limit = SelectOf(*r)->GetSelectLimit();
    ASSERT_NE(limit, nullptr);
    EXPECT_EQ(limit->GetLimit(), parser::LimitDescription::NO_LIMIT);
    EXPECT_EQ(limit->GetOffset(), parser::LimitDescription::NO_OFFSET);
  }
}

TEST(ParserTest, Union) {
  auto r = Parse("SELECT a FROM t UNION SELECT b FROM u");
  auto s = SelectOf(*r);
  ASSERT_TRUE(s->HasUnionSelect());
  ASSERT_NE(s->GetUnionSelect(), nullptr);
  EXPECT_EQ(s->GetUnionSelect()->GetSelectColumns().size(), 1u);
}

TEST(ParserTest, CommonTableExpressions) {
  auto r = Parse("WITH c(y) AS (SELECT 1 AS x) SELECT y FROM c");
  auto s = SelectOf(*r);
  auto with = s->GetSelectWith();
  ASSERT_EQ(with.size(), 1u);
  EXPECT_TRUE(with[0]->IsCte());
  EXPECT_TRUE(with[0]->HasSelect());
  EXPECT_EQ(Name(with[0]->GetAlias().GetName()), "c");
  ASSERT_EQ(with[0]->GetCteColumnAliases().size(), 1u);
  EXPECT_EQ(Name(with[0]->GetCteColumnAliases()[0].GetName()), "y");
  EXPECT_FALSE(with[0]->IsSyntacticallyInductiveCte());
  EXPECT_EQ(Name(s->GetSelectTable()->GetTableName()), "c");
}

TEST(ParserTest, RecursiveCte) {
  auto r = Parse("WITH RECURSIVE r(n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM r WHERE n < 5) "
                 "SELECT n FROM r");
  auto with = SelectOf(*r)->GetSelectWith();
  ASSERT_EQ(with.size(), 1u);
  EXPECT_TRUE(with[0]->IsSyntacticallyInductiveCte());
  EXPECT_TRUE(with[0]->IsStructurallyInductiveCte());
}

// =========================================================================
// CREATE
// =========================================================================

TEST(ParserTest, CreateTableColumns) {
  auto r = Parse("CREATE TABLE items ("
                 "  id BIGINT PRIMARY KEY,"
                 "  name VARCHAR(32) NOT NULL,"
                 "  price DECIMAL(10, 2),"
                 "  active BOOLEAN DEFAULT true,"
                 "  qty INT UNIQUE)");
  auto c = CreateOf(*r);
  EXPECT_EQ(c->GetCreateType(), parser::CreateStatement::kTable);
  EXPECT_EQ(Name(c->GetTableName()), "items");
  EXPECT_FALSE(c->IsIfNotExists());

  auto cols = c->GetColumns();
  ASSERT_EQ(cols.size(), 5u);

  EXPECT_EQ(Name(cols[0]->GetColumnName()), "id");
  EXPECT_EQ(cols[0]->GetColumnType(), parser::ColumnDefinition::DataType::BIGINT);
  EXPECT_TRUE(cols[0]->IsPrimaryKey());

  EXPECT_EQ(Name(cols[1]->GetColumnName()), "name");
  EXPECT_EQ(cols[1]->GetValueType().GetTypeId(), SqlTypeId::Varchar);
  EXPECT_FALSE(cols[1]->IsNullable());

  EXPECT_EQ(Name(cols[2]->GetColumnName()), "price");
  const SqlType price = cols[2]->GetValueType();
  EXPECT_EQ(price.GetTypeId(), SqlTypeId::Decimal);
  EXPECT_EQ(price.precision, 10);
  EXPECT_EQ(price.scale, 2);
  EXPECT_TRUE(cols[2]->IsNullable());

  EXPECT_EQ(cols[3]->GetValueType().GetTypeId(), SqlTypeId::Boolean);
  EXPECT_NE(cols[3]->GetDefaultExpression(), nullptr);
  EXPECT_EQ(cols[2]->GetDefaultExpression(), nullptr);

  EXPECT_EQ(cols[4]->GetValueType().GetTypeId(), SqlTypeId::Integer);
  EXPECT_TRUE(cols[4]->IsUnique());
}

TEST(ParserTest, CreateTableIfNotExists) {
  auto r = Parse("CREATE TABLE IF NOT EXISTS t (a INT)");
  EXPECT_TRUE(CreateOf(*r)->IsIfNotExists());
}

TEST(ParserTest, CreateTableDecimalDefaults) {
  auto r = Parse("CREATE TABLE t (a DECIMAL, b DECIMAL(5))");
  auto cols = CreateOf(*r)->GetColumns();
  ASSERT_EQ(cols.size(), 2u);
  EXPECT_EQ(cols[0]->GetValueType().precision, 18); // plain DECIMAL
  EXPECT_EQ(cols[0]->GetValueType().scale, 3);
  EXPECT_EQ(cols[1]->GetValueType().precision, 5); // DECIMAL(p) means scale 0
  EXPECT_EQ(cols[1]->GetValueType().scale, 0);
}

TEST(ParserTest, CreateTableForeignKeys) {
  auto r = Parse("CREATE TABLE orders (id INT, cid INT, "
                 "FOREIGN KEY (cid) REFERENCES customers (id) ON DELETE CASCADE)");
  auto fks = CreateOf(*r)->GetForeignKeys();
  ASSERT_EQ(fks.size(), 1u);
  EXPECT_EQ(Name(fks[0]->GetForeignKeySinkTableName()), "customers");
  EXPECT_EQ(Names(fks[0]->GetForeignKeySources()), std::vector<std::string>{"cid"});
  EXPECT_EQ(Names(fks[0]->GetForeignKeySinks()), std::vector<std::string>{"id"});
  EXPECT_EQ(fks[0]->GetForeignKeyDeleteAction(), parser::FKConstrActionType::CASCADE);
}

TEST(ParserTest, CreateIndex) {
  auto r = Parse("CREATE UNIQUE INDEX idx_ab ON t (a, b)");
  auto c = CreateOf(*r);
  EXPECT_EQ(c->GetCreateType(), parser::CreateStatement::kIndex);
  EXPECT_EQ(Name(c->GetIndexName()), "idx_ab");
  EXPECT_EQ(Name(c->GetTableName()), "t");
  EXPECT_TRUE(c->IsUniqueIndex());
  const auto &attrs = c->GetIndexAttributes();
  ASSERT_EQ(attrs.size(), 2u);
  EXPECT_EQ(Name(attrs[0].GetName()), "a");
  EXPECT_EQ(Name(attrs[1].GetName()), "b");

  auto r2 = Parse("CREATE INDEX idx_a ON t (a)");
  EXPECT_FALSE(CreateOf(*r2)->IsUniqueIndex());
}

TEST(ParserTest, CreateSchemaDatabaseView) {
  {
    auto r = Parse("CREATE SCHEMA sales");
    auto c = CreateOf(*r);
    EXPECT_EQ(c->GetCreateType(), parser::CreateStatement::kSchema);
    EXPECT_EQ(Name(c->GetNamespaceName()), "sales");
  }
  {
    auto r = Parse("CREATE DATABASE shop");
    auto c = CreateOf(*r);
    EXPECT_EQ(c->GetCreateType(), parser::CreateStatement::kDatabase);
    EXPECT_EQ(Name(c->GetDatabaseName()), "shop");
  }
  {
    auto r = Parse("CREATE VIEW v AS SELECT a FROM t");
    auto c = CreateOf(*r);
    EXPECT_EQ(c->GetCreateType(), parser::CreateStatement::kView);
    EXPECT_EQ(Name(c->GetViewName()), "v");
    ASSERT_NE(c->GetViewQuery(), nullptr);
    EXPECT_EQ(c->GetViewQuery()->GetSelectColumns().size(), 1u);
  }
}

TEST(ParserTest, CreateFunction) {
  auto r = Parse("CREATE FUNCTION add_one(x INTEGER) RETURNS INTEGER AS $$ "
                 "BEGIN RETURN x + 1; END; $$ LANGUAGE plpgsql");
  ASSERT_EQ(r->NumStatements(), 1u);
  EXPECT_EQ(r->GetStatement(0)->GetType(), parser::StatementType::CREATE_FUNC);
}

} // namespace