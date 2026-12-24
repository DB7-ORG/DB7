// Binder tests for SELECT: columns, WHERE, joins, GROUP BY, ORDER BY and subqueries.
//
// Each case is one SQL statement and the expected outcome:
//   valid = true   -> must bind without error
//   valid = false  -> must fail, and the error message must contain `error`
//                     ("" accepts any error, e.g. when the parser rejects it)
//
// Expected outcomes follow Postgres. Cases marked GAP follow Postgres but may
// not be implemented yet, so they fail until you add them.

#include <gtest/gtest.h>

#include "binder/bind_node_visitor.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/database_catalog.hpp"
#include "catalog/entries/schema_catalog_entry.hpp"
#include "catalog/objects/column_list.hpp"
#include "catalog/objects/create_table_info.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/parse_result.hpp"
#include "parser/postgres_parser.hpp"
#include "parser/select_statement.hpp"
#include "storage/storage_manager.hpp"
#include "transaction/transaction_manager.hpp"

#include <filesystem>
#include <memory>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

using namespace db7;

namespace {

// =========================================================================
// CASES AND FIXTURE
// =========================================================================

struct SelectCase {
  const char *name;       // test name: letters, digits and underscores only
  const char *sql;        // one SELECT statement
  bool valid;             // expected to bind?
  const char *error = ""; // for invalid cases: substring of the error message
};

// Makes gtest print the SQL instead of raw bytes when a case fails.
void PrintTo(const SelectCase &c, std::ostream *os) { *os << c.sql; }

std::string CaseName(const ::testing::TestParamInfo<SelectCase> &info) { return info.param.name; }

constexpr const char *kDataDir = ".data_binder_select_test";

/**
 * Tables, created in the catalog directly (the binder only reads them):
 *
 *   users  (id INT, name TEXT, age INT, active BOOLEAN)
 *   orders (id INT, user_id INT, total INT, note TEXT)
 *
 * Both have a column called id, so an unqualified id is ambiguous in a join.
 */
class BinderSelectFixture : public ::testing::Test {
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

  const SqlType kInt{SqlTypeId::Integer};
  const SqlType kText{SqlTypeId::Varchar};
  const SqlType kBool{SqlTypeId::Boolean};

