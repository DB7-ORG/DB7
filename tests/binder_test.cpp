#include <gtest/gtest.h>

#include "binder/bind_node_visitor.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/database_catalog.hpp"
#include "catalog/entries/schema_catalog_entry.hpp"
#include "catalog/objects/column_list.hpp"
#include "catalog/objects/create_table_info.hpp"
#include "parser/expressions/abstract_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/parse_result.hpp"
#include "parser/postgres_parser.hpp"
#include "parser/select_statement.hpp"
#include "storage/storage_manager.hpp"
#include "transaction/transaction_manager.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace db7;
using parser::ExpressionType;

namespace {

// =========================================================================
// FIXTURE
// =========================================================================

constexpr const char *kDataDir = ".data_binder_test";

/// One transaction, one database catalog, one accessor. No tables:
/// everything in BinderTest works without the catalog.
class BinderTest : public ::testing::Test {
protected:
  // Declaration order = construction order; destruction runs in reverse,
  // so everything is destroyed before the storage it uses.
  std::unique_ptr<storage::StorageManager> storage_;
  std::unique_ptr<transaction::TimestampManager> timestamps_;
  std::unique_ptr<shared::ObjectPool<shared::FixedBumpArena>> pool_;
  std::unique_ptr<transaction::TransactionManager> txn_manager_;
  std::unique_ptr<transaction::TransactionContext> txn_;
  std::unique_ptr<catalog::DatabaseCatalog> catalog_;
  catalog::SchemaCatalogEntry *schema_ = nullptr;
  std::unique_ptr<catalog::CatalogAccessor> accessor_;