  void SetUp() override {
    std::filesystem::remove_all(kDataDir);
    storage_ = std::make_unique<storage::StorageManager>(kDataDir);
    timestamps_ = std::make_unique<transaction::TimestampManager>();
    pool_ = std::make_unique<shared::ObjectPool<shared::FixedBumpArena>>(10'000, 2000);
    txn_manager_ = std::make_unique<transaction::TransactionManager>(
        timestamps_.get(), &storage_->GetBufferPool(), &storage_->GetVersionManager(), pool_.get());
    txn_ = txn_manager_->BeginTransaction();

    catalog_ = std::make_unique<catalog::DatabaseCatalog>(*storage_, Identifier("binder_test_db"));
    ASSERT_EQ(catalog_->GetDefaultSchema().GetIdentifierName(), "main")
        << "the SQL in this file hardcodes the default schema name";

    auto created = catalog_->CreateSchema(*txn_, catalog_->GetDefaultSchema());
    if (created) {
      schema_ = &created->Cast<catalog::SchemaCatalogEntry>();
    } else { // the catalog may create its default schema itself
      auto existing = catalog_->GetSchema(*txn_, catalog_->GetDefaultSchema(),
                                          catalog::OnEntryNotFound::THROW_EXCEPTION);
      schema_ = &existing->Cast<catalog::SchemaCatalogEntry>();
    }

    accessor_ = std::make_unique<catalog::CatalogAccessor>(ManagedPointer(catalog_.get()), *txn_);

    CreateTable("users", {{"id", kInt}, {"name", kText}, {"age", kInt}, {"active", kBool}});
    CreateTable("orders", {{"id", kInt}, {"user_id", kInt}, {"total", kInt}, {"note", kText}});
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
    for (const auto &[col, type] : columns) { list.AddColumn({Identifier(col), type}); }

    catalog::CreateTableInfo info(*schema_, Identifier(name));
    info.columns = std::move(list);
    ASSERT_NE(catalog_->CreateTable(*txn_, info, *schema_), nullptr) << "creating " << name;
  }

  /// Parses and binds one statement. Throws whatever the parser or binder throws.
  std::unique_ptr<parser::ParseResult> Bind(const std::string &sql) {
    auto result = parser::PostgresParser::BuildParseTree(sql);
    std::vector<parser::ConstantValueExpression> *params = nullptr;
    std::vector<SqlType> *param_types = nullptr;
    binder::BindNodeVisitor binder(ManagedPointer(accessor_.get()));
    binder.BindNameToNode(ManagedPointer(result.get()), ManagedPointer(params),
                          ManagedPointer(param_types));
    return result;
  }

  /// The bound SELECT, for tests that look at the result. Valid as long as `result` lives.
  static ManagedPointer<parser::SelectStatement>
  GetSelect(const std::unique_ptr<parser::ParseResult> &result) {
    return result->GetStatement(0).CastManagedPointerTo<parser::SelectStatement>();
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

class BinderSelectTest : public BinderSelectFixture,
                         public ::testing::WithParamInterface<SelectCase> {};

TEST_P(BinderSelectTest, Binds) {
  const auto &c = GetParam();
  if (c.valid) {
    try {
      Bind(c.sql);
    } catch (const std::exception &e) {
      ADD_FAILURE() << "expected to bind, but got: " << e.what() << "\nsql: " << c.sql;
    }
  } else {
    ExpectBindError(c.sql, c.error);
  }
}

// -------------------------------------------------------------------------
// Columns and tables
// -------------------------------------------------------------------------

const SelectCase kBasicCases[] = {
    {"OneColumn", "SELECT id FROM users", true},
    {"SeveralColumns", "SELECT id, name, age FROM users", true},
    {"Star", "SELECT * FROM users", true},
    {"StarAndColumn", "SELECT *, id FROM users", true},
    {"TableStar", "SELECT u.* FROM users u", true},
    {"QualifiedColumn", "SELECT users.id FROM users", true},
    {"QualifiedTable", "SELECT id FROM main.users", true},
    {"DifferentCase", "SELECT ID FROM USERS", true},
    {"ColumnAlias", "SELECT id AS x FROM users", true},
    {"TableAlias", "SELECT u.id FROM users u", true},
    {"Arithmetic", "SELECT age + 1 FROM users", true},
    {"Distinct", "SELECT DISTINCT age FROM users", true},
    {"ConstantWithoutTable", "SELECT 1", true},
    {"NullWithoutTable", "SELECT NULL", true},

    {"MissingTable", "SELECT id FROM nope", false, "does not exist"},
    {"MissingColumn", "SELECT nope FROM users", false, "does not exist"},
    {"MissingQualifiedColumn", "SELECT u.nope FROM users u", false, "does not exist"},
    {"UnknownTableAlias", "SELECT x.id FROM users u", false, ""},
    {"TableNameHiddenByAlias", "SELECT users.id FROM users u", false, ""},
    {"ColumnWithoutTable", "SELECT id", false, "does not exist"},
    {"StarWithoutTable", "SELECT *", false, "SELECT * with no tables specified is not valid"},
    {"MissingFunction", "SELECT nope(id) FROM users", false, "does not exist"},
};
INSTANTIATE_TEST_SUITE_P(Basic, BinderSelectTest, ::testing::ValuesIn(kBasicCases), CaseName);

// -------------------------------------------------------------------------
// WHERE
// -------------------------------------------------------------------------

const SelectCase kWhereCases[] = {
    {"Comparison", "SELECT id FROM users WHERE age > 18", true},
    {"AndOrNot", "SELECT id FROM users WHERE age > 18 AND (id = 1 OR NOT age = 20)", true},
    {"IsNull", "SELECT id FROM users WHERE name IS NULL", true},
    {"BooleanColumn", "SELECT id FROM users WHERE active", true},
    {"Text", "SELECT id FROM users WHERE name = 'Ana'", true},
    {"InList", "SELECT id FROM users WHERE id IN (1, 2, 3)", true},
    {"Between", "SELECT id FROM users WHERE age BETWEEN 18 AND 30", true},
    {"UnselectedColumn", "SELECT id FROM users WHERE name = 'Ana'", true},

    {"MissingColumn", "SELECT id FROM users WHERE nope = 1", false, "does not exist"},
    // WHERE runs before SELECT, so it can't see a column alias
    {"SelectAlias", "SELECT id AS x FROM users WHERE x = 1", false, "does not exist"},
    {"IntIsNotACondition", "SELECT id FROM users WHERE age", false, ""},
    {"Aggregate", "SELECT id FROM users WHERE count(*) > 1", false, ""},
    {"TextComparedToInt", "SELECT id FROM users WHERE name = age", false, ""},
};
INSTANTIATE_TEST_SUITE_P(Where, BinderSelectTest, ::testing::ValuesIn(kWhereCases), CaseName);

// -------------------------------------------------------------------------
// Joins
// -------------------------------------------------------------------------

const SelectCase kJoinCases[] = {
    {"Inner", "SELECT u.name, o.total FROM users u JOIN orders o ON o.user_id = u.id", true},
    {"Left", "SELECT u.name, o.total FROM users u LEFT JOIN orders o ON o.user_id = u.id", true},
    {"Right", "SELECT u.name, o.total FROM users u RIGHT JOIN orders o ON o.user_id = u.id", true},
    {"Full", "SELECT u.name, o.total FROM users u FULL JOIN orders o ON o.user_id = u.id", true},
    {"CommaList", "SELECT u.name, o.total FROM users u, orders o WHERE o.user_id = u.id", true},
    {"ThreeTables",
     "SELECT a.name FROM users a JOIN orders o ON o.user_id = a.id JOIN users b ON b.id = o.id",
     true},
    {"SelfJoin", "SELECT a.name, b.name FROM users a JOIN users b ON a.id = b.id", true},
    {"UniqueNameNeedsNoTable", "SELECT name, total FROM users u JOIN orders o ON user_id = u.id",
     true},
    {"Cross", "SELECT u.name, o.total FROM users u CROSS JOIN orders o", true},

    {"AmbiguousColumn", "SELECT id FROM users u JOIN orders o ON o.user_id = u.id", false, ""},
    {"SameAliasTwice", "SELECT 1 FROM users x, orders x", false, ""},
    {"MissingColumnInOn", "SELECT 1 FROM users u JOIN orders o ON o.nope = u.id", false,
     "does not exist"},
    // ON only sees the two tables it joins, not a later one
    {"OnReadsLaterTable", "SELECT 1 FROM users u JOIN orders o ON o.user_id = x.id, users x", false,
     ""},
};
INSTANTIATE_TEST_SUITE_P(Joins, BinderSelectTest, ::testing::ValuesIn(kJoinCases), CaseName);

// -------------------------------------------------------------------------
// Aggregates, GROUP BY and HAVING
// -------------------------------------------------------------------------

const SelectCase kGroupByCases[] = {
    {"CountStar", "SELECT count(*) FROM users", true},
    {"SeveralAggregates", "SELECT count(*), max(age), min(age), sum(age), avg(age) FROM users",
     true},
    {"AggregateInExpression", "SELECT max(age) + 1 FROM users", true},
    {"CountDistinct", "SELECT count(DISTINCT age) FROM users", true},
    {"ConstantNextToAggregate", "SELECT 1, count(*) FROM users", true},
    {"GroupBy", "SELECT age, count(*) FROM users GROUP BY age", true},
    {"GroupByTwoColumns", "SELECT age, name, count(*) FROM users GROUP BY age, name", true},
    {"GroupByUnselectedColumn", "SELECT count(*) FROM users GROUP BY age", true},
    {"Having", "SELECT age FROM users GROUP BY age HAVING count(*) > 1", true},
    {"HavingWithoutGroupBy", "SELECT count(*) FROM users HAVING count(*) > 1", true},

    {"MissingColumnInGroupBy", "SELECT count(*) FROM users GROUP BY nope", false, "does not exist"},
    {"MissingColumnInHaving", "SELECT age FROM users GROUP BY age HAVING nope > 1", false,
     "does not exist"},
    // GAP: the binder doesn't check grouping yet
    {"UngroupedColumn", "SELECT name, count(*) FROM users", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedColumnWithGroupBy", "SELECT name, count(*) FROM users GROUP BY age", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedColumnInHaving", "SELECT count(*) FROM users HAVING age > 1", false,
     "must appear in the GROUP BY clause"},
    {"NestedAggregate", "SELECT sum(count(*)) FROM users", false, "cannot be nested"},
};
INSTANTIATE_TEST_SUITE_P(GroupBy, BinderSelectTest, ::testing::ValuesIn(kGroupByCases), CaseName);

// -------------------------------------------------------------------------
// ORDER BY, LIMIT and OFFSET
// -------------------------------------------------------------------------

const SelectCase kOrderByCases[] = {
    {"Column", "SELECT id, age FROM users ORDER BY age", true},
    {"Descending", "SELECT id FROM users ORDER BY id DESC", true},
    {"Alias", "SELECT id AS x FROM users ORDER BY x", true},
    {"Position", "SELECT id, age FROM users ORDER BY 2", true},
    {"UnselectedColumn", "SELECT id FROM users ORDER BY age", true},
    {"Aggregate", "SELECT age FROM users GROUP BY age ORDER BY count(*)", true},
    {"Limit", "SELECT id FROM users ORDER BY id LIMIT 5", true},
    {"LimitAndOffset", "SELECT id FROM users ORDER BY id LIMIT 5 OFFSET 2", true},
    {"OffsetOnly", "SELECT id FROM users ORDER BY id OFFSET 2", true},

    {"MissingColumn", "SELECT id FROM users ORDER BY nope", false, "does not exist"},
    {"PositionTooLarge", "SELECT id FROM users ORDER BY 2", false, "is not in select list"},
    {"PositionZero", "SELECT id FROM users ORDER BY 0", false, "is not in select list"},
    {"PositionNotAnInteger", "SELECT id FROM users ORDER BY 1.5", false,
     "non-integer constant in ORDER BY"},
};
INSTANTIATE_TEST_SUITE_P(OrderBy, BinderSelectTest, ::testing::ValuesIn(kOrderByCases), CaseName);

// -------------------------------------------------------------------------
// Subqueries in FROM
// -------------------------------------------------------------------------

const SelectCase kFromSubqueryCases[] = {
    {"Simple", "SELECT r.id FROM (SELECT id FROM users) r", true},
    {"Star", "SELECT * FROM (SELECT id, age FROM users) r", true},
    {"ColumnAlias", "SELECT r.x FROM (SELECT id AS x FROM users) r", true},
    {"Aggregate", "SELECT r.n FROM (SELECT count(*) AS n FROM users) r", true},
    {"Nested", "SELECT b.id FROM (SELECT a.id FROM (SELECT id FROM users) a) b", true},
    {"JoinedWithTable",
     "SELECT u.name, r.n FROM users u "
     "JOIN (SELECT user_id, count(*) AS n FROM orders GROUP BY user_id) r ON r.user_id = u.id",
     true},

    {"NoAlias", "SELECT nope FROM (SELECT id FROM users)", false, ""},
    {"ColumnNotInSubquery", "SELECT r.age FROM (SELECT id FROM users) r", false, ""},
    {"RenamedColumn", "SELECT r.id FROM (SELECT id AS x FROM users) r", false, ""},
    // GAP: only a LATERAL subquery may read the tables before it
    {"ReadsTableNextToIt",
     "SELECT 1 FROM users u, (SELECT total FROM orders o WHERE o.user_id = u.id) r", false, ""},
};
INSTANTIATE_TEST_SUITE_P(FromSubquery, BinderSelectTest, ::testing::ValuesIn(kFromSubqueryCases),
                         CaseName);

// -------------------------------------------------------------------------
// Subqueries in expressions
// -------------------------------------------------------------------------

const SelectCase kSubqueryCases[] = {
    {"Exists",
     "SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)", true},
    {"NotExists",
     "SELECT id FROM users u WHERE NOT EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)",
     true},
    {"ExistsWithSeveralColumns", "SELECT id FROM users WHERE EXISTS (SELECT id, total FROM orders)",
     true},
    {"In", "SELECT id FROM users WHERE id IN (SELECT user_id FROM orders)", true},
    {"NotIn", "SELECT id FROM users WHERE id NOT IN (SELECT user_id FROM orders)", true},
    {"Scalar", "SELECT id FROM users WHERE age > (SELECT max(total) FROM orders)", true},
    {"ScalarBothSides",
     "SELECT id FROM users WHERE (SELECT max(total) FROM orders) > (SELECT min(total) FROM orders)",
     true},
    {"ScalarInArithmetic", "SELECT id FROM users WHERE age > 2 * (SELECT max(total) FROM orders)",
     true},
    {"InSelectList", "SELECT id, (SELECT max(total) FROM orders) AS m FROM users", true},
    {"InHaving",
     "SELECT age FROM users GROUP BY age HAVING count(*) > (SELECT count(*) FROM orders)", true},
    {"TwoLevelsDeep",
     "SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE EXISTS "
     "(SELECT 1 FROM orders p WHERE p.user_id = u.id AND p.total > o.total))",
     true},
    // age isn't in orders, so it comes from users
    {"OuterColumnWithoutTable",
     "SELECT id FROM users WHERE EXISTS (SELECT 1 FROM orders WHERE total > age)", true},
    // both tables have an id: the inner one wins, so this isn't ambiguous
    {"InnerColumnHidesOuter",
     "SELECT id FROM users WHERE EXISTS (SELECT 1 FROM orders WHERE id = 1)", true},

    {"MissingInnerColumn", "SELECT id FROM users WHERE EXISTS (SELECT nope FROM orders)", false,
     "does not exist"},
    {"InnerTableUsedOutside",
     "SELECT o.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)", false,
     ""},
    // GAP: the binder doesn't check the number of columns yet
    {"ScalarWithTwoColumns", "SELECT id FROM users WHERE age > (SELECT id, total FROM orders)",
     false, "must return only one column"},
    {"InWithTwoColumns", "SELECT id FROM users WHERE id IN (SELECT id, total FROM orders)", false,
     "too many columns"},
};
INSTANTIATE_TEST_SUITE_P(Subqueries, BinderSelectTest, ::testing::ValuesIn(kSubqueryCases),
                         CaseName);

// -------------------------------------------------------------------------
// What the binder fills in
// -------------------------------------------------------------------------

TEST_F(BinderSelectFixture, StarBecomesOneColumnEach) {
  const auto result = Bind("SELECT * FROM users");
  const auto &columns = GetSelect(result)->GetSelectColumns();
  ASSERT_EQ(columns.size(), 4u);
  EXPECT_EQ(columns[0]->GetReturnValueType().GetTypeId(), SqlTypeId::Integer);
  EXPECT_EQ(columns[1]->GetReturnValueType().GetTypeId(), SqlTypeId::Varchar);
  EXPECT_EQ(columns[2]->GetReturnValueType().GetTypeId(), SqlTypeId::Integer);
  EXPECT_EQ(columns[3]->GetReturnValueType().GetTypeId(), SqlTypeId::Boolean);
}

TEST_F(BinderSelectFixture, StarOfAJoinHasTheColumnsOfBothTables) {
  const auto result = Bind("SELECT * FROM users u JOIN orders o ON o.user_id = u.id");
  EXPECT_EQ(GetSelect(result)->GetSelectColumns().size(), 8u);
}

// The transformer only looks for subqueries where this flag is set.
TEST_F(BinderSelectFixture, SubqueryFlagInWhere) {
  const auto with = Bind("SELECT id FROM users WHERE age > (SELECT max(total) FROM orders)");
  EXPECT_TRUE(GetSelect(with)->GetSelectCondition()->HasSubquery());

  const auto without = Bind("SELECT id FROM users WHERE age > 18");
  EXPECT_FALSE(GetSelect(without)->GetSelectCondition()->HasSubquery());
}

// GAP: needs DeriveSubqueryFlag() in Visit(GroupByDescription).
TEST_F(BinderSelectFixture, SubqueryFlagInHaving) {
  const auto result =
      Bind("SELECT count(*) FROM users HAVING count(*) > (SELECT count(*) FROM orders)");
  EXPECT_TRUE(GetSelect(result)->GetSelectGroupBy()->GetHaving()->HasSubquery());
}

// Every side needs its own flag, not just the first one that has a subquery.
TEST_F(BinderSelectFixture, SubqueryFlagOnBothSides) {
  const auto result = Bind("SELECT id FROM users WHERE "
                           "(SELECT max(total) FROM orders) > (SELECT min(total) FROM orders)");
  const auto condition = GetSelect(result)->GetSelectCondition();
  EXPECT_TRUE(condition->GetChild(0)->HasSubquery());
  EXPECT_TRUE(condition->GetChild(1)->HasSubquery());
}

} // namespace