  void SetUp() override {
    std::filesystem::remove_all(kDataDir);
    storage_ = std::make_unique<storage::StorageManager>(kDataDir);
    timestamps_ = std::make_unique<transaction::TimestampManager>();
    pool_ = std::make_unique<shared::ObjectPool<shared::FixedBumpArena>>(10'000, 2000);
    txn_manager_ = std::make_unique<transaction::TransactionManager>(
        timestamps_.get(), &storage_->GetBufferPool(), &storage_->GetVersionManager(), pool_.get());
    txn_ = txn_manager_->BeginTransaction();

    catalog_ = std::make_unique<catalog::DatabaseCatalog>(*storage_, Identifier("binder_test_db"));
    // Tables go into the default schema, where the binder looks up unqualified names.
    // CreateSchema returns nullptr if the catalog already made it in its constructor.
    const Identifier default_schema = catalog_->GetDefaultSchema();
    if (auto created = catalog_->CreateSchema(*txn_, default_schema)) {
      schema_ = &created->Cast<catalog::SchemaCatalogEntry>();
    } else {
      schema_ =
          &catalog_->GetSchema(*txn_, default_schema, catalog::OnEntryNotFound::THROW_EXCEPTION)
               ->Cast<catalog::SchemaCatalogEntry>();
    }

    // CHECK: the one line written without seeing catalog_accessor.hpp.
    // Construct your accessor however its constructor expects.
    accessor_ = std::make_unique<catalog::CatalogAccessor>(ManagedPointer(catalog_.get()), *txn_);
  }

  void TearDown() override {
    accessor_.reset();
    catalog_.reset();
    txn_.reset();
    txn_manager_.reset();
    pool_.reset();
    timestamps_.reset();
    storage_.reset();
    std::filesystem::remove_all(kDataDir);
    db7::shared::detail::ResetQueueId();
  }

  void CreateTable(const std::string &name,
                   const std::vector<std::pair<std::string, SqlType>> &columns) {
    catalog::ColumnList list;
    for (const auto &[col, type] : columns) {
      list.AddColumn(catalog::ColumnDefinition(Identifier(col), type));
    }
    catalog::CreateTableInfo info(*schema_, Identifier(name));
    info.columns = std::move(list);
    ASSERT_NE(catalog_->CreateTable(*txn_, info, *schema_), nullptr) << "creating " << name;
  }

  /// Parses and binds one statement. Throws whatever the parser or binder throws.
  std::unique_ptr<parser::ParseResult>
  Bind(const std::string &sql, std::vector<parser::ConstantValueExpression> *params = nullptr,
       std::vector<SqlType> *param_types = nullptr) {
    auto result = parser::PostgresParser::BuildParseTree(sql);
    binder::BindNodeVisitor binder(ManagedPointer(accessor_.get()));
    binder.BindNameToNode(ManagedPointer(result.get()), ManagedPointer(params),
                          ManagedPointer(param_types));
    return result;
  }

  /// Binding must fail, and the message must contain `needle` (empty: any error).
  void ExpectBindError(const std::string &sql, const std::string &needle) {
    try {
      Bind(sql);
      ADD_FAILURE() << "expected an error, but this bound fine: " << sql;
    } catch (const std::exception &e) {
      EXPECT_NE(std::string(e.what()).find(needle), std::string::npos)
          << "query:   " << sql << "\nmessage: " << e.what() << "\nexpected to contain: " << needle;
    }
  }
};

/// Same, plus two tables. These tests need BinderContext::AddRegularTable(catalog, table_ref,
/// db_oid) to be implemented: it's an empty stub in binder_context.hpp right now, so every one
/// of them fails with "column does not exist" until it registers the table.
class BinderTableTest : public BinderTest {
protected:
  void SetUp() override {
    BinderTest::SetUp();
    CreateTable("customers", {{"id", SqlType{SqlTypeId::BigInt, false}},
                              {"name", SqlType{SqlTypeId::Varchar, true}},
                              {"balance", SqlType{SqlTypeId::Decimal, true, 10, 2}}});
    CreateTable("orders", {{"id", SqlType{SqlTypeId::BigInt, false}},
                           {"customer_id", SqlType{SqlTypeId::BigInt, true}},
                           {"amount", SqlType{SqlTypeId::Integer, true}}});
  }
};

// =========================================================================
// HELPERS
// =========================================================================

ManagedPointer<parser::SelectStatement> SelectOf(parser::ParseResult &result) {
  return result.GetStatement(0).CastManagedPointerTo<parser::SelectStatement>();
}

ManagedPointer<parser::AbstractExpression> Col(parser::ParseResult &result, size_t i) {
  return SelectOf(result)->GetSelectColumns().at(i);
}

SqlTypeId TypeOf(ManagedPointer<parser::AbstractExpression> e) {
  return e->GetReturnValueType().GetTypeId();
}

ManagedPointer<parser::ConstantValueExpression>
Const(ManagedPointer<parser::AbstractExpression> e) {
  EXPECT_EQ(e->GetExpressionType(), ExpressionType::VALUE_CONSTANT);
  return e.CastManagedPointerTo<parser::ConstantValueExpression>();
}

int64_t IntOf(ManagedPointer<parser::AbstractExpression> e) {
  return static_cast<int64_t>(Const(e)->GetInteger().val_);
}

/// The constant inside CAST(<constant> AS ...), after the binder converted it.
ManagedPointer<parser::AbstractExpression> CastChild(ManagedPointer<parser::AbstractExpression> e) {
  EXPECT_EQ(e->GetExpressionType(), ExpressionType::OPERATOR_CAST);
  return e->GetChild(0);
}

// =========================================================================
// CONSTANTS AND CASTS (no tables needed)
// =========================================================================

TEST_F(BinderTest, ConstantKeepsItsType) {
  auto r = Bind("SELECT 1");
  EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::Integer);
  EXPECT_EQ(IntOf(Col(*r, 0)), 1);
}

TEST_F(BinderTest, SelectNullDefaultsToVarchar) {
  auto r = Bind("SELECT NULL");
  EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::Varchar); // Postgres: unknown -> text
  EXPECT_TRUE(Const(Col(*r, 0))->IsNull());
}

TEST_F(BinderTest, CastStringToIntegers) {
  auto r = Bind("SELECT CAST('42' AS INTEGER), ' -7 '::BIGINT, CAST('+3' AS SMALLINT)");

  auto a = CastChild(Col(*r, 0));
  EXPECT_EQ(TypeOf(a), SqlTypeId::Integer);
  EXPECT_EQ(IntOf(a), 42);

  auto b = CastChild(Col(*r, 1)); // surrounding whitespace is allowed
  EXPECT_EQ(TypeOf(b), SqlTypeId::BigInt);
  EXPECT_EQ(IntOf(b), -7);

  auto c = CastChild(Col(*r, 2)); // leading + is allowed
  EXPECT_EQ(TypeOf(c), SqlTypeId::SmallInt);
  EXPECT_EQ(IntOf(c), 3);
}

TEST_F(BinderTest, CastStringToBoolean) {
  auto r = Bind("SELECT CAST('yes' AS BOOLEAN), CAST('f' AS BOOLEAN)");
  auto yes = CastChild(Col(*r, 0));
  EXPECT_EQ(TypeOf(yes), SqlTypeId::Boolean);
  EXPECT_TRUE(Const(yes)->GetBoolVal().val_);
  EXPECT_FALSE(Const(CastChild(Col(*r, 1)))->GetBoolVal().val_);
}

TEST_F(BinderTest, CastStringToDecimalRoundsToScale) {
  auto r = Bind("SELECT CAST('12.345' AS DECIMAL(10, 2)), CAST('-0.5' AS DECIMAL(3, 0))");

  auto a = CastChild(Col(*r, 0));
  const SqlType t = a->GetReturnValueType();
  EXPECT_EQ(t.GetTypeId(), SqlTypeId::Decimal);
  EXPECT_EQ(t.precision, 10);
  EXPECT_EQ(t.scale, 2);
  EXPECT_EQ(static_cast<int64_t>(Const(a)->GetDecimalVal().val_), 1235); // 12.35, half away from 0

  EXPECT_EQ(static_cast<int64_t>(Const(CastChild(Col(*r, 1)))->GetDecimalVal().val_), -1);
}

TEST_F(BinderTest, CastIntegerConstantToOtherNumericTypes) {
  auto r = Bind("SELECT CAST(5 AS BIGINT), CAST(5 AS DECIMAL(4, 2))");
  EXPECT_EQ(TypeOf(CastChild(Col(*r, 0))), SqlTypeId::BigInt);
  EXPECT_EQ(IntOf(CastChild(Col(*r, 0))), 5);
  EXPECT_EQ(static_cast<int64_t>(Const(CastChild(Col(*r, 1)))->GetDecimalVal().val_), 500);
}

TEST_F(BinderTest, CastErrors) {
  ExpectBindError("SELECT CAST('abc' AS INTEGER)", "invalid input syntax");
  ExpectBindError("SELECT CAST('12x' AS INTEGER)", "invalid input syntax");
  ExpectBindError("SELECT CAST('' AS INTEGER)", "invalid input syntax");
  ExpectBindError("SELECT CAST('+-5' AS INTEGER)", "invalid input syntax");
  ExpectBindError("SELECT CAST('99999999999' AS INTEGER)", "out of range");
  ExpectBindError("SELECT CAST('40000' AS SMALLINT)", "out of range");
  ExpectBindError("SELECT CAST('maybe' AS BOOLEAN)", "invalid input syntax");
  ExpectBindError("SELECT CAST('1000' AS DECIMAL(4, 2))", "out of range");
  ExpectBindError("SELECT CAST('9.995' AS DECIMAL(3, 2))", "out of range"); // rounds to 10.00
  ExpectBindError("SELECT CAST(1000 AS DECIMAL(4, 2))", "out of range");
  ExpectBindError("SELECT CAST(3000000000 AS INTEGER)", "out of range");
}

// =========================================================================
// WHERE / ORDER BY / SELECT LIST RULES
// =========================================================================

TEST_F(BinderTest, WhereMustBeBoolean) {
  ExpectBindError("SELECT 1 WHERE 1", "argument of WHERE must be type boolean");
  ExpectBindError("SELECT 1 WHERE 'abc'", "");
}

TEST_F(BinderTest, WhereBooleanExpressionsBind) {
  for (const char *sql : {"SELECT 1 WHERE true", "SELECT 1 WHERE 1 = 1",
                          "SELECT 1 WHERE 1 < 2 AND 2 < 3", "SELECT 1 WHERE NOT 1 = 2"}) {
    SCOPED_TRACE(sql);
    auto r = Bind(sql);
    EXPECT_EQ(TypeOf(SelectOf(*r)->GetSelectCondition()), SqlTypeId::Boolean);
  }
}

TEST_F(BinderTest, OrderByPositionAndAlias) {
  {
    auto r = Bind("SELECT 1, 2 ORDER BY 2");
    auto order = SelectOf(*r)->GetSelectOrderBy()->GetOrderByExpressions();
    EXPECT_EQ(order[0].Get(), Col(*r, 1).Get()); // replaced by the second select item
  }
  {
    auto r = Bind("SELECT 1 AS x, 2 AS y ORDER BY x");
    auto order = SelectOf(*r)->GetSelectOrderBy()->GetOrderByExpressions();
    EXPECT_EQ(order[0].Get(), Col(*r, 0).Get());
  }
}

TEST_F(BinderTest, OrderByErrors) {
  ExpectBindError("SELECT 1, 2 ORDER BY 3", "is not in select list");
  ExpectBindError("SELECT 1 ORDER BY 0", "is not in select list");
  ExpectBindError("SELECT 1 ORDER BY 1.5", "non-integer constant in ORDER BY");
  ExpectBindError("SELECT 1 ORDER BY 'a'", "non-integer constant in ORDER BY");
}

TEST_F(BinderTest, ColumnsNeedAFromClause) {
  ExpectBindError("SELECT *", "SELECT * with no tables specified is not valid");
  ExpectBindError("SELECT a", "column \"a\" does not exist");
  ExpectBindError("SELECT t.a", "");
}

TEST_F(BinderTest, FunctionsAreNotSupportedYet) {
  ExpectBindError("SELECT lower('A')", "does not exist");
}

TEST_F(BinderTest, CountReturnsBigInt) {
  auto r = Bind("SELECT count(1)");
  EXPECT_EQ(Col(*r, 0)->GetExpressionType(), ExpressionType::AGGREGATE_COUNT);
  EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::BigInt);
}

// =========================================================================
// UNION / CTE / DERIVED TABLES (no catalog tables needed)
// =========================================================================

TEST_F(BinderTest, UnionChecksColumnCountAndTypes) {
  EXPECT_NO_THROW(Bind("SELECT 1 UNION SELECT 2"));
  ExpectBindError("SELECT 1 UNION SELECT 1, 2", "Mismatched schemas in union");
  ExpectBindError("SELECT 1 UNION SELECT 'a'", "Mismatched schemas in union");
}

TEST_F(BinderTest, CteColumnsResolve) {
  auto r = Bind("WITH c AS (SELECT 1 AS x) SELECT x FROM c");
  EXPECT_EQ(Col(*r, 0)->GetExpressionType(), ExpressionType::COLUMN_VALUE);
  EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::Integer);
}

TEST_F(BinderTest, CteColumnAliases) {
  auto r = Bind("WITH c(y) AS (SELECT 1) SELECT y FROM c");
  EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::Integer);

  ExpectBindError("WITH c(a, b) AS (SELECT 1) SELECT a FROM c", "columns available but");
  ExpectBindError("WITH c(y) AS (SELECT 1) SELECT nope FROM c", "does not exist");
}

TEST_F(BinderTest, DerivedTableColumnsResolve) {
  auto r = Bind("SELECT s.x FROM (SELECT 1 AS x) AS s");
  EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::Integer);

  ExpectBindError("SELECT s.nope FROM (SELECT 1 AS x) AS s", "");
}

// =========================================================================
// PARAMETERS
// =========================================================================

TEST_F(BinderTest, ParameterKeepsItsTypeWithoutAConstraint) {
  std::vector<parser::ConstantValueExpression> params;
  params.emplace_back(SqlType{SqlTypeId::Integer, false}, parser::Integer(7));
  std::vector<SqlType> types(1);

  auto r = Bind("SELECT $1", &params, &types);
  EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::Integer);
  EXPECT_EQ(types[0].GetTypeId(), SqlTypeId::Integer);
}

TEST_F(BinderTest, ParameterIsPromotedToTheDesiredType) {
  std::vector<parser::ConstantValueExpression> params;
  params.emplace_back(SqlType{SqlTypeId::Integer, false}, parser::Integer(7));
  std::vector<SqlType> types(1);

  Bind("SELECT CAST($1 AS BIGINT)", &params, &types);
  EXPECT_EQ(params[0].GetReturnValueType().GetTypeId(), SqlTypeId::BigInt);
  EXPECT_EQ(static_cast<int64_t>(params[0].GetInteger().val_), 7);
  EXPECT_EQ(types[0].GetTypeId(), SqlTypeId::BigInt); // remembered for the next execution
}

// =========================================================================
// CATALOG TABLES (need AddRegularTable, see BinderTableTest)
// =========================================================================

TEST_F(BinderTableTest, ColumnsGetCatalogTypes) {
  auto r = Bind("SELECT id, name, balance FROM customers");
  EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::BigInt);
  EXPECT_EQ(TypeOf(Col(*r, 1)), SqlTypeId::Varchar);
  const SqlType balance = Col(*r, 2)->GetReturnValueType();
  EXPECT_EQ(balance.GetTypeId(), SqlTypeId::Decimal);
  EXPECT_EQ(balance.precision, 10);
  EXPECT_EQ(balance.scale, 2);

  auto id = Col(*r, 0).CastManagedPointerTo<parser::ColumnValueExpression>();
  EXPECT_NE(id->GetTableOid(), catalog::INVALID_TABLE_OID);
}

TEST_F(BinderTableTest, QualifiedColumns) {
  for (const char *sql : {"SELECT c.name FROM customers c", "SELECT customers.name FROM customers",
                          "SELECT C.NAME FROM customers c"}) {
    SCOPED_TRACE(sql);
    auto r = Bind(sql);
    EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::Varchar);
  }
}

TEST_F(BinderTableTest, UnknownNames) {
  ExpectBindError("SELECT nope FROM customers", "column \"nope\" does not exist");
  ExpectBindError("SELECT c.nope FROM customers c", "does not exist");
  ExpectBindError("SELECT x.id FROM customers c", "");
  ExpectBindError("SELECT 1 FROM no_such_table", "");
}

TEST_F(BinderTableTest, StarExpandsToAllColumns) {
  auto r = Bind("SELECT * FROM customers");
  auto cols = SelectOf(*r)->GetSelectColumns();
  ASSERT_EQ(cols.size(), 3u);
  const char *names[] = {"id", "name", "balance"};
  for (size_t i = 0; i < 3; ++i) {
    ASSERT_EQ(cols[i]->GetExpressionType(), ExpressionType::COLUMN_VALUE);
    EXPECT_EQ(cols[i].CastManagedPointerTo<parser::ColumnValueExpression>()->GetColumnName(),
              names[i]);
  }
}

TEST_F(BinderTableTest, ConstantsTakeTheColumnTypeInComparisons) {
  {
    auto r = Bind("SELECT name FROM customers WHERE id = '5'");
    auto rhs = SelectOf(*r)->GetSelectCondition()->GetChild(1);
    EXPECT_EQ(TypeOf(rhs), SqlTypeId::BigInt);
    EXPECT_EQ(IntOf(rhs), 5);
  }
  {
    auto r = Bind("SELECT name FROM customers WHERE id = 5"); // INTEGER literal widened
    EXPECT_EQ(TypeOf(SelectOf(*r)->GetSelectCondition()->GetChild(1)), SqlTypeId::BigInt);
  }
  {
    auto r = Bind("SELECT name FROM customers WHERE balance = '12.345'");
    auto rhs = SelectOf(*r)->GetSelectCondition()->GetChild(1);
    EXPECT_EQ(TypeOf(rhs), SqlTypeId::Decimal);
    EXPECT_EQ(static_cast<int64_t>(Const(rhs)->GetDecimalVal().val_), 1235);
  }
}

TEST_F(BinderTableTest, ComparisonConversionErrors) {
  ExpectBindError("SELECT id FROM customers WHERE id = 'abc'", "invalid input syntax");
  ExpectBindError("SELECT id FROM orders WHERE amount = 3000000000", "out of range");
}

TEST_F(BinderTableTest, Joins) {
  auto r = Bind("SELECT c.name, o.amount FROM customers c JOIN orders o ON c.id = o.customer_id");
  EXPECT_EQ(TypeOf(Col(*r, 0)), SqlTypeId::Varchar);
  EXPECT_EQ(TypeOf(Col(*r, 1)), SqlTypeId::Integer);

  EXPECT_NO_THROW(
      Bind("SELECT c.name FROM customers c LEFT JOIN orders o ON c.id = o.customer_id"));
  EXPECT_NO_THROW(
      Bind("SELECT c.name, o.id FROM customers c, orders o WHERE c.id = o.customer_id"));
}

TEST_F(BinderTableTest, AmbiguousColumn) {
  ExpectBindError("SELECT id FROM customers, orders", "mbiguous");
}

TEST_F(BinderTableTest, GroupByHavingOrderBy) {
  auto r = Bind("SELECT name, count(*) FROM customers GROUP BY name HAVING count(*) > 1 "
                "ORDER BY name");
  EXPECT_EQ(TypeOf(Col(*r, 1)), SqlTypeId::BigInt);
  auto order = SelectOf(*r)->GetSelectOrderBy()->GetOrderByExpressions();
  EXPECT_EQ(order[0].Get(), Col(*r, 0).Get());
}

TEST_F(BinderTableTest, UnionIgnoresNullability) {
  // customers.id is NOT NULL, orders.customer_id is nullable: same type for UNION.
  EXPECT_NO_THROW(Bind("SELECT id FROM customers UNION SELECT customer_id FROM orders"));
  ExpectBindError("SELECT id FROM customers UNION SELECT name FROM customers",
                  "Mismatched schemas in union");
}

TEST_F(BinderTableTest, Subqueries) {
  EXPECT_NO_THROW(Bind("SELECT name FROM customers WHERE id IN (SELECT customer_id FROM orders)"));

  auto r = Bind("SELECT c.name FROM customers c "
                "WHERE EXISTS (SELECT 1 FROM orders o WHERE o.customer_id = c.id)");
  auto exists = SelectOf(*r)->GetSelectCondition();
  ASSERT_EQ(exists->GetExpressionType(), ExpressionType::OPERATOR_EXISTS);
  auto inner =
      exists->GetChild(0).CastManagedPointerTo<parser::SubqueryExpression>()->GetSubselect();
  auto cmp = inner->GetSelectCondition();
  // o.customer_id is found in the subquery's own FROM (depth 1), c.id in the outer query's (depth
  // 0).
  EXPECT_EQ(cmp->GetChild(0)->GetDepth(), 1);
  EXPECT_EQ(cmp->GetChild(1)->GetDepth(), 0);
}

TEST_F(BinderTableTest, ComparisonOfMixedWidthArithmetic) {
  CreateTable("nums", {{"a", SqlType{SqlTypeId::SmallInt, true}},
                       {"b", SqlType{SqlTypeId::BigInt, true}},
                       {"c", SqlType{SqlTypeId::BigInt, true}},
                       {"d", SqlType{SqlTypeId::BigInt, true}}});

  auto r = Bind("SELECT a FROM nums WHERE a > b");
  auto cmp = SelectOf(*r)->GetSelectCondition();
  ASSERT_EQ(cmp->GetExpressionType(), ExpressionType::COMPARE_GREATER_THAN);
  EXPECT_EQ(TypeOf(cmp), SqlTypeId::Boolean);

  auto lhs = cmp->GetChild(0);
  auto rhs = cmp->GetChild(1);
  EXPECT_EQ(TypeOf(lhs), SqlTypeId::SmallInt);
  EXPECT_EQ(TypeOf(rhs), SqlTypeId::BigInt);
}

} // namespace
