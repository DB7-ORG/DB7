// Parser and binder tests for SELECT.
//
// Most cases are one SQL statement and the expected outcome:
//   valid = true   -> must bind without error
//   valid = false  -> must fail, and the error message must contain `error`
//                     ("" accepts any error, e.g. when the parser rejects it)
//
// Suites, and what a failure in them means:
//   Unsupported/   Postgres accepts these, db7 doesn't. They must give an error: accepting the
//                  query and ignoring part of it would return wrong results. When you implement
//                  a feature, move its case to one of the normal suites.
//   Db7Choices/    db7 differs from Postgres on purpose.
//   Gaps*/         Follows Postgres, but probably not implemented yet. Expected to fail for now.
//                  When one passes, move it to a normal suite.
//   Corpus/        2000 random queries with the answer from Postgres, from binder_corpus.inc.
//   *DeathTest     Runs each query in a child process, because these can hit an assert().
//   the rest       Follows Postgres and should pass.
//
// The run without the known gaps:  --gtest_filter=-Gaps*
//
// Not covered: whether a query returns the right rows. That needs the executor.

#include <gtest/gtest.h>

#include "binder/bind_node_visitor.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/database_catalog.hpp"
#include "catalog/entries/schema_catalog_entry.hpp"
#include "catalog/objects/column_list.hpp"
#include "catalog/objects/create_table_info.hpp"
#include "parser/expressions/case_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/parse_result.hpp"
#include "parser/postgres_parser.hpp"
#include "parser/select_statement.hpp"
#include "parser/table_ref.hpp"
#include "storage/storage_manager.hpp"
#include "transaction/transaction_manager.hpp"

#include <sys/prctl.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <memory>
#include <ostream>
#include <set>
#include <sstream>
#include <string>
#include <type_traits>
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

// A query (or expression) and a text description of what it should turn into.
struct TextCase {
  const char *name;
  const char *sql;
  const char *expected;
};

// Makes gtest print the SQL instead of raw bytes when a case fails.
void PrintTo(const SelectCase &c, std::ostream *os) { *os << c.sql; }
void PrintTo(const TextCase &c, std::ostream *os) { *os << c.sql; }

struct CaseNamer {
  template <typename T>
  std::string operator()(const ::testing::TestParamInfo<T> &info) const {
    return info.param.name;
  }
};
constexpr CaseNamer CaseName{};

constexpr const char *kDataDir = ".data_binder_select_test";

/**
 * Tables, created in the catalog directly (the binder only reads them):
 *
 *   users  (id INT, name TEXT, age INT, active BOOLEAN)
 *   orders (id INT, user_id INT, total INT, note TEXT)
 *
 * Both have a column called id, so an unqualified id is ambiguous in a join.
 *
 * The tables are created once per test suite, not once per test: that takes ~300 ms and there are
 * hundreds of tests.
 */
class BinderSelectFixture : public ::testing::Test {
public: // TEST_P needs SetUpTestSuite and TearDownTestSuite to be public
  static void SetUpTestSuite() {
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

    const SqlType kInt{SqlTypeId::Integer};
    const SqlType kText{SqlTypeId::Varchar};
    const SqlType kBool{SqlTypeId::Boolean};
    CreateTable("users", {{"id", kInt}, {"name", kText}, {"age", kInt}, {"active", kBool}});
    CreateTable("orders", {{"id", kInt}, {"user_id", kInt}, {"total", kInt}, {"note", kText}});
  }

  static void TearDownTestSuite() {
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

protected:
  void SetUp() override { ASSERT_TRUE(accessor_ != nullptr) << "SetUpTestSuite failed"; }

  // TearDownTestSuite destroys these in reverse order, so everything is destroyed before the
  // storage it uses.
  inline static std::unique_ptr<storage::StorageManager> storage_;
  inline static std::unique_ptr<transaction::TimestampManager> timestamps_;
  inline static std::unique_ptr<shared::ObjectPool<shared::FixedBumpArena>> pool_;
  inline static std::unique_ptr<transaction::TransactionManager> txn_manager_;
  inline static std::unique_ptr<transaction::TransactionContext> txn_;
  inline static std::unique_ptr<catalog::DatabaseCatalog> catalog_;
  inline static catalog::SchemaCatalogEntry *schema_ = nullptr;
  inline static std::unique_ptr<catalog::CatalogAccessor> accessor_;

  static void CreateTable(const std::string &name,
                          const std::vector<std::pair<std::string, SqlType>> &columns) {
    catalog::ColumnList list;
    for (const auto &[col, type] : columns) { list.AddColumn({Identifier(col), type}); }

    catalog::CreateTableInfo info(*schema_, Identifier(name));
    info.columns = std::move(list);
    ASSERT_NE(catalog_->CreateTable(*txn_, info, *schema_), nullptr) << "creating " << name;
  }

  /// Parses and binds one statement. Throws whatever the parser or binder throws.
  static std::unique_ptr<parser::ParseResult> Bind(const std::string &sql) {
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
  static void ExpectBindError(const std::string &sql, const std::string &needle) {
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
    {"ColumnAndStar", "SELECT id, * FROM users", true},
    {"StarTwice", "SELECT *, * FROM users", true},
    {"TableStar", "SELECT u.* FROM users u", true},
    {"TableStarWithoutAlias", "SELECT users.* FROM users", true},
    {"SameColumnTwice", "SELECT id, id FROM users", true},
    {"SameAliasForTwoColumns", "SELECT id AS x, age AS x FROM users", true},
    {"QualifiedColumn", "SELECT users.id FROM users", true},
    {"QualifiedTable", "SELECT id FROM main.users", true},
    {"QualifiedTableAndColumn", "SELECT users.id FROM main.users", true},
    {"DifferentCase", "SELECT ID FROM USERS", true},
    {"AliasInDifferentCase", "SELECT U.Id FROM users u", true},
    {"QuotedNames", "SELECT \"u\".\"id\" FROM \"users\" \"u\"", true},
    {"ColumnAlias", "SELECT id AS x FROM users", true},
    {"ColumnAliasWithoutAs", "SELECT id x FROM users", true},
    {"KeywordAsAlias", "SELECT id AS \"select\" FROM users", true},
    {"TableAlias", "SELECT u.id FROM users u", true},
    {"TableAliasWithAs", "SELECT u.id FROM users AS u", true},
    {"Arithmetic", "SELECT age + 1 FROM users", true},
    {"Distinct", "SELECT DISTINCT age FROM users", true},
    {"DistinctStar", "SELECT DISTINCT * FROM users", true},
    {"SelectAll", "SELECT ALL age FROM users", true},
    {"ConstantWithoutTable", "SELECT 1", true},
    {"NullWithoutTable", "SELECT NULL", true},
    {"ConstantWithTable", "SELECT 1 FROM users", true},
    {"WhereWithoutTable", "SELECT 1 WHERE 1 = 1", true},
    {"TableCommand", "TABLE users", true}, // short for SELECT * FROM users
    {"TrailingSemicolon", "SELECT id FROM users;", true},
    {"Comments", "SELECT /* a /* nested */ comment */ id -- another\nFROM users", true},
    {"OddWhitespace", "\n\tSELECT\n id\t,name\r\nFROM\tusers\n", true},

    {"MissingTable", "SELECT id FROM nope", false, "does not exist"},
    {"MissingSchema", "SELECT id FROM nope.users", false, ""},
    {"MissingColumn", "SELECT nope FROM users", false, "does not exist"},
    {"MissingSecondColumn", "SELECT id, nope FROM users", false, "does not exist"},
    {"MissingColumnInExpression", "SELECT 1 + (2 * nope) FROM users", false, "does not exist"},
    {"MissingQualifiedColumn", "SELECT u.nope FROM users u", false, "does not exist"},
    {"UnknownTableAlias", "SELECT x.id FROM users u", false, ""},
    {"UnknownTableStar", "SELECT x.* FROM users u", false, ""},
    {"TableNameHiddenByAlias", "SELECT users.id FROM users u", false, ""},
    {"TableStarHiddenByAlias", "SELECT users.* FROM users u", false, ""},
    {"ColumnWithoutTable", "SELECT id", false, "does not exist"},
    {"QualifiedColumnWithoutTable", "SELECT users.id", false, ""},
    {"StarWithoutTable", "SELECT *", false, "SELECT * with no tables specified is not valid"},
    {"TableStarWithoutTable", "SELECT users.*", false, ""},
    {"MissingFunction", "SELECT nope(id) FROM users", false, "does not exist"},
    {"MissingAggregateSchema", "SELECT nope.count(*) FROM users", false, "does not exist"},
    // an alias isn't visible to the other items of the same SELECT list
    {"AliasUsedInSameList", "SELECT id AS x, x + 1 FROM users", false, "does not exist"},
};
INSTANTIATE_TEST_SUITE_P(Basic, BinderSelectTest, ::testing::ValuesIn(kBasicCases), CaseName);

// Aliases that look like something else.
const SelectCase kAliasCases[] = {
    {"AliasEqualsItsColumn", "SELECT id.id FROM users id", true},
    {"AliasEqualsAnotherColumn", "SELECT name.id FROM users name", true},
    {"AliasEqualsOwnTable", "SELECT users.id FROM users AS users", true},
    // orders is really users here, and the other way around
    {"TablesSwapNames", "SELECT orders.name, users.total FROM users orders, orders users", true},
    {"TablesSwapNamesWrongColumn", "SELECT orders.total FROM users orders, orders users", false,
     "does not exist"},
    {"AliasEqualsOtherTable", "SELECT orders.name FROM users orders", true},
    {"AliasFreesTheTableName", "SELECT users.id, u.id FROM users u, users", true},
    {"ColumnAliasEqualsOtherColumn", "SELECT name AS id FROM users WHERE id = 1", true},
    {"ColumnAliasDoesNotChangeWhere", "SELECT id AS name FROM users WHERE name = 'Ana'", true},
    // WHERE sees the table's name column (text), not the alias (int)
    {"ColumnAliasDoesNotChangeWhereType", "SELECT id AS name FROM users WHERE name = age", false,
     ""},
    {"DerivedTableNamedLikeATable", "SELECT orders.x FROM (SELECT id AS x FROM users) orders",
     true},
    {"DerivedTableHidesARealTable", "SELECT orders.total FROM (SELECT id AS x FROM users) orders",
     false, ""},
};
INSTANTIATE_TEST_SUITE_P(Aliases, BinderSelectTest, ::testing::ValuesIn(kAliasCases), CaseName);

// -------------------------------------------------------------------------
// Constants and casts
// -------------------------------------------------------------------------

const SelectCase kConstantCases[] = {
    {"Negative", "SELECT -5", true},
    {"DoubleNegative", "SELECT - -5", true},
    {"IntMax", "SELECT 2147483647", true},
    {"IntMin", "SELECT -2147483648", true},
    {"JustAboveInt", "SELECT 2147483648", true},
    {"BigIntMax", "SELECT 9223372036854775807", true},
    {"BigIntMin", "SELECT -9223372036854775808", true},
    {"Decimal", "SELECT 1.5", true},
    {"DecimalWithoutLeadingDigit", "SELECT .5", true},
    {"DecimalWithoutTrailingDigit", "SELECT 5.", true},
    {"Exponent", "SELECT 1e3, 1.5e-3", true},
    {"Booleans", "SELECT TRUE, FALSE", true},
    {"EmptyString", "SELECT ''", true},
    {"StringWithQuote", "SELECT 'it''s'", true},
    {"EscapeString", "SELECT E'a\\nb'", true},
    {"DollarString", "SELECT $$it's$$", true},
    {"AdjacentStrings", "SELECT 'a'\n'b'", true},
    {"Unicode", "SELECT 'čćžšđ'", true},
    {"StringLooksLikeSql", "SELECT 'x; DROP TABLE users; --'", true},
    {"LongString", "SELECT 'aaaaaaaaaabbbbbbbbbbccccccccccddddddddddeeeeeeeeeeffffffffff'", true},

    {"CastColumn", "SELECT CAST(age AS bigint) FROM users", true},
    {"CastColonSyntax", "SELECT age::bigint FROM users", true},
    {"CastTwice", "SELECT age::bigint::int FROM users", true},
    {"CastStringConstant", "SELECT '5'::int", true},
    {"CastNegativeString", "SELECT '-5'::int", true},
    {"CastTextColumn", "SELECT name::int FROM users", true},
    {"CastIntToText", "SELECT age::text FROM users", true},
    {"CastNull", "SELECT NULL::int", true},
    {"CastDecimal", "SELECT 1::decimal(10, 2)", true},
    {"CastDecimalWithoutScale", "SELECT 1::decimal(10)", true},
    {"CastBoolean", "SELECT 'true'::boolean", true},
    {"CastExpression", "SELECT (age + 1)::bigint FROM users", true},
    {"CastSubquery", "SELECT (SELECT max(age) FROM users)::bigint", true},

    {"CastBadInteger", "SELECT 'abc'::int", false, ""},
    {"CastEmptyStringToInteger", "SELECT ''::int", false, ""},
    {"CastDecimalStringToInteger", "SELECT '5.5'::int", false, ""},
    {"CastTrailingGarbage", "SELECT '5x'::int", false, ""},
    {"CastTooLargeForInteger", "SELECT '99999999999'::int", false, ""},
    {"CastBadBoolean", "SELECT 'banana'::boolean", false, ""},
    {"CastUnknownType", "SELECT 1::nope", false, ""},
    {"CastMissingColumn", "SELECT nope::int FROM users", false, "does not exist"},
    {"CastDecimalPrecisionZero", "SELECT 1::decimal(0)", false, "precision"},
    {"CastDecimalPrecisionNegative", "SELECT 1::decimal(-1)", false, "precision"},
    // constants are converted while binding, so a value that doesn't fit is an error here already
    {"CastToSmallInt", "SELECT 300::smallint", true},
    {"CastToSmallIntTooLarge", "SELECT 70000::smallint", false, "out of range"},
    {"CastQuotedToSmallInt", "SELECT '300'::smallint", true},
    {"CastQuotedToSmallIntTooLarge", "SELECT '70000'::smallint", false, ""},
    {"CastToIntTooLarge", "SELECT 99999999999::int", false, "out of range"},
    {"CastToDouble", "SELECT 5::double precision", true},
    {"CastQuotedToDouble", "SELECT '1.5'::double precision", true},
    {"CastQuotedToDecimal", "SELECT '12.34'::decimal(4, 2)", true},
    // DECIMAL(4, 2) goes up to 99.99
    {"CastToDecimalLargest", "SELECT 99::decimal(4, 2)", true},
    {"CastToDecimalTooLarge", "SELECT 100::decimal(4, 2)", false, "out of range"},
    {"CastToDecimalTooSmall", "SELECT (-100)::decimal(4, 2)", false, "out of range"},
};
INSTANTIATE_TEST_SUITE_P(Constants, BinderSelectTest, ::testing::ValuesIn(kConstantCases),
                         CaseName);

// -------------------------------------------------------------------------
// WHERE
// -------------------------------------------------------------------------

const SelectCase kWhereCases[] = {
    {"Comparison", "SELECT id FROM users WHERE age > 18", true},
    {"ConstantOnTheLeft", "SELECT id FROM users WHERE 18 < age", true},
    {"NotEqualBothSpellings", "SELECT id FROM users WHERE age <> 1 AND age != 2", true},
    {"ColumnWithItself", "SELECT id FROM users WHERE age = age", true},
    {"AndOrNot", "SELECT id FROM users WHERE age > 18 AND (id = 1 OR NOT age = 20)", true},
    {"IsNull", "SELECT id FROM users WHERE name IS NULL", true},
    {"IsNotNull", "SELECT id FROM users WHERE name IS NOT NULL", true},
    {"ComparisonIsNull", "SELECT id FROM users WHERE (age > 5) IS NULL", true},
    {"BooleanColumn", "SELECT id FROM users WHERE active", true},
    {"NotBooleanColumn", "SELECT id FROM users WHERE NOT active", true},
    {"BooleanConstant", "SELECT id FROM users WHERE TRUE", true},
    {"NullCondition", "SELECT id FROM users WHERE NULL", true},
    {"NullInAnd", "SELECT id FROM users WHERE active AND NULL", true},
    {"CompareBooleans", "SELECT id FROM users WHERE active = (age > 5)", true},
    {"CompareTwoComparisons", "SELECT id FROM users WHERE (age > 5) = (id > 5)", true},
    {"Text", "SELECT id FROM users WHERE name = 'Ana'", true},
    {"TextOrdering", "SELECT id FROM users WHERE name < 'M'", true},
    {"EqualsNull", "SELECT id FROM users WHERE id = NULL", true},
    {"NullEqualsNull", "SELECT id FROM users WHERE NULL = NULL", true},
    {"UnselectedColumn", "SELECT id FROM users WHERE name = 'Ana'", true},
    {"IntWithDecimal", "SELECT id FROM users WHERE age > 17.5", true},
    {"IntWithBigInt", "SELECT id FROM users WHERE age < 99999999999", true},

    // a quoted constant takes the type of the other side
    {"IntWithQuotedInt", "SELECT id FROM users WHERE age = '18'", true},
    {"QuotedIntOnTheLeft", "SELECT id FROM users WHERE '18' = age", true},
    {"BooleanWithQuotedBoolean", "SELECT id FROM users WHERE active = 'true'", true},
    {"IntWithQuotedText", "SELECT id FROM users WHERE age = 'abc'", false, ""},
    {"BooleanWithQuotedText", "SELECT id FROM users WHERE active = 'banana'", false, ""},

    {"InList", "SELECT id FROM users WHERE id IN (1, 2, 3)", true},
    {"InListOfOne", "SELECT id FROM users WHERE id IN (1)", true},
    {"NotInList", "SELECT id FROM users WHERE id NOT IN (1, 2)", true},
    {"InListWithNull", "SELECT id FROM users WHERE id IN (1, NULL)", true},
    {"InListWithNullFirst", "SELECT id FROM users WHERE id IN (NULL, 1)", true},
    {"InListOfColumns", "SELECT id FROM users WHERE 5 IN (id, age)", true},
    {"InListOfExpressions", "SELECT id FROM users WHERE id IN (age, age + 1, 2 * 3)", true},
    {"InListMixedNumbers", "SELECT id FROM users WHERE id IN (1, 2.5, 99999999999)", true},
    {"InListText", "SELECT id FROM users WHERE name IN ('Ana', 'Marko')", true},
    {"InListLastItemWrongType", "SELECT id FROM users WHERE id IN (1, 2, 'x')", false, ""},
    {"InListTextWithInts", "SELECT id FROM users WHERE name IN (1, 2)", false, ""},
    {"InListColumnOfWrongType", "SELECT id FROM users WHERE id IN (1, name)", false, ""},
    {"InListMissingColumn", "SELECT id FROM users WHERE id IN (1, nope)", false, "does not exist"},

    {"Between", "SELECT id FROM users WHERE age BETWEEN 18 AND 30", true},
    {"NotBetween", "SELECT id FROM users WHERE age NOT BETWEEN 18 AND 30", true},
    {"BetweenThenAnd", "SELECT id FROM users WHERE age BETWEEN 18 AND 30 AND active", true},
    {"BetweenColumns", "SELECT id FROM users WHERE 5 BETWEEN id AND age", true},
    {"BetweenExpression", "SELECT id FROM users WHERE age + 1 BETWEEN 1 AND id * 2", true},
    {"BetweenQuotedInts", "SELECT id FROM users WHERE age BETWEEN '1' AND '5'", true},
    {"BetweenText", "SELECT id FROM users WHERE name BETWEEN 'A' AND 'M'", true},
    {"BetweenLowerWrongType", "SELECT id FROM users WHERE age BETWEEN 'x' AND 5", false, ""},
    {"BetweenUpperWrongType", "SELECT id FROM users WHERE age BETWEEN 1 AND 'x'", false, ""},
    {"BetweenTextAndInts", "SELECT id FROM users WHERE name BETWEEN 1 AND 2", false, ""},

    {"Like", "SELECT id FROM users WHERE name LIKE 'A%'", true},
    {"NotLike", "SELECT id FROM users WHERE name NOT LIKE '%a'", true},
    {"LikeColumn", "SELECT id FROM users WHERE name LIKE name", true},
    {"LikeNull", "SELECT id FROM users WHERE name LIKE NULL", true},
    {"IntLike", "SELECT id FROM users WHERE age LIKE '1%'", false, ""},
    {"IntLikeNumber", "SELECT id FROM users WHERE age LIKE '1'", false, ""},
    {"IntLikeInt", "SELECT id FROM users WHERE age LIKE 5", false, ""},
    {"BooleanLike", "SELECT id FROM users WHERE active LIKE active", false, ""},
    {"BooleanNotLikeNull", "SELECT id FROM users WHERE active NOT LIKE NULL", false, ""},
    {"NullLikeNull", "SELECT id FROM users WHERE NULL LIKE NULL", true},

    {"IsDistinctFrom", "SELECT id FROM users WHERE age IS DISTINCT FROM id", true},
    {"IsDistinctFromNull", "SELECT id FROM users WHERE age IS DISTINCT FROM NULL", true},
    {"IsNotDistinctFrom", "SELECT id FROM users WHERE age IS NOT DISTINCT FROM id", true},
    {"IsDistinctFromWrongType", "SELECT id FROM users WHERE age IS DISTINCT FROM name", false, ""},

    {"MissingColumn", "SELECT id FROM users WHERE nope = 1", false, "does not exist"},
    {"MissingColumnDeep", "SELECT id FROM users WHERE id = 1 OR (id = 2 AND NOT (nope IS NULL))",
     false, "does not exist"},
    // WHERE runs before SELECT, so it can't see a column alias
    {"SelectAlias", "SELECT id AS x FROM users WHERE x = 1", false, "does not exist"},
    {"IntIsNotACondition", "SELECT id FROM users WHERE age", false, ""},
    {"IntConstantIsNotACondition", "SELECT id FROM users WHERE 1", false, ""},
    {"TextIsNotACondition", "SELECT id FROM users WHERE name", false, ""},
    {"ArithmeticIsNotACondition", "SELECT id FROM users WHERE age + 1", false, ""},
    {"IntInAnd", "SELECT id FROM users WHERE active AND age", false, ""},
    {"TextInOr", "SELECT id FROM users WHERE name OR active", false, ""},
    {"Aggregate", "SELECT id FROM users WHERE count(*) > 1", false, ""},
    {"AggregateDeep", "SELECT id FROM users WHERE active OR (id = 1 AND age + max(age) > 5)", false,
     ""},
    {"AggregateWithGroupBy", "SELECT age FROM users WHERE count(*) > 1 GROUP BY age", false, ""},
    {"TextComparedToInt", "SELECT id FROM users WHERE name = age", false, ""},
    {"TextComparedToIntConstant", "SELECT id FROM users WHERE name = 5", false, ""},
    {"BooleanComparedToInt", "SELECT id FROM users WHERE active = 1", false, ""},
    {"ComparisonComparedToInt", "SELECT id FROM users WHERE (age > 5) > 5", false, ""},
    {"TextCastFixesTheType", "SELECT id FROM users WHERE name = age::text", true},
    {"InListQuotedInts", "SELECT id FROM users WHERE id IN ('1', '2')", true},
    {"CaseTypeUsedOutside",
     "SELECT id FROM users WHERE CASE WHEN active THEN name ELSE 'x' END = age", false, ""},
    {"DecimalsWithDifferentScale", "SELECT id FROM users WHERE 1::decimal(4, 2) = 1::decimal(6, 4)",
     true},
    {"IntColumnWithDecimal", "SELECT id FROM users WHERE age = 5::decimal(4, 2)", true},
};
INSTANTIATE_TEST_SUITE_P(Where, BinderSelectTest, ::testing::ValuesIn(kWhereCases), CaseName);

// -------------------------------------------------------------------------
// Operators, COALESCE, NULLIF and CASE
// -------------------------------------------------------------------------

const SelectCase kExpressionCases[] = {
    {"AllArithmetic", "SELECT age + 1, age - 1, age * 2, age / 2, age % 2 FROM users", true},
    {"IntAndDecimal", "SELECT age + 1.5 FROM users", true},
    {"IntAndNull", "SELECT age + NULL FROM users", true},
    {"NullAndInt", "SELECT NULL + age FROM users", true},
    {"UnaryMinus", "SELECT -age, -(age + 1), - -age FROM users", true},
    {"UnaryPlus", "SELECT +age FROM users", true},
    {"DivideByZeroStillBinds", "SELECT age / 0 FROM users", true},
    {"NestedParentheses", "SELECT ((((age)))) + ((1)) FROM users", true},
    {"QualifiedOperator", "SELECT age OPERATOR(pg_catalog.+) 1 FROM users", true},
    {"BooleanResult", "SELECT age > 18, active AND age = 1, NOT active FROM users", true},
    {"IntPlusQuotedText", "SELECT age + 'x' FROM users", false, ""},
    {"IntPlusText", "SELECT age + name FROM users", false, ""},

    {"Coalesce", "SELECT COALESCE(name, 'none') FROM users", true},
    {"CoalesceMany", "SELECT COALESCE(NULL, age, id, 0) FROM users", true},
    {"CoalesceOne", "SELECT COALESCE(age) FROM users", true},
    {"CoalesceAllNull", "SELECT COALESCE(NULL, NULL)", true},
    {"CoalesceIntAndDecimal", "SELECT COALESCE(age, 1.5) FROM users", true},
    {"CoalesceNested", "SELECT COALESCE(COALESCE(age, id), 0) + 1 FROM users", true},
    {"CoalesceWrongType", "SELECT COALESCE(name, 5) FROM users", false, ""},
    {"CoalesceLastWrongType", "SELECT COALESCE(age, id, name) FROM users", false, ""},

    {"NullIf", "SELECT NULLIF(age, 0) FROM users", true},
    {"NullIfText", "SELECT NULLIF(name, '') FROM users", true},
    {"NullIfInArithmetic", "SELECT 10 / NULLIF(age, 0) FROM users", true},
    {"NullIfWrongType", "SELECT NULLIF(name, 1) FROM users", false, ""},

    {"Case", "SELECT CASE WHEN age > 18 THEN 'adult' ELSE 'child' END FROM users", true},
    {"CaseWithoutElse", "SELECT CASE WHEN active THEN age END FROM users", true},
    {"CaseWithSeveralBranches",
     "SELECT CASE WHEN age < 1 THEN 1 WHEN age < 2 THEN 2 ELSE 3 END FROM users", true},
    {"CaseWithValue", "SELECT CASE age WHEN 1 THEN 'a' WHEN 2 THEN 'b' ELSE 'c' END FROM users",
     true},
    {"CaseThenNull", "SELECT CASE WHEN active THEN NULL ELSE 1 END FROM users", true},
    {"CaseWhenNull", "SELECT CASE WHEN NULL THEN 1 END", true},
    {"CaseNested",
     "SELECT CASE WHEN active THEN CASE WHEN age > 1 THEN 1 ELSE 2 END ELSE 3 END FROM users",
     true},
    {"CaseAsCondition", "SELECT id FROM users WHERE CASE WHEN active THEN TRUE ELSE FALSE END",
     true},
    {"CaseCompared", "SELECT id FROM users WHERE CASE WHEN active THEN 1 ELSE 2 END = 1", true},
    {"CaseMissingColumnInWhen", "SELECT CASE WHEN nope THEN 1 END FROM users", false,
     "does not exist"},
    {"CaseMissingColumnInThen", "SELECT CASE WHEN active THEN nope END FROM users", false,
     "does not exist"},
    {"CaseMissingColumnInElse", "SELECT CASE WHEN active THEN 1 ELSE nope END FROM users", false,
     "does not exist"},
    {"CaseMissingValueColumn", "SELECT CASE nope WHEN 1 THEN 1 END FROM users", false,
     "does not exist"},
    {"CaseValueWrongType", "SELECT CASE age WHEN 'x' THEN 1 END FROM users", false, ""},
    {"CaseSecondValueWrongType", "SELECT CASE name WHEN 'a' THEN 1 WHEN 2 THEN 2 END FROM users",
     false, ""},
    {"NotInt", "SELECT NOT age FROM users", false, ""},
    {"CaseWhenInt", "SELECT CASE WHEN age THEN 1 END FROM users", false, ""},
    {"ArithmeticInAnd", "SELECT id FROM users WHERE active AND age + 1", false, ""},
    {"IntPlusQuotedInt", "SELECT age + '1' FROM users", true},
    {"CoalesceQuotedInt", "SELECT COALESCE(age, '0') FROM users", true},
    {"NullIfQuotedInt", "SELECT NULLIF(age, '0') FROM users", true},
    {"CaseThenAndElseTypes", "SELECT CASE WHEN active THEN age ELSE name END FROM users", false,
     ""},
    {"CaseTwoThenTypes", "SELECT CASE WHEN active THEN 1 WHEN age > 1 THEN 'x' END FROM users",
     false, ""},
    // only NULLs: text, like SELECT NULL
    {"CoalesceOfNullsIsNotInt", "SELECT COALESCE(NULL, NULL) = 5", false, ""},
    {"CaseOfNullsIsNotInt", "SELECT CASE WHEN active THEN NULL END + 1 FROM users", false, ""},
    {"ConcatNulls", "SELECT NULL || NULL", true},
    {"NullIfOfNullsIsText", "SELECT NULLIF(NULL, NULL) || 'x'", true},
};
INSTANTIATE_TEST_SUITE_P(Expressions, BinderSelectTest, ::testing::ValuesIn(kExpressionCases),
                         CaseName);

// -------------------------------------------------------------------------
// Joins
// -------------------------------------------------------------------------

const SelectCase kJoinCases[] = {
    {"Inner", "SELECT u.name, o.total FROM users u JOIN orders o ON o.user_id = u.id", true},
    {"InnerKeyword", "SELECT 1 FROM users u INNER JOIN orders o ON o.user_id = u.id", true},
    {"Left", "SELECT u.name, o.total FROM users u LEFT JOIN orders o ON o.user_id = u.id", true},
    {"LeftOuter", "SELECT 1 FROM users u LEFT OUTER JOIN orders o ON o.user_id = u.id", true},
    {"Right", "SELECT u.name, o.total FROM users u RIGHT JOIN orders o ON o.user_id = u.id", true},
    {"Full", "SELECT u.name, o.total FROM users u FULL JOIN orders o ON o.user_id = u.id", true},
    {"CommaList", "SELECT u.name, o.total FROM users u, orders o WHERE o.user_id = u.id", true},
    {"ThreeTables",
     "SELECT a.name FROM users a JOIN orders o ON o.user_id = a.id JOIN users b ON b.id = o.id",
     true},
    {"FiveTables",
     "SELECT a.id, e.id FROM users a JOIN users b ON a.id = b.id JOIN users c ON b.id = c.id "
     "LEFT JOIN orders d ON d.user_id = c.id JOIN orders e ON e.id = d.id",
     true},
    {"SelfJoin", "SELECT a.name, b.name FROM users a JOIN users b ON a.id = b.id", true},
    {"SelfJoinOneAlias", "SELECT users.id, b.id FROM users JOIN users b ON users.id = b.id", true},
    {"UniqueNameNeedsNoTable", "SELECT name, total FROM users u JOIN orders o ON user_id = u.id",
     true},
    {"Cross", "SELECT u.name, o.total FROM users u CROSS JOIN orders o", true},
    {"CrossThenInner",
     "SELECT 1 FROM users u CROSS JOIN orders o JOIN users b ON b.id = o.user_id AND b.id = u.id",
     true},
    {"CommaAndJoin", "SELECT 1 FROM users a, users u JOIN orders o ON o.user_id = u.id", true},
    {"JoinInParentheses",
     "SELECT u.id FROM users u JOIN (orders o JOIN users b ON b.id = o.user_id) ON o.id = u.id",
     true},
    {"OnConstant", "SELECT 1 FROM users u JOIN orders o ON TRUE", true},
    {"OnNull", "SELECT 1 FROM users u JOIN orders o ON NULL", true},
    {"OnSeveralConditions",
     "SELECT 1 FROM users u JOIN orders o ON o.user_id = u.id AND (o.total > 5 OR u.active)", true},
    {"OnOneTableOnly", "SELECT 1 FROM users u LEFT JOIN orders o ON u.active", true},
    {"OnSubquery",
     "SELECT 1 FROM users u JOIN orders o ON o.total = (SELECT max(total) FROM orders)", true},
    {"OnCorrelatedSubquery",
     "SELECT 1 FROM users u JOIN orders o "
     "ON EXISTS (SELECT 1 FROM orders p WHERE p.user_id = u.id AND p.id = o.id)",
     true},
    {"OnInSubquery", "SELECT 1 FROM users u JOIN orders o ON u.id IN (SELECT user_id FROM orders)",
     true},
    {"StarOfOneSide", "SELECT o.* FROM users u JOIN orders o ON o.user_id = u.id", true},
    {"AmbiguousColumnIsFineInStar", "SELECT * FROM users u JOIN orders o ON o.user_id = u.id",
     true},

    {"AmbiguousColumn", "SELECT id FROM users u JOIN orders o ON o.user_id = u.id", false, ""},
    {"AmbiguousInWhere", "SELECT 1 FROM users u, orders o WHERE id = 1", false, ""},
    {"AmbiguousInOn", "SELECT 1 FROM users u JOIN orders o ON user_id = id", false, ""},
    {"AmbiguousInGroupBy", "SELECT count(*) FROM users u, orders o GROUP BY id", false, ""},
    {"AmbiguousInHaving", "SELECT count(*) FROM users u, orders o HAVING max(id) > 1", false, ""},
    {"AmbiguousInOrderBy", "SELECT u.name FROM users u, orders o ORDER BY id", false, ""},
    {"AmbiguousInAggregate", "SELECT max(id) FROM users u, orders o", false, ""},
    {"AmbiguousInCase", "SELECT CASE WHEN id = 1 THEN 1 END FROM users, orders", false, ""},
    {"AmbiguousInSelfJoin", "SELECT name FROM users a JOIN users b ON a.id = b.id", false, ""},
    {"SameAliasTwice", "SELECT 1 FROM users x, orders x", false, ""},
    {"SameTableTwice", "SELECT 1 FROM users, users", false, ""},
    {"SameTableTwiceInJoin", "SELECT 1 FROM users JOIN users ON TRUE", false, ""},
    {"SameAliasFarApart",
     "SELECT 1 FROM users x JOIN orders o ON o.user_id = x.id JOIN users x ON TRUE", false, ""},
    {"AliasEqualsOtherTableName", "SELECT 1 FROM users orders, orders", false, ""},
    {"MissingColumnInOn", "SELECT 1 FROM users u JOIN orders o ON o.nope = u.id", false,
     "does not exist"},
    {"MissingRightTable", "SELECT 1 FROM users u JOIN nope n ON n.id = u.id", false,
     "does not exist"},
    {"MissingLeftTable", "SELECT 1 FROM nope n JOIN users u ON n.id = u.id", false,
     "does not exist"},
    {"MissingTableInList", "SELECT 1 FROM users, orders, nope", false, "does not exist"},
    {"OnWrongType", "SELECT 1 FROM users u JOIN orders o ON o.note = u.id", false, ""},
    // ON only sees the two tables it joins, not a later one
    {"OnReadsLaterTable", "SELECT 1 FROM users u JOIN orders o ON o.user_id = x.id, users x", false,
     ""},
    {"OnReadsLaterJoin",
     "SELECT 1 FROM users u JOIN orders o ON o.user_id = x.id JOIN users x ON TRUE", false, ""},
    {"OnInt", "SELECT 1 FROM users u JOIN orders o ON o.id", false, ""},
};
INSTANTIATE_TEST_SUITE_P(Joins, BinderSelectTest, ::testing::ValuesIn(kJoinCases), CaseName);

// -------------------------------------------------------------------------
// Aggregates, GROUP BY and HAVING
// -------------------------------------------------------------------------

const SelectCase kGroupByCases[] = {
    {"KeyExpressionWithAlias", "SELECT age + 1 AS x FROM users GROUP BY age + 1", true},
    {"KeyWithAliasInOrderBy", "SELECT age AS x FROM users GROUP BY age ORDER BY x", true},
    {"CountStar", "SELECT count(*) FROM users", true},
    {"CountUppercase", "SELECT COUNT(*) FROM users", true},
    {"CountQualified", "SELECT pg_catalog.count(*) FROM users", true},
    {"CountConstant", "SELECT count(1), count(NULL) FROM users", true},
    {"CountText", "SELECT count(name), count(active) FROM users", true},
    {"CountWithoutTable", "SELECT count(*)", true},
    {"SeveralAggregates", "SELECT count(*), max(age), min(age), sum(age), avg(age) FROM users",
     true},
    {"MaxOfText", "SELECT max(name), min(name) FROM users", true},
    {"AggregateInExpression", "SELECT max(age) + 1 FROM users", true},
    {"AggregateOfExpression", "SELECT sum(age * 2 + id) FROM users", true},
    {"AggregateOfCase", "SELECT sum(CASE WHEN active THEN 1 ELSE 0 END) FROM users", true},
    {"AggregateInCase", "SELECT CASE WHEN count(*) > 0 THEN sum(age) ELSE 0 END FROM users", true},
    {"AggregateInCoalesce", "SELECT COALESCE(sum(age), 0) FROM users", true},
    {"TwoAggregatesInExpression", "SELECT sum(age) / count(*) FROM users", true},
    {"CountDistinct", "SELECT count(DISTINCT age) FROM users", true},
    {"DistinctOfAggregate", "SELECT DISTINCT count(*) FROM users GROUP BY age", true},
    {"ConstantNextToAggregate", "SELECT 1, count(*) FROM users", true},
    {"GroupBy", "SELECT age, count(*) FROM users GROUP BY age", true},
    {"GroupByTwoColumns", "SELECT age, name, count(*) FROM users GROUP BY age, name", true},
    {"GroupBySameColumnTwice", "SELECT age FROM users GROUP BY age, age", true},
    {"GroupByUnselectedColumn", "SELECT count(*) FROM users GROUP BY age", true},
    {"GroupByWithoutAggregate", "SELECT age FROM users GROUP BY age", true},
    {"GroupByEverythingThenStar", "SELECT * FROM users GROUP BY id, name, age, active", true},
    {"KeyInsideAggregate", "SELECT age, sum(age) FROM users GROUP BY age", true},
    {"KeyInExpression", "SELECT age * 2 + count(*) FROM users GROUP BY age", true},
    {"KeyInCase", "SELECT CASE WHEN age > 1 THEN 'a' ELSE 'b' END FROM users GROUP BY age", true},

    // the same column written in different ways is the same key
    {"KeyQualifiedInSelect", "SELECT users.age FROM users GROUP BY age", true},
    {"KeyQualifiedInGroupBy", "SELECT age FROM users GROUP BY users.age", true},
    {"KeyInDifferentCase", "SELECT AGE FROM users GROUP BY age", true},
    {"KeyWithAlias", "SELECT age AS x FROM users GROUP BY age", true},

    {"GroupByExpression", "SELECT age + 1 FROM users GROUP BY age + 1", true},
    {"GroupByExpressionInsideLargerOne", "SELECT (age + 1) * 2 FROM users GROUP BY age + 1", true},
    {"GroupByCase",
     "SELECT CASE WHEN age > 1 THEN 1 ELSE 2 END FROM users "
     "GROUP BY CASE WHEN age > 1 THEN 1 ELSE 2 END",
     true},
    {"GroupByCast", "SELECT age::bigint FROM users GROUP BY age::bigint", true},
    {"GroupByConstantExpression", "SELECT count(*) FROM users GROUP BY 1 + 1", true},

    {"Having", "SELECT age FROM users GROUP BY age HAVING count(*) > 1", true},
    {"HavingKey", "SELECT age FROM users GROUP BY age HAVING age > 1", true},
    {"HavingUnselectedAggregate", "SELECT age FROM users GROUP BY age HAVING max(name) = 'x'",
     true},
    {"HavingWithoutGroupBy", "SELECT count(*) FROM users HAVING count(*) > 1", true},
    {"HavingWithoutAggregate", "SELECT 1 FROM users HAVING TRUE", true},
    {"WhereAndHaving",
     "SELECT age, count(*) FROM users WHERE active GROUP BY age HAVING count(*) > 1 AND age > 5",
     true},
    {"GroupByInJoin",
     "SELECT u.name, sum(o.total) FROM users u JOIN orders o ON o.user_id = u.id GROUP BY u.name",
     true},

    {"MissingColumnInGroupBy", "SELECT count(*) FROM users GROUP BY nope", false, "does not exist"},
    {"MissingColumnInHaving", "SELECT age FROM users GROUP BY age HAVING nope > 1", false,
     "does not exist"},
    {"MissingColumnInAggregate", "SELECT max(nope) FROM users", false, "does not exist"},
    // HAVING runs before SELECT too
    {"SelectAliasInHaving", "SELECT count(*) AS n FROM users HAVING n > 1", false,
     "does not exist"},

    {"UngroupedColumn", "SELECT name, count(*) FROM users", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedColumnAfterAggregate", "SELECT count(*), name FROM users", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedColumnWithGroupBy", "SELECT name, count(*) FROM users GROUP BY age", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedColumnInHaving", "SELECT count(*) FROM users HAVING age > 1", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedBecauseOfHaving", "SELECT age FROM users HAVING count(*) > 1", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedBecauseOfHavingTrue", "SELECT age FROM users HAVING TRUE", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedBecauseOfOrderBy", "SELECT age FROM users ORDER BY count(*)", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedInOrderBy", "SELECT age FROM users GROUP BY age ORDER BY id", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedInOrderByOfAggregate", "SELECT count(*) FROM users ORDER BY age", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedStar", "SELECT *, count(*) FROM users", false, "must appear in the GROUP BY clause"},
    {"UngroupedStarWithGroupBy", "SELECT * FROM users GROUP BY id", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedInExpressionWithAggregate", "SELECT age + count(*) FROM users", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedNextToKeyInExpression", "SELECT age + id FROM users GROUP BY age", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedInCaseWhen", "SELECT CASE WHEN id > 1 THEN count(*) END FROM users", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedInCaseThen", "SELECT CASE WHEN count(*) > 1 THEN id END FROM users", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedInCaseElse", "SELECT CASE WHEN count(*) > 1 THEN 1 ELSE id END FROM users", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedInCast", "SELECT id::bigint, count(*) FROM users", false,
     "must appear in the GROUP BY clause"},
    {"UngroupedInInList", "SELECT count(*) FROM users HAVING 1 IN (2, age)", false,
     "must appear in the GROUP BY clause"},
    // grouping by an expression doesn't group its column
    {"PartOfAKey", "SELECT age FROM users GROUP BY age + 1", false,
     "must appear in the GROUP BY clause"},
    {"KeyWithSwappedOperands", "SELECT 1 + age FROM users GROUP BY age + 1", false,
     "must appear in the GROUP BY clause"},
    {"KeyWithOtherConstant", "SELECT age + 2 FROM users GROUP BY age + 1", false,
     "must appear in the GROUP BY clause"},
    {"SameColumnNameOfAnotherTable",
     "SELECT o.id FROM users u JOIN orders o ON o.user_id = u.id GROUP BY u.id", false,
     "must appear in the GROUP BY clause"},
    {"SameColumnOfAnotherAlias",
     "SELECT b.age FROM users a JOIN users b ON a.id = b.id GROUP BY a.age", false,
     "must appear in the GROUP BY clause"},

    {"NestedAggregate", "SELECT sum(count(*)) FROM users", false, "cannot be nested"},
    {"NestedAggregateDeep", "SELECT sum(1 + 2 * max(age)) FROM users", false, "cannot be nested"},
    {"NestedAggregateInCase", "SELECT sum(CASE WHEN active THEN max(age) END) FROM users", false,
     "cannot be nested"},
    {"NestedAggregateInHaving", "SELECT 1 FROM users HAVING max(min(age)) > 1", false,
     "cannot be nested"},
    {"NestedAggregateInOrderBy", "SELECT age FROM users GROUP BY age ORDER BY sum(max(id))", false,
     "cannot be nested"},

    {"AggregateWithoutArgument", "SELECT max() FROM users", false, ""},
    {"CountWithoutArgument", "SELECT count() FROM users", false, ""},
    {"AggregateWithTwoArguments", "SELECT max(age, id) FROM users", false, ""},
    {"HavingInt", "SELECT age FROM users GROUP BY age HAVING age", false, ""},
    // the parts of a CASE aren't its children, so they need their own depth to equal the key
    {"ExpressionKeyInWhen", "SELECT CASE WHEN age + 1 > 5 THEN 1 END FROM users GROUP BY age + 1",
     true},
    {"ExpressionKeyInThen",
     "SELECT CASE WHEN count(*) > 1 THEN age + 1 END FROM users GROUP BY age + 1", true},
    {"ExpressionKeyInElse",
     "SELECT CASE WHEN count(*) > 1 THEN 0 ELSE age + 1 END FROM users GROUP BY age + 1", true},
    {"ExpressionKeyInCaseOperand",
     "SELECT CASE age + 1 WHEN 5 THEN 1 END FROM users GROUP BY age + 1", true},
};
INSTANTIATE_TEST_SUITE_P(GroupBy, BinderSelectTest, ::testing::ValuesIn(kGroupByCases), CaseName);

// An aggregate belongs to the query its deepest column comes from, not the one it's written in.
const SelectCase kAggregateOwnerCases[] = {
    {"SubqueryNextToColumn", "SELECT name, (SELECT count(*) FROM orders) FROM users", true},
    {"CorrelatedSubqueryNextToColumn",
     "SELECT u.name, (SELECT sum(o.total) FROM orders o WHERE o.user_id = u.id) FROM users u",
     true},
    // sum(u.age) belongs to the outer query and groups it
    {"OuterAggregateInSubquery", "SELECT (SELECT sum(u.age)) FROM users u", true},
    {"OuterAggregateGroupsOuterQuery", "SELECT u.name, (SELECT sum(u.age)) FROM users u", false,
     "must appear in the GROUP BY clause"},
    {"OuterAggregateWithGroupBy", "SELECT u.name, (SELECT sum(u.age)) FROM users u GROUP BY u.name",
     true},
    {"OuterAggregateWithInnerTable", "SELECT (SELECT max(u.age) FROM orders LIMIT 1) FROM users u",
     true},
    // one inner column is enough to make it an inner aggregate
    {"MixedColumnsBelongInside",
     "SELECT u.name, (SELECT sum(o.total + u.age) FROM orders o) FROM users u", true},
    {"CountStarBelongsInside", "SELECT u.name, (SELECT count(*)) FROM users u", true},
    {"CountConstantBelongsInside", "SELECT u.name, (SELECT count(1)) FROM users u", true},
    {"TwoLevelsUp", "SELECT (SELECT (SELECT sum(u.age))) FROM users u", true},
    {"TwoLevelsUpGroupsOuterQuery", "SELECT u.name, (SELECT (SELECT sum(u.age))) FROM users u",
     false, "must appear in the GROUP BY clause"},

    {"SubqueryUsesKey",
     "SELECT u.age, (SELECT max(o.total) FROM orders o WHERE o.user_id = u.age) FROM users u "
     "GROUP BY u.age",
     true},
    {"SubqueryUsesUngrouped",
     "SELECT u.age, (SELECT max(o.total) FROM orders o WHERE o.user_id = u.id) FROM users u "
     "GROUP BY u.age",
     false, "subquery uses ungrouped column"},
    {"SubqueryUsesUngroupedInSelect", "SELECT count(*), (SELECT u.age) FROM users u", false,
     "subquery uses ungrouped column"},
    {"SubqueryUsesUngroupedTwoLevelsDeep",
     "SELECT count(*), (SELECT 1 WHERE EXISTS (SELECT 1 WHERE u.age = 1)) FROM users u", false,
     "subquery uses ungrouped column"},
    {"SubqueryUsesUngroupedInInnerAggregate",
     "SELECT count(*), (SELECT sum(o.total + u.age) FROM orders o) FROM users u", false,
     "subquery uses ungrouped column"},
    {"SubqueryUsesUngroupedInFrom",
     "SELECT count(*), (SELECT max(r.x) FROM (SELECT o.total + u.age AS x FROM orders o) r) "
     "FROM users u",
     false, "subquery uses ungrouped column"},
    {"SubqueryUsesUngroupedInOn",
     "SELECT count(*), (SELECT 1 FROM orders a JOIN orders b ON a.id = u.id LIMIT 1) FROM users u",
     false, "subquery uses ungrouped column"},
    {"HavingSubqueryUsesUngrouped",
     "SELECT u.age FROM users u GROUP BY u.age "
     "HAVING EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)",
     false, "subquery uses ungrouped column"},
    {"HavingSubqueryUsesKey",
     "SELECT u.age FROM users u GROUP BY u.age "
     "HAVING EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.age)",
     true},
    // a key that is an expression only matches outside subqueries
    {"ExpressionKeyInsideSubquery", "SELECT (SELECT u.age + 1) FROM users u GROUP BY u.age + 1",
     false, "subquery uses ungrouped column"},

    {"AggregateOfSubquery", "SELECT sum((SELECT max(o.total) FROM orders o)) FROM users", true},
    {"AggregateOfCorrelatedSubquery",
     "SELECT sum((SELECT max(o.total) FROM orders o WHERE o.user_id = u.id)) FROM users u", true},
    // both belong to the outer query, so they are nested
    {"NestedThroughSubquery", "SELECT sum((SELECT sum(u.age))) FROM users u", false,
     "cannot be nested"},
    {"InnerQueryChecksItself",
     "SELECT id FROM users WHERE EXISTS (SELECT note, count(*) FROM orders)", false,
     "must appear in the GROUP BY clause"},
    {"InnerQueryChecksItselfInFrom", "SELECT 1 FROM (SELECT note, count(*) FROM orders) r", false,
     "must appear in the GROUP BY clause"},
    {"OuterColumnIsAConstantInside",
     "SELECT id FROM users u WHERE EXISTS (SELECT u.name, count(*) FROM orders)", true},
    // the deepest column belongs to a subquery inside the aggregate, which doesn't make it that
    // subquery's aggregate
    {"AggregateOverSubquery",
     "SELECT u.name, sum((SELECT max(o.total) FROM orders o)) FROM users u", false,
     "must appear in the GROUP BY clause"},
    {"AggregateOverSubqueryGrouped",
     "SELECT u.name, sum(u.age + (SELECT max(o.total) FROM orders o)) FROM users u GROUP BY u.name",
     true},
};
INSTANTIATE_TEST_SUITE_P(AggregateOwner, BinderSelectTest,
                         ::testing::ValuesIn(kAggregateOwnerCases), CaseName);

// Aggregates in places that have no groups yet: WHERE, ON, GROUP BY and FROM. What counts is the
// query that owns the aggregate, not the place where it's written.
const SelectCase kAggregatePlaceCases[] = {
    {"AggregateInOn", "SELECT 1 FROM users u JOIN orders o ON count(*) > 1", false, ""},
    {"AggregateInGroupBy", "SELECT 1 FROM users GROUP BY count(*)", false, ""},
    {"AggregateInCaseInWhere",
     "SELECT id FROM users WHERE CASE WHEN count(*) > 1 THEN TRUE ELSE FALSE END", false, ""},
    {"OuterAggregateInWhere", "SELECT id FROM users u WHERE age > (SELECT max(u.age))", false, ""},
    {"OuterAggregateInFrom", "SELECT 1 FROM users u, LATERAL (SELECT sum(u.age) AS x) r", false,
     ""},
    {"OuterAggregateInInnerWhereOfHaving",
     "SELECT u.name FROM users u GROUP BY u.name "
     "HAVING EXISTS (SELECT 1 FROM orders o WHERE o.total < sum(u.age))",
     true},
    {"OuterAggregateInInnerWhereOfSelect",
     "SELECT (SELECT max(o.id) FROM orders o WHERE o.total < sum(u.age)) FROM users u", true},
    {"OuterAggregateInWhereExists",
     "SELECT id FROM users u WHERE EXISTS (SELECT max(u.age) FROM orders)", false, ""},
    {"OuterAggregateInOn", "SELECT 1 FROM users u JOIN orders o ON o.total > (SELECT max(u.age))",
     false, ""},
    {"OuterAggregateInInnerOnOfSelect",
     "SELECT (SELECT count(*) FROM orders o JOIN orders p ON o.total < sum(u.age)) FROM users u",
     true},
    {"OuterAggregateInInnerGroupBy",
     "SELECT (SELECT count(*) FROM orders o GROUP BY o.total + sum(u.age) LIMIT 1) FROM users u",
     true},
    {"InnerAggregateInWhere",
     "SELECT id FROM users u WHERE age > (SELECT max(u.age + o.total) FROM orders o)", true},
    {"InnerAggregateInOn",
     "SELECT 1 FROM users u JOIN orders o ON o.total = (SELECT max(p.id) FROM orders p)", true},
    {"InnerAggregateInGroupBy",
     "SELECT count(*) FROM users GROUP BY (SELECT max(total) FROM orders)", true},
};
INSTANTIATE_TEST_SUITE_P(AggregatePlaces, BinderSelectTest,
                         ::testing::ValuesIn(kAggregatePlaceCases), CaseName);

// -------------------------------------------------------------------------
// ORDER BY, LIMIT and OFFSET
// -------------------------------------------------------------------------

const SelectCase kOrderByCases[] = {
    {"Column", "SELECT id, age FROM users ORDER BY age", true},
    {"Descending", "SELECT id FROM users ORDER BY id DESC", true},
    {"SeveralColumns", "SELECT id FROM users ORDER BY age DESC, name ASC, id", true},
    {"Qualified", "SELECT id FROM users ORDER BY users.id", true},
    {"Alias", "SELECT id AS x FROM users ORDER BY x", true},
    {"AliasOfExpression", "SELECT age + 1 AS x FROM users ORDER BY x", true},
    {"Expression", "SELECT id FROM users ORDER BY age * 2 + id", true},
    {"Case", "SELECT id FROM users ORDER BY CASE WHEN active THEN 0 ELSE 1 END", true},
    {"Position", "SELECT id, age FROM users ORDER BY 2", true},
    {"PositionOfStarColumn", "SELECT * FROM users ORDER BY 4", true},
    {"PositionOfConstant", "SELECT 5 FROM users ORDER BY 1", true},
    {"PositionTwice", "SELECT id FROM users ORDER BY 1, 1 DESC", true},
    {"ConstantExpressionIsNotAPosition", "SELECT id FROM users ORDER BY 1 + 100", true},
    {"UnselectedColumn", "SELECT id FROM users ORDER BY age", true},
    {"Aggregate", "SELECT age FROM users GROUP BY age ORDER BY count(*)", true},
    {"PositionOfAggregate", "SELECT age, count(*) FROM users GROUP BY age ORDER BY 2", true},
    {"Subquery",
     "SELECT id FROM users u ORDER BY (SELECT max(total) FROM orders o "
     "WHERE o.user_id = u.id)",
     true},
    {"AliasInJoin", "SELECT u.id FROM users u JOIN orders o ON o.user_id = u.id ORDER BY id", true},
    {"DistinctSelectedColumn", "SELECT DISTINCT age FROM users ORDER BY age", true},
    {"DistinctPosition", "SELECT DISTINCT age, name FROM users ORDER BY 2", true},
    {"DistinctAlias", "SELECT DISTINCT age + 1 AS x FROM users ORDER BY x", true},
    {"DistinctStar", "SELECT DISTINCT * FROM users ORDER BY age", true},
    {"DistinctQualified", "SELECT DISTINCT u.age FROM users u ORDER BY age", true},
    {"DistinctSameExpression", "SELECT DISTINCT age + 1 FROM users ORDER BY age + 1", true},
    {"DistinctSubqueryPosition",
     "SELECT DISTINCT (SELECT max(id) FROM orders) FROM users ORDER BY 1", true},
    {"DistinctAggregate", "SELECT DISTINCT count(*) FROM users GROUP BY age ORDER BY count(*)",
     true},
    // after DISTINCT there is no single id left to sort by
    {"DistinctOrderByOther", "SELECT DISTINCT age FROM users ORDER BY id", false,
     "must appear in select list"},
    {"DistinctOtherExpression", "SELECT DISTINCT age FROM users ORDER BY age + 1", false,
     "must appear in select list"},
    {"DistinctPartOfExpression", "SELECT DISTINCT age + 1 FROM users ORDER BY age", false,
     "must appear in select list"},
    {"DistinctOtherSubquery",
     "SELECT DISTINCT (SELECT max(id) FROM orders) FROM users "
     "ORDER BY (SELECT min(id) FROM orders)",
     false, "must appear in select list"},

    {"Limit", "SELECT id FROM users ORDER BY id LIMIT 5", true},
    {"LimitAndOffset", "SELECT id FROM users ORDER BY id LIMIT 5 OFFSET 2", true},
    {"OffsetBeforeLimit", "SELECT id FROM users OFFSET 2 LIMIT 5", true},
    {"OffsetOnly", "SELECT id FROM users ORDER BY id OFFSET 2", true},
    {"LimitZero", "SELECT id FROM users LIMIT 0", true},
    {"LimitAll", "SELECT id FROM users LIMIT ALL", true},
    {"LimitNull", "SELECT id FROM users LIMIT NULL OFFSET NULL", true},
    {"LimitAboveInt", "SELECT id FROM users LIMIT 9999999999", true},
    {"FetchFirst", "SELECT id FROM users FETCH FIRST 5 ROWS ONLY", true},

    {"MissingColumn", "SELECT id FROM users ORDER BY nope", false, "does not exist"},
    {"MissingQualifiedColumn", "SELECT id FROM users ORDER BY users.nope", false, "does not exist"},
    // a bare alias works, an expression with an alias doesn't
    {"AliasInExpression", "SELECT id AS x FROM users ORDER BY x + 1", false, "does not exist"},
    {"PositionTooLarge", "SELECT id FROM users ORDER BY 2", false, "is not in select list"},
    {"PositionZero", "SELECT id FROM users ORDER BY 0", false, "is not in select list"},
    {"PositionNegative", "SELECT id FROM users ORDER BY -1", false, "is not in select list"},
    {"SecondPositionTooLarge", "SELECT id FROM users ORDER BY 1, 2", false,
     "is not in select list"},
    {"PositionNotAnInteger", "SELECT id FROM users ORDER BY 1.5", false,
     "non-integer constant in ORDER BY"},
    {"PositionIsText", "SELECT id FROM users ORDER BY 'id'", false,
     "non-integer constant in ORDER BY"},
    {"AmbiguousAlias", "SELECT id AS x, age AS x FROM users ORDER BY x", false, "is ambiguous"},
    {"AmbiguousName", "SELECT u.id, o.id FROM users u, orders o ORDER BY id", false,
     "is ambiguous"},
    {"AmbiguousFunction", "SELECT count(id), count(age) FROM users ORDER BY count", false,
     "is ambiguous"},
    {"SameColumnTwice", "SELECT id, id FROM users ORDER BY id", true},
    // a position is never ambiguous
    {"PositionOfDuplicateName", "SELECT id AS x, age AS x FROM users ORDER BY 2", true},
    // ORDER BY 1 means the select item itself. Binding that a second time reads the 5 (which
    // already replaced the inner position) as a position.
    {"PositionOfSortedSubquery",
     "SELECT (SELECT 5 FROM orders ORDER BY 1 LIMIT 1) FROM users "
     "ORDER BY 1",
     true},
    {"AliasOfSortedSubquery",
     "SELECT (SELECT 'x' FROM orders ORDER BY 1 LIMIT 1) AS y FROM users "
     "ORDER BY y",
     true},
    {"PositionOfInSortedSubquery",
     "SELECT id IN (SELECT 5 FROM orders ORDER BY 1) FROM users ORDER BY 1", true},
};
INSTANTIATE_TEST_SUITE_P(OrderBy, BinderSelectTest, ::testing::ValuesIn(kOrderByCases), CaseName);

// LIMIT and OFFSET take one integer that is known before the query has its first row. The simple
// cases are in OrderBy/.
const SelectCase kLimitCases[] = {
    {"Expression", "SELECT id FROM users LIMIT 1 + 1 OFFSET 2 * 3", true},
    {"Case", "SELECT id FROM users LIMIT CASE WHEN 1 = 1 THEN 2 ELSE 3 END", true},
    {"QuotedNumber", "SELECT id FROM users LIMIT '2' OFFSET '1'", true},
    {"Cast", "SELECT id FROM users LIMIT '2'::bigint", true},
    {"NullExpression", "SELECT id FROM users LIMIT NULL::int", true},

    {"Subquery", "SELECT id FROM users LIMIT (SELECT 1)", true},
    {"SubqueryAggregate", "SELECT id FROM users LIMIT (SELECT count(*) FROM orders)", true},
    {"SubqueryInOffset", "SELECT id FROM users OFFSET (SELECT min(id) FROM orders)", true},
    {"SubqueryInExpression", "SELECT id FROM users LIMIT (SELECT max(id) FROM orders) - 1", true},
    {"SubqueryWithLimit",
     "SELECT id FROM users LIMIT (SELECT id FROM orders ORDER BY id LIMIT (SELECT 1))", true},
    // the same table again is another table
    {"SubqueryOnSameTable", "SELECT id FROM users LIMIT (SELECT max(id) FROM users)", true},
    {"SubqueryHidesAlias", "SELECT id FROM users u LIMIT (SELECT max(u.id) FROM orders u)", true},
    {"WithoutFrom", "SELECT 1 LIMIT (SELECT count(*) FROM users)", true},
    {"Grouped", "SELECT age, count(*) FROM users GROUP BY age LIMIT (SELECT 2)", true},

    // a column of an outer query is one value while this query runs
    {"OuterColumn", "SELECT id, (SELECT o.id FROM orders o LIMIT 1 OFFSET u.id) FROM users u",
     true},
    {"OuterColumnInLateral",
     "SELECT u.id, r.id FROM users u, LATERAL (SELECT o.id FROM orders o LIMIT u.id) r", true},
    {"OuterColumnInSubquery",
     "SELECT u.id, r.id FROM users u, LATERAL (SELECT o.id FROM orders o LIMIT "
     "(SELECT count(*) FROM orders p WHERE p.user_id = u.id)) r",
     true},
    {"GroupedOuterColumn",
     "SELECT age, (SELECT o.id FROM orders o LIMIT u.age) FROM users u GROUP BY age", true},

    {"OwnColumn", "SELECT id FROM users LIMIT age", false, "invalid reference"},
    {"OwnColumnInOffset", "SELECT id FROM users OFFSET age", false, "invalid reference"},
    {"OwnColumnInExpression", "SELECT id FROM users LIMIT age + 1", false, "invalid reference"},
    {"OwnColumnInSubquery", "SELECT id FROM users u LIMIT (SELECT u.id)", false,
     "invalid reference"},
    {"OwnColumnDeeper",
     "SELECT id FROM users u LIMIT (SELECT 1 WHERE EXISTS (SELECT 1 FROM orders o "
     "WHERE o.user_id = u.id))",
     false, "invalid reference"},
    {"OwnColumnInsideOuterQuery", "SELECT id, (SELECT o.id FROM orders o LIMIT o.id) FROM users u",
     false, "invalid reference"},
    {"SelectAlias", "SELECT id AS x FROM users LIMIT x", false, "does not exist"},
    {"MissingColumn", "SELECT id FROM users LIMIT nope", false, "does not exist"},

    {"Aggregate", "SELECT count(*) FROM users LIMIT count(*)", false, "not allowed in LIMIT"},
    {"AggregateInOffset", "SELECT count(*) FROM users OFFSET count(*)", false,
     "not allowed in OFFSET"},
    {"UngroupedOuterColumn",
     "SELECT age, (SELECT o.id FROM orders o LIMIT u.id) FROM users u GROUP BY age", false,
     "ungrouped column"},

    {"Text", "SELECT id FROM users LIMIT 'x'", false, ""},
    {"Boolean", "SELECT id FROM users LIMIT TRUE", false, ""},
    {"BooleanExpression", "SELECT id FROM users LIMIT 1 = 1", false, "must be an integer"},
    {"TextSubquery", "SELECT id FROM users LIMIT (SELECT name FROM users)", false,
     "must be an integer"},
    {"TextInOffset", "SELECT id FROM users OFFSET (SELECT 'x')", false, "must be an integer"},
    {"SubqueryTwoColumns", "SELECT id FROM users LIMIT (SELECT id, total FROM orders)", false,
     "one column"},
    // Postgres only checks this when the query runs, but the value is already known here
    {"Negative", "SELECT id FROM users LIMIT -1", false, "LIMIT must not be negative"},
    {"NegativeOffset", "SELECT id FROM users OFFSET -1", false, "OFFSET must not be negative"},
};
INSTANTIATE_TEST_SUITE_P(Limit, BinderSelectTest, ::testing::ValuesIn(kLimitCases), CaseName);

// -------------------------------------------------------------------------
// Subqueries in FROM
// -------------------------------------------------------------------------

const SelectCase kFromSubqueryCases[] = {
    {"Simple", "SELECT r.id FROM (SELECT id FROM users) r", true},
    {"AliasWithAs", "SELECT r.id FROM (SELECT id FROM users) AS r", true},
    {"UnqualifiedColumn", "SELECT id FROM (SELECT id FROM users) r", true},
    {"Star", "SELECT * FROM (SELECT id, age FROM users) r", true},
    {"TableStar", "SELECT r.* FROM (SELECT * FROM users) r", true},
    {"InnerTableStar", "SELECT r.name FROM (SELECT u.* FROM users u) r", true},
    {"ColumnAlias", "SELECT r.x FROM (SELECT id AS x FROM users) r", true},
    {"ColumnAliasInDifferentCase", "SELECT R.X FROM (SELECT id AS x FROM users) r", true},
    {"ExpressionColumn", "SELECT x FROM (SELECT age + 1 AS x FROM users) r WHERE x > 5", true},
    {"ConstantColumn", "SELECT r.x FROM (SELECT 1 AS x) r", true},
    {"NullColumn", "SELECT r.x FROM (SELECT NULL AS x) r", true},
    {"Aggregate", "SELECT r.n FROM (SELECT count(*) AS n FROM users) r", true},
    {"AggregateOfAggregate",
     "SELECT max(r.n) FROM (SELECT count(*) AS n FROM orders GROUP BY user_id) r", true},
    {"GroupByDerivedColumn",
     "SELECT r.n, count(*) FROM (SELECT count(*) AS n FROM orders GROUP BY user_id) r GROUP BY r.n",
     true},
    {"Nested", "SELECT b.id FROM (SELECT a.id FROM (SELECT id FROM users) a) b", true},
    {"NestedSameAlias", "SELECT r.id FROM (SELECT r.id FROM (SELECT id FROM users) r) r", true},
    {"FourLevels",
     "SELECT * FROM (SELECT * FROM (SELECT * FROM (SELECT * FROM users) a) b) c WHERE c.age > 1",
     true},
    {"JoinedWithTable",
     "SELECT u.name, r.n FROM users u "
     "JOIN (SELECT user_id, count(*) AS n FROM orders GROUP BY user_id) r ON r.user_id = u.id",
     true},
    {"TwoSubqueries",
     "SELECT a.id, b.total FROM (SELECT id FROM users) a "
     "JOIN (SELECT user_id, total FROM orders) b ON a.id = b.user_id",
     true},
    {"JoinInside",
     "SELECT r.name, r.total FROM (SELECT u.name, o.total FROM users u "
     "JOIN orders o ON o.user_id = u.id) r",
     true},
    {"OrderByAndLimitInside", "SELECT r.id FROM (SELECT id FROM users ORDER BY age LIMIT 1) r",
     true},
    {"DistinctInside", "SELECT r.age FROM (SELECT DISTINCT age FROM users) r", true},
    {"SubqueryInParentheses", "SELECT r.id FROM ((SELECT id FROM users)) r", true},
    // two columns called id are fine as long as nobody asks for r.id
    {"DuplicateColumnNotUsed",
     "SELECT r.total FROM (SELECT u.id, o.id, o.total FROM users u, orders o) r", true},

    // columns without AS have a name too
    {"NamedAfterFunction", "SELECT r.count FROM (SELECT count(*) FROM users) r", true},
    {"NamedAfterFunctionUnqualified", "SELECT max + 1 FROM (SELECT max(age) FROM users) r", true},
    {"CastKeepsColumnName", "SELECT r.id FROM (SELECT id::text FROM users) r", true},
    {"NoRealName", "SELECT r.\"?column?\" FROM (SELECT age + 1 FROM users) r", true},
    {"SameFunctionTwiceNotUsed", "SELECT * FROM (SELECT count(id), count(age) FROM users) r", true},

    {"SameFunctionTwice", "SELECT r.count FROM (SELECT count(id), count(age) FROM users) r", false,
     "Ambiguous"},
    {"AliasReplacesFunctionName", "SELECT r.count FROM (SELECT count(*) AS n FROM users) r", false,
     "Cannot find column"},
    {"NoAlias", "SELECT nope FROM (SELECT id FROM users)", false, ""},
    {"ColumnNotInSubquery", "SELECT r.age FROM (SELECT id FROM users) r", false, ""},
    {"UnqualifiedColumnNotInSubquery", "SELECT age FROM (SELECT id FROM users) r", false,
     "does not exist"},
    {"RenamedColumn", "SELECT r.id FROM (SELECT id AS x FROM users) r", false, ""},
    {"InnerTableIsHidden", "SELECT users.id FROM (SELECT id FROM users) r", false, ""},
    {"InnerAliasIsHidden", "SELECT u.id FROM (SELECT u.id FROM users u) r", false, ""},
    {"MiddleLevelHidesColumn",
     "SELECT b.age FROM (SELECT a.id FROM (SELECT id, age FROM users) a) b", false, ""},
    {"MissingInnerColumn", "SELECT r.id FROM (SELECT id, nope FROM users) r", false,
     "does not exist"},
    {"MissingInnerTable", "SELECT r.id FROM (SELECT id FROM nope) r", false, "does not exist"},
    {"AmbiguousBetweenSubqueries",
     "SELECT id FROM (SELECT id FROM users) a, (SELECT id FROM orders) b", false, ""},
    {"AmbiguousWithTable", "SELECT id FROM users, (SELECT id FROM orders) r", false, ""},
    {"SameAliasAsTable", "SELECT 1 FROM users r, (SELECT 1 AS x) r", false, ""},
    {"SameAliasTwice", "SELECT 1 FROM (SELECT 1 AS x) r, (SELECT 2 AS x) r", false, ""},
    {"TypeComesFromSubquery", "SELECT 1 FROM (SELECT name AS x FROM users) r WHERE r.x = 5", false,
     ""},
    {"UngroupedDerivedColumn", "SELECT r.x, count(*) FROM (SELECT id AS x FROM users) r", false,
     "must appear in the GROUP BY clause"},
    {"DuplicateColumnInSubquery", "SELECT r.id FROM (SELECT u.id, o.id FROM users u, orders o) r",
     false, ""},
};
INSTANTIATE_TEST_SUITE_P(FromSubquery, BinderSelectTest, ::testing::ValuesIn(kFromSubqueryCases),
                         CaseName);

// A subquery in FROM that reads the tables before it.
// The same alias in several queries: the nearest one hides the others, and it doesn't matter which
// one is a table and which one a subquery.
const SelectCase kScopeCases[] = {
    {"SubqueryHidesTable",
     "SELECT 1 FROM users u WHERE EXISTS (SELECT 1 FROM (SELECT 1 AS x) u WHERE u.x = 1)", true},
    {"SubqueryHidesColumnsOfTable",
     "SELECT 1 FROM users u WHERE EXISTS (SELECT 1 FROM (SELECT 1 AS x) u WHERE u.age = 1)", false,
     ""},
    {"TableHidesSubquery",
     "SELECT 1 FROM (SELECT 1 AS x) u WHERE EXISTS (SELECT 1 FROM users u WHERE u.age = 1)", true},
    {"TableHidesColumnsOfSubquery",
     "SELECT 1 FROM (SELECT 1 AS x) u WHERE EXISTS (SELECT 1 FROM users u WHERE u.x = 1)", false,
     ""},
    {"SubqueryHidesSubquery",
     "SELECT 1 FROM (SELECT 1 AS x) r WHERE EXISTS (SELECT 1 FROM (SELECT 2 AS y) r WHERE r.y = 1)",
     true},
    {"SubqueryHidesColumnsOfSubquery",
     "SELECT 1 FROM (SELECT 1 AS x) r WHERE EXISTS (SELECT 1 FROM (SELECT 2 AS y) r WHERE r.x = 1)",
     false, ""},
    {"HiddenInTheMiddle",
     "SELECT 1 FROM users u WHERE EXISTS (SELECT 1 FROM (SELECT 1 AS x) u WHERE EXISTS "
     "(SELECT 1 FROM orders o WHERE o.id = u.x))",
     true},
    {"HiddenInTheMiddleColumns",
     "SELECT 1 FROM users u WHERE EXISTS (SELECT 1 FROM (SELECT 1 AS x) u WHERE EXISTS "
     "(SELECT 1 FROM orders o WHERE o.id = u.age))",
     false, ""},
    {"StarOfTheNearest",
     "SELECT id FROM users u WHERE id IN (SELECT u.* FROM (SELECT total FROM orders) u)", true},
    // only the alias is hidden: an unqualified column still finds the outer table
    {"UnqualifiedReachesHiddenTable",
     "SELECT 1 FROM users u WHERE EXISTS (SELECT 1 FROM (SELECT 1 AS x) u WHERE age = 1)", true},
    // inside (...) u, the alias u isn't defined yet
    {"AliasUsedInsideItself", "SELECT u.x FROM (SELECT u.age AS x FROM users u) u", true},
    {"AliasInsideItselfIsTheOuterTable",
     "SELECT (SELECT u.x FROM (SELECT u.age AS x) u) FROM users u", true},
    {"AliasInsideItselfNotFound", "SELECT u.x FROM (SELECT u.age AS x) u", false, ""},
    // u.name is the key, although it is read inside another u
    {"KeyUsedInsideSameAlias",
     "SELECT (SELECT u.x FROM (SELECT u.name AS x) u) FROM users u GROUP BY u.name", true},
    {"NotAKeyInsideSameAlias",
     "SELECT (SELECT u.x FROM (SELECT u.age AS x) u) FROM users u GROUP BY u.name", false,
     "ungrouped column"},
    // the inner u.x isn't the key u.x
    {"SameNameInOuterKey", "SELECT (SELECT max(u.id) FROM orders u) FROM users u GROUP BY u.id",
     true},
    {"KeyWithAndWithoutTable", "SELECT r.x, x FROM (SELECT age AS x FROM users) r GROUP BY x",
     true},
    {"KeyWithTable",
     "SELECT x, r.x + 1 FROM (SELECT age AS x FROM users) r GROUP BY r.x ORDER BY x", true},
    {"KeyOfOneOfTwoSubqueries",
     "SELECT a.x FROM (SELECT age AS x FROM users) a, (SELECT id AS x FROM users) b GROUP BY b.x",
     false, "must appear in the GROUP BY clause"},
};
INSTANTIATE_TEST_SUITE_P(Scopes, BinderSelectTest, ::testing::ValuesIn(kScopeCases), CaseName);

const SelectCase kLateralCases[] = {
    {"Lateral",
     "SELECT 1 FROM users u, LATERAL (SELECT total FROM orders o WHERE o.user_id = u.id) r", true},
    {"JoinLateral",
     "SELECT 1 FROM users u JOIN LATERAL (SELECT total FROM orders o WHERE o.user_id = u.id) r "
     "ON TRUE",
     true},
    {"LeftJoinLateral",
     "SELECT 1 FROM users u LEFT JOIN LATERAL "
     "(SELECT total FROM orders o WHERE o.user_id = u.id ORDER BY total LIMIT 3) r ON TRUE",
     true},
    {"CrossJoinLateral", "SELECT r.x FROM users u CROSS JOIN LATERAL (SELECT u.age + 1 AS x) r",
     true},
    {"Chain",
     "SELECT b.y FROM users u, LATERAL (SELECT u.age + 1 AS x) a, LATERAL (SELECT a.x + 1 AS y) b",
     true},
    {"UnqualifiedOuterColumn", "SELECT r.x FROM users, LATERAL (SELECT age + 1 AS x) r", true},
    {"NestedLateral",
     "SELECT 1 FROM users u, LATERAL (SELECT q.x FROM (SELECT o.id AS x FROM orders o "
     "WHERE o.user_id = u.id) q) r",
     true},
    // u isn't next to r here, it comes from the query around both, so no LATERAL is needed
    {"ReadsQueryAroundIt",
     "SELECT id FROM users u WHERE EXISTS "
     "(SELECT 1 FROM (SELECT total FROM orders o WHERE o.user_id = u.id) r)",
     true},

    {"ReadsLaterTable",
     "SELECT 1 FROM LATERAL (SELECT total FROM orders o WHERE o.user_id = u.id) r, users u", false,
     ""},
    {"ReadsLaterJoin",
     "SELECT 1 FROM LATERAL (SELECT total FROM orders o WHERE o.user_id = u.id) r "
     "JOIN users u ON TRUE",
     false, ""},
    {"ReadsItself", "SELECT 1 FROM LATERAL (SELECT r.x AS x) r", false, ""},
    {"MissingOuterColumn", "SELECT 1 FROM users u, LATERAL (SELECT u.nope) r", false,
     "does not exist"},
};
INSTANTIATE_TEST_SUITE_P(Lateral, BinderSelectTest, ::testing::ValuesIn(kLateralCases), CaseName);

// Which tables a join can use, while it is being bound
const SelectCase kJoinScopeCases[] = {
    // the right side must give rows even without a u, so it can't depend on u
    {"RightJoinLateral", "SELECT 1 FROM users u RIGHT JOIN LATERAL (SELECT u.id AS x) r ON TRUE",
     false, "invalid reference"},
    {"FullJoinLateral", "SELECT 1 FROM users u FULL JOIN LATERAL (SELECT u.id AS x) r ON TRUE",
     false, "invalid reference"},
    {"RightJoinLateralUnqualified",
     "SELECT 1 FROM users RIGHT JOIN LATERAL (SELECT age AS x) r ON TRUE", false,
     "invalid reference"},
    {"RightJoinLateralDeeper",
     "SELECT 1 FROM users u RIGHT JOIN LATERAL (SELECT q.x FROM (SELECT u.id AS x) q) r ON TRUE",
     false, "invalid reference"},
    {"RightJoinOfLeftJoinLateral",
     "SELECT 1 FROM users u RIGHT JOIN (orders o LEFT JOIN LATERAL (SELECT u.id AS x) r ON TRUE) "
     "ON u.id = o.user_id",
     false, "invalid reference"},
    // ON sees only the two sides of its own join
    {"OnReadsEarlierListItem", "SELECT 1 FROM users x, users u JOIN orders o ON o.user_id = x.id",
     false, "invalid reference"},
    {"OnInParenthesesReadsOutside",
     "SELECT 1 FROM users u JOIN (orders o JOIN users b ON b.id = u.id) ON TRUE", false,
     "invalid reference"},
    {"OnOfInnerLeftJoinReadsOutside",
     "SELECT 1 FROM users u LEFT JOIN (orders o LEFT JOIN users b ON b.id = u.id) "
     "ON o.user_id = u.id",
     false, "invalid reference"},
    {"SubqueryInOnReadsOutside",
     "SELECT 1 FROM users x, users u JOIN orders o ON EXISTS "
     "(SELECT 1 FROM orders p WHERE p.user_id = x.id)",
     false, "invalid reference"},

    // the left side can be used again after the right side
    {"RightJoinOn", "SELECT u.id FROM users u RIGHT JOIN orders o ON o.user_id = u.id", true},
    {"LateralAfterRightJoin",
     "SELECT 1 FROM users u RIGHT JOIN orders o ON o.user_id = u.id "
     "LEFT JOIN LATERAL (SELECT u.age AS x) r ON TRUE",
     true},
    {"NestedRightJoins",
     "SELECT u.id FROM users u RIGHT JOIN (users x RIGHT JOIN orders o ON o.user_id = x.id) "
     "ON u.id = o.user_id",
     true},
    // x isn't part of the right join, so it stays visible
    {"RightJoinLateralReadsEarlierTable",
     "SELECT 1 FROM users x, (orders o RIGHT JOIN LATERAL (SELECT x.age AS y) r ON o.total = r.y)",
     true},
    {"RightJoinLateralReadsOuterQuery",
     "SELECT id FROM users u WHERE EXISTS "
     "(SELECT 1 FROM orders o RIGHT JOIN LATERAL (SELECT u.age AS x) r ON o.total = r.x)",
     true},
    {"OnReadsOuterQuery",
     "SELECT id FROM users u WHERE EXISTS "
     "(SELECT 1 FROM orders o JOIN orders p ON p.user_id = u.id)",
     true},
    // the inner u is the orders table
    {"SameAliasInside",
     "SELECT 1 FROM users u RIGHT JOIN LATERAL (SELECT u.id AS x FROM orders u) r ON r.x = u.id",
     true},
};
INSTANTIATE_TEST_SUITE_P(JoinScope, BinderSelectTest, ::testing::ValuesIn(kJoinScopeCases),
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
    {"ExistsStar", "SELECT id FROM users WHERE EXISTS (SELECT * FROM orders)", true},
    {"ExistsNull", "SELECT id FROM users WHERE EXISTS (SELECT NULL)", true},
    {"ExistsInSelectList", "SELECT EXISTS (SELECT 1 FROM orders) FROM users", true},
    {"ExistsInOr",
     "SELECT id FROM users u WHERE active OR EXISTS (SELECT 1 FROM orders o WHERE o.id = u.id)",
     true},
    {"ExistsCompared", "SELECT id FROM users WHERE EXISTS (SELECT 1 FROM orders) = active", true},

    {"In", "SELECT id FROM users WHERE id IN (SELECT user_id FROM orders)", true},
    {"NotIn", "SELECT id FROM users WHERE id NOT IN (SELECT user_id FROM orders)", true},
    {"NotAroundIn", "SELECT id FROM users WHERE NOT id IN (SELECT user_id FROM orders)", true},
    {"EqualsAny", "SELECT id FROM users WHERE id = ANY (SELECT user_id FROM orders)", true},
    {"EqualsSome", "SELECT id FROM users WHERE id = SOME (SELECT user_id FROM orders)", true},
    {"InDoubleParentheses", "SELECT id FROM users WHERE id IN ((SELECT user_id FROM orders))",
     true},
    {"InInSelectList", "SELECT id IN (SELECT user_id FROM orders) FROM users", true},
    {"InExpression", "SELECT id FROM users WHERE id + 1 IN (SELECT user_id * 2 FROM orders)", true},
    {"InText", "SELECT id FROM users WHERE name IN (SELECT note FROM orders)", true},
    {"InConstantLeft", "SELECT id FROM users WHERE 5 IN (SELECT user_id FROM orders)", true},
    {"InNullLeft", "SELECT id FROM users WHERE NULL IN (SELECT user_id FROM orders)", true},
    {"InCorrelated",
     "SELECT id FROM users u WHERE id IN (SELECT user_id FROM orders o WHERE o.total > u.age)",
     true},
    {"InAggregate", "SELECT id FROM users WHERE id IN (SELECT max(user_id) FROM orders)", true},
    {"InIntAndBigInt", "SELECT id FROM users WHERE id IN (SELECT total::bigint FROM orders)", true},
    {"InStarOfOneColumn",
     "SELECT id FROM users WHERE id IN (SELECT * FROM (SELECT user_id FROM orders) r)", true},
    {"InInsideIn",
     "SELECT id FROM users WHERE id IN (SELECT user_id FROM orders WHERE total IN "
     "(SELECT age FROM users))",
     true},
    {"TwoInSubqueries",
     "SELECT id FROM users WHERE id IN (SELECT user_id FROM orders) "
     "AND age NOT IN (SELECT total FROM orders)",
     true},
    {"InListWithSubqueryItem", "SELECT id FROM users WHERE id IN ((SELECT 1), 2)", true},
    {"InListWithTwoSubqueryItems",
     "SELECT id FROM users WHERE id IN ((SELECT max(total) FROM orders), "
     "(SELECT min(total) FROM orders))",
     true},
    // binding a subquery twice breaks this: ORDER BY 1 turns into ORDER BY 5, then "position 5"
    {"InOrderByPositionOfConstant",
     "SELECT id FROM users WHERE id IN (SELECT 5 FROM orders ORDER BY 1)", true},
    {"InAndOrderByPositionOfConstant",
     "SELECT id FROM users WHERE active AND age = (SELECT 5 FROM orders ORDER BY 1 LIMIT 1)", true},

    {"Scalar", "SELECT id FROM users WHERE age > (SELECT max(total) FROM orders)", true},
    {"ScalarOnTheLeft", "SELECT id FROM users WHERE (SELECT max(total) FROM orders) > age", true},
    {"ScalarBothSides",
     "SELECT id FROM users WHERE (SELECT max(total) FROM orders) > (SELECT min(total) FROM orders)",
     true},
    {"ScalarInArithmetic", "SELECT id FROM users WHERE age > 2 * (SELECT max(total) FROM orders)",
     true},
    {"ScalarNegated", "SELECT -(SELECT max(total) FROM orders)", true},
    {"ScalarAsCondition", "SELECT id FROM users WHERE (SELECT active FROM users LIMIT 1)", true},
    {"ScalarIsNull", "SELECT id FROM users WHERE (SELECT max(note) FROM orders) IS NULL", true},
    {"ScalarBetween",
     "SELECT id FROM users WHERE age BETWEEN (SELECT min(total) FROM orders) "
     "AND (SELECT max(total) FROM orders)",
     true},
    {"ScalarInCoalesce",
     "SELECT COALESCE((SELECT max(total) FROM orders o WHERE o.user_id = u.id), 0) FROM users u",
     true},
    {"ScalarInCase",
     "SELECT CASE WHEN active THEN (SELECT max(total) FROM orders) ELSE 0 END FROM users", true},
    {"ScalarInAggregate", "SELECT max(age + (SELECT max(total) FROM orders)) FROM users", true},
    {"ScalarLeftOfIn",
     "SELECT id FROM users WHERE (SELECT max(id) FROM users) IN (SELECT user_id FROM orders)",
     true},
    {"ScalarStarOfOneColumn", "SELECT (SELECT * FROM (SELECT 1 AS x) r)", true},
    {"ScalarWithoutTable", "SELECT (SELECT 1) + (SELECT 2)", true},
    {"ScalarNested", "SELECT (SELECT (SELECT (SELECT 1)))", true},
    {"ScalarQuotedConstant", "SELECT id FROM users WHERE (SELECT max(total) FROM orders) = '5'",
     true},
    {"InSelectList", "SELECT id, (SELECT max(total) FROM orders) AS m FROM users", true},
    {"InHaving",
     "SELECT age FROM users GROUP BY age HAVING count(*) > (SELECT count(*) FROM orders)", true},
    {"InGroupBy",
     "SELECT count(*) FROM users u GROUP BY (SELECT max(total) FROM orders o "
     "WHERE o.user_id = u.id)",
     true},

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
    {"InnerAliasHidesOuter",
     "SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM orders u WHERE u.total = 1)", true},
    // u is orders inside, and orders has no name
    {"InnerAliasHidesOuterColumn",
     "SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM orders u WHERE u.name = 'x')", false,
     "does not exist"},
    {"SameTableInsideAndOutside", "SELECT id FROM users WHERE age = (SELECT max(age) FROM users)",
     true},
    // a famous trap: users has no user_id, so the inner one is orders.user_id from outside
    {"ForgottenColumnBindsOutside",
     "SELECT user_id FROM orders WHERE user_id IN (SELECT user_id FROM users)", true},
    {"SubqueryDoesNotLeakIntoNextOne",
     "SELECT id FROM users WHERE EXISTS (SELECT 1 FROM orders o) "
     "AND EXISTS (SELECT 1 FROM users v WHERE o.id = 1)",
     false, ""},

    {"MissingInnerColumn", "SELECT id FROM users WHERE EXISTS (SELECT nope FROM orders)", false,
     "does not exist"},
    {"MissingInnerTable", "SELECT id FROM users WHERE EXISTS (SELECT 1 FROM nope)", false,
     "does not exist"},
    {"InnerTableUsedOutside",
     "SELECT o.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)", false,
     ""},
    {"AmbiguousInside",
     "SELECT id FROM users WHERE EXISTS (SELECT 1 FROM orders a, orders b WHERE total = 1)", false,
     ""},
    {"AmbiguousOutside",
     "SELECT 1 FROM users a, users b WHERE EXISTS (SELECT 1 FROM orders WHERE age = 1)", false, ""},
    {"StarWithoutTableInside", "SELECT id FROM users WHERE EXISTS (SELECT *)", false,
     "SELECT * with no tables specified is not valid"},

    {"ScalarWithTwoColumns", "SELECT id FROM users WHERE age > (SELECT id, total FROM orders)",
     false, "must return only one column"},
    {"ScalarWithTwoColumnsInSelectList", "SELECT (SELECT id, total FROM orders) FROM users", false,
     "must return only one column"},
    // * is one item before binding and four columns after it
    {"ScalarStar", "SELECT id FROM users WHERE age = (SELECT * FROM orders)", false,
     "must return only one column"},
    {"ScalarWithTwoColumnsInInList",
     "SELECT id FROM users WHERE id IN (1, (SELECT id, total FROM orders))", false,
     "must return only one column"},
    {"ScalarWithTwoColumnsLeftOfIn",
     "SELECT id FROM users WHERE (SELECT id, total FROM orders) IN (SELECT id FROM orders)", false,
     "must return only one column"},
    {"ScalarWithTwoColumnsBothSides",
     "SELECT id FROM users WHERE (SELECT id, total FROM orders) IN (SELECT id, total FROM orders)",
     false, "must return only one column"},
    {"ScalarWithTwoColumnsInCase",
     "SELECT CASE WHEN active THEN (SELECT id, total FROM orders) END FROM users", false,
     "must return only one column"},
    {"InWithTwoColumns", "SELECT id FROM users WHERE id IN (SELECT id, total FROM orders)", false,
     "too many columns"},
    {"InStar", "SELECT id FROM users WHERE id IN (SELECT * FROM orders)", false,
     "too many columns"},
    {"NotInWithTwoColumns", "SELECT id FROM users WHERE id NOT IN (SELECT id, total FROM orders)",
     false, "too many columns"},

    {"InWrongType", "SELECT id FROM users WHERE id IN (SELECT note FROM orders)", false,
     "cannot compare"},
    {"NotInWrongType", "SELECT id FROM users WHERE id NOT IN (SELECT note FROM orders)", false,
     "cannot compare"},
    // IN binds tighter than >, so this is id > (1 IN (...)): an int and a boolean
    {"InBeforeComparison", "SELECT id FROM users WHERE id > 1 IN (SELECT total FROM orders)", false,
     ""},
    {"ScalarWrongType", "SELECT id FROM users WHERE age = (SELECT max(note) FROM orders)", false,
     ""},
    {"ScalarWrongTypeOnTheLeft", "SELECT id FROM users WHERE (SELECT max(note) FROM orders) = age",
     false, ""},
    {"ScalarWrongTypeInArithmetic", "SELECT 1 + (SELECT max(note) FROM orders)", false, ""},
    {"ScalarWrongTypeInCoalesce", "SELECT COALESCE(age, (SELECT max(note) FROM orders)) FROM users",
     false, ""},
    {"ScalarIntAsCondition", "SELECT id FROM users WHERE (SELECT max(total) FROM orders)", false,
     ""},
    {"SubqueryIntInAnd", "SELECT id FROM users WHERE active AND (SELECT max(id) FROM users)", false,
     ""},
    {"InQuotedText", "SELECT id FROM users WHERE 'x' IN (SELECT total FROM orders)", false, ""},
};
INSTANTIATE_TEST_SUITE_P(Subqueries, BinderSelectTest, ::testing::ValuesIn(kSubqueryCases),
                         CaseName);

// (a, b) IN (SELECT ...)
const SelectCase kRowCases[] = {
    {"Row", "SELECT id FROM users WHERE (id, age) IN (SELECT user_id, total FROM orders)", true},
    {"RowKeyword", "SELECT id FROM users WHERE ROW(id, age) IN (SELECT user_id, total FROM orders)",
     true},
    {"RowOfOne", "SELECT id FROM users WHERE ROW(id) IN (SELECT user_id FROM orders)", true},
    {"ParenthesesAreNotARow", "SELECT id FROM users WHERE (id) IN (SELECT user_id FROM orders)",
     true},
    {"NotIn", "SELECT id FROM users WHERE (id, age) NOT IN (SELECT user_id, total FROM orders)",
     true},
    {"EqualsAny", "SELECT id FROM users WHERE (id, age) = ANY (SELECT user_id, total FROM orders)",
     true},
    // the fields of a row don't need one common type
    {"MixedTypes", "SELECT id FROM users WHERE (id, name) IN (SELECT user_id, note FROM orders)",
     true},
    {"MixedTypesWithBoolean",
     "SELECT 1 FROM users WHERE (id, name, active) IN (SELECT id, name, active FROM users)", true},
    {"IntAndBigInt",
     "SELECT id FROM users WHERE (id, age) IN (SELECT user_id::bigint, total FROM orders)", true},
    {"NullField", "SELECT id FROM users WHERE (id, NULL) IN (SELECT user_id, total FROM orders)",
     true},
    {"ConstantField", "SELECT id FROM users WHERE (id, 5) IN (SELECT user_id, total FROM orders)",
     true},
    {"ExpressionFields",
     "SELECT id FROM users WHERE (id + 1, age * 2) IN (SELECT user_id, total FROM orders)", true},
    {"SubqueryField",
     "SELECT id FROM users WHERE (id, (SELECT max(total) FROM orders)) IN "
     "(SELECT user_id, total FROM orders)",
     true},
    {"Star",
     "SELECT id FROM users WHERE (id, age) IN (SELECT * FROM (SELECT user_id, total FROM orders) "
     "r)",
     true},
    {"Correlated",
     "SELECT id FROM users u WHERE (id, age) IN "
     "(SELECT user_id, total FROM orders o WHERE o.note = u.name)",
     true},
    {"InSelectList", "SELECT (id, age) IN (SELECT user_id, total FROM orders) FROM users", true},
    {"InAnd",
     "SELECT id FROM users WHERE active AND (id, name) IN (SELECT user_id, note FROM orders)",
     true},
    {"InOn",
     "SELECT 1 FROM users u JOIN orders o ON (u.id, o.total) IN (SELECT user_id, total FROM "
     "orders)",
     true},
    {"InHaving",
     "SELECT age FROM users GROUP BY age "
     "HAVING (age, count(*)) IN (SELECT user_id, total FROM orders)",
     true},

    {"TooFew", "SELECT id FROM users WHERE (id, age) IN (SELECT user_id FROM orders)", false,
     "too few columns"},
    {"TooMany", "SELECT id FROM users WHERE (id, age) IN (SELECT id, user_id, total FROM orders)",
     false, "too many columns"},
    {"StarTooMany", "SELECT id FROM users WHERE (id, age) IN (SELECT * FROM orders)", false,
     "too many columns"},
    {"RowOfOneTooMany", "SELECT id FROM users WHERE ROW(id) IN (SELECT user_id, total FROM orders)",
     false, "too many columns"},
    {"FirstFieldWrongType",
     "SELECT id FROM users WHERE (name, age) IN (SELECT user_id, total FROM orders)", false,
     "cannot compare"},
    {"LastFieldWrongType",
     "SELECT id FROM users WHERE (id, name) IN (SELECT user_id, total FROM orders)", false,
     "cannot compare"},
    {"FieldsInWrongOrder",
     "SELECT id FROM users WHERE (id, name) IN (SELECT note, user_id FROM orders)", false,
     "cannot compare"},
    {"MissingColumnInRow",
     "SELECT id FROM users WHERE (id, nope) IN (SELECT user_id, total FROM orders)", false,
     "does not exist"},
    {"UngroupedColumnInRow",
     "SELECT age FROM users GROUP BY age HAVING (age, id) IN (SELECT user_id, total FROM orders)",
     false, "must appear in the GROUP BY clause"},
    {"SubqueryFieldWithTwoColumns",
     "SELECT id FROM users WHERE (id, (SELECT id, total FROM orders)) IN "
     "(SELECT user_id, total FROM orders)",
     false, "must return only one column"},
};
INSTANTIATE_TEST_SUITE_P(Rows, BinderSelectTest, ::testing::ValuesIn(kRowCases), CaseName);

// -------------------------------------------------------------------------
// Unsupported: valid in Postgres, must be an error here
// -------------------------------------------------------------------------

const SelectCase kUnsupportedCases[] = {
    {"Union", "SELECT id FROM users UNION SELECT id FROM orders", false,
     "unsupported set operation"},
    {"UnionAll", "SELECT id FROM users UNION ALL SELECT id FROM orders", false,
     "unsupported set operation"},
    {"Intersect", "SELECT id FROM users INTERSECT SELECT id FROM orders", false,
     "unsupported set operation"},
    {"Except", "SELECT id FROM users EXCEPT SELECT id FROM orders", false,
     "unsupported set operation"},
    {"UnionInSubquery",
     "SELECT id FROM users WHERE id IN (SELECT id FROM users UNION SELECT id FROM orders)", false,
     "unsupported set operation"},
    {"UnionInFrom", "SELECT * FROM (SELECT id FROM users UNION SELECT id FROM orders) r", false,
     "unsupported set operation"},
    {"Values", "VALUES (1, 2), (3, 4)", false, ""},
    {"ValuesInFrom", "SELECT * FROM (VALUES (1, 2), (3, 4)) r", false, ""},
    {"InValues", "SELECT id FROM users WHERE id IN (VALUES (1), (2))", false, ""},
    {"NoColumns", "SELECT FROM users", false, ""},
    {"ExistsNoColumns", "SELECT id FROM users WHERE EXISTS (SELECT FROM orders)", false, ""},
    {"DistinctOn", "SELECT DISTINCT ON (age) id FROM users", false, "DISTINCT ON is not supported"},

    {"NaturalJoin", "SELECT 1 FROM users NATURAL JOIN orders", false,
     "NATURAL JOIN is not supported"},
    {"JoinUsing", "SELECT 1 FROM users JOIN orders USING (id)", false, "USING is not supported"},
    {"FunctionInFrom", "SELECT * FROM generate_series(1, 3)", false, "FROM item type"},
    {"TableSample", "SELECT id FROM users TABLESAMPLE SYSTEM (10)", false, "FROM item type"},
    {"JoinAlias", "SELECT j.total FROM (users u JOIN orders o ON TRUE) AS j", false, ""},

    {"GreaterThanAny", "SELECT id FROM users WHERE id > ANY (SELECT total FROM orders)", false,
     "only IN and = ANY are supported"},
    {"NotEqualAny", "SELECT id FROM users WHERE id <> ANY (SELECT total FROM orders)", false,
     "only IN and = ANY are supported"},
    {"EqualsAll", "SELECT id FROM users WHERE id = ALL (SELECT total FROM orders)", false,
     "unsupported sublink type"},
    {"NotEqualAll", "SELECT id FROM users WHERE id <> ALL (SELECT total FROM orders)", false,
     "unsupported sublink type"},
    {"ArraySubquery", "SELECT ARRAY(SELECT id FROM users)", false, "unsupported sublink type"},
    {"AnyArray", "SELECT id FROM users WHERE id = ANY ('{1,2}')", false, "A_Expr kind"},

    // rows anywhere except left of IN (SELECT ...)
    {"RowInList", "SELECT id FROM users WHERE (id, age) IN ((1, 2), (3, 4))", false, ""},
    {"RowEquals", "SELECT id FROM users WHERE (id, age) = (1, 2)", false, ""},
    {"RowLess", "SELECT id FROM users WHERE (id, age) < (1, 2)", false, ""},
    {"RowEqualsSubquery",
     "SELECT id FROM users WHERE (id, age) = (SELECT user_id, total FROM orders)", false, ""},
    {"RowIsNull", "SELECT id FROM users WHERE (id, age) IS NULL", false, ""},
    {"RowInSelectList", "SELECT (id, age) FROM users", false, ""},
    {"RowInCount", "SELECT count(DISTINCT (id, age)) FROM users", false, ""},
    {"RowInGroupBy", "SELECT id, age FROM users GROUP BY (id, age)", false, ""},
    {"RowInOrderBy", "SELECT id FROM users ORDER BY (id, age)", false, ""},
    {"WholeTableAsRow", "SELECT users FROM users", false, ""},

    {"GroupingSets", "SELECT age FROM users GROUP BY GROUPING SETS ((age), ())", false, ""},
    {"Rollup", "SELECT age FROM users GROUP BY ROLLUP (age)", false, ""},
    {"Cube", "SELECT age FROM users GROUP BY CUBE (age)", false, ""},
    {"EmptyGroupBy", "SELECT count(*) FROM users GROUP BY ()", false, ""},

    {"NullsFirst", "SELECT id FROM users ORDER BY age NULLS FIRST", false, "not supported"},
    {"FetchWithTies", "SELECT id FROM users ORDER BY id FETCH FIRST 5 ROWS WITH TIES", false,
     "not supported"},
    {"OrderByUsing", "SELECT id FROM users ORDER BY id USING <", false, "sort direction"},

    {"IsTrue", "SELECT id FROM users WHERE active IS TRUE", false, ""},
    {"IsNotFalse", "SELECT id FROM users WHERE active IS NOT FALSE", false, ""},
    {"IsUnknown", "SELECT id FROM users WHERE active IS UNKNOWN", false, ""},
    {"ILike", "SELECT id FROM users WHERE name ILIKE 'a%'", false, "A_Expr kind"},
    {"SimilarTo", "SELECT id FROM users WHERE name SIMILAR TO 'a%'", false, "A_Expr kind"},
    {"LikeEscape", "SELECT id FROM users WHERE name LIKE 'a!%' ESCAPE '!'", false, ""},
    {"BetweenSymmetric", "SELECT id FROM users WHERE age BETWEEN SYMMETRIC 5 AND 1", false,
     "A_Expr kind"},
    {"Power", "SELECT age ^ 2 FROM users", false, ""},
    {"BitwiseAnd", "SELECT age & 1 FROM users", false, ""},
    {"PrefixAbsolute", "SELECT @ age FROM users", false, "prefix operator"},
    {"RegexMatch", "SELECT id FROM users WHERE name ~ '^A'", false, ""},
    {"Greatest", "SELECT GREATEST(id, age) FROM users", false, ""},
    {"Array", "SELECT ARRAY[1, 2]", false, ""},
    {"Subscript", "SELECT (ARRAY[1, 2])[1]", false, ""},
    {"Collate", "SELECT name COLLATE \"C\" FROM users", false, ""},
    {"CurrentDate", "SELECT CURRENT_DATE", false, ""},
    {"BuiltInFunction", "SELECT lower(name) FROM users", false, "does not exist"},
    {"WindowFunction", "SELECT row_number() OVER () FROM users", false, ""},
    // schema.table.column: must not be read as table.column
    {"ThreePartColumn", "SELECT main.users.id FROM main.users", false, ""},
    // the whole row as one value
    {"CountTableStar", "SELECT count(u.*) FROM users u", false, ""},
    {"TableStarIsNull", "SELECT u.* IS NULL FROM users u", false, ""},
};
INSTANTIATE_TEST_SUITE_P(Unsupported, BinderSelectTest, ::testing::ValuesIn(kUnsupportedCases),
                         CaseName);

// -------------------------------------------------------------------------
// Different from Postgres on purpose
// -------------------------------------------------------------------------

const SelectCase kDb7ChoicesCases[] = {
    // a subquery in FROM sees the tables before it even without LATERAL
    {"ReadsTableNextToIt",
     "SELECT 1 FROM users u, (SELECT total FROM orders o WHERE o.user_id = u.id) r", true},
    {"JoinedSubqueryReadsLeftSide",
     "SELECT 1 FROM users u JOIN (SELECT total FROM orders o WHERE o.user_id = u.id) r ON TRUE",
     true},
    // Postgres made the alias optional in version 16
    {"DerivedTableNeedsAlias", "SELECT id FROM (SELECT id FROM users)", false, "Alias not found"},
    // names ignore case even in quotes
    {"QuotedColumnIgnoresCase", "SELECT \"ID\" FROM users", true},
    {"QuotedTableIgnoresCase", "SELECT id FROM \"USERS\"", true},
    // DECIMAL is limited to 38 digits
    {"DecimalPrecisionAbove38", "SELECT 1::decimal(39)", false, "precision"},
    {"DecimalScaleAbovePrecision", "SELECT 1::decimal(5, 10)", false, "precision"},
    // Two subqueries never count as the same expression, even with the same text. ORDER BY 1 works.
    {"DistinctOrderBySameSubquery",
     "SELECT DISTINCT (SELECT max(id) FROM orders) FROM users "
     "ORDER BY (SELECT max(id) FROM orders)",
     false, "must appear in select list"},
    // Postgres rounds these to an integer
    {"LimitDecimal", "SELECT id FROM users LIMIT 2.5", false, ""},
    {"LimitAverage", "SELECT id FROM users LIMIT (SELECT avg(id) FROM users)", false,
     "must be an integer"},
    // DECIMAL is stored in 64 bits, which is 18 digits. This needs 19 for the BIGINT and 10 more.
    {"ComparisonNeeds29Digits", "SELECT id FROM users WHERE age::bigint = 1::decimal(18, 10)",
     false, "not supported yet"},
};
INSTANTIATE_TEST_SUITE_P(Db7Choices, BinderSelectTest, ::testing::ValuesIn(kDb7ChoicesCases),
                         CaseName);

// -------------------------------------------------------------------------
// Gaps: follows Postgres, probably not implemented yet
// -------------------------------------------------------------------------

// These belong in Unsupported/, but PostgresParser ignores the unusual part instead of throwing, so
// the query runs and means something else.
const SelectCase kIgnoredCases[] = {
    {"WindowOverAggregate", "SELECT sum(age) OVER (PARTITION BY name) FROM users", false, ""},
    {"AggregateFilter", "SELECT count(*) FILTER (WHERE age > 1) FROM users", false, ""},
    {"ForUpdate", "SELECT id FROM users FOR UPDATE", false, ""},
    {"SelectInto", "SELECT id INTO new_table FROM users", false, ""},
    {"ArrayType", "SELECT NULL::int[]", false, ""},
};
INSTANTIATE_TEST_SUITE_P(GapsIgnored, BinderSelectTest, ::testing::ValuesIn(kIgnoredCases),
                         CaseName);

const SelectCase kGapCases[] = {
    // r(x) renames the columns, so r.x exists and r.id doesn't
    {"TableColumnAliases", "SELECT u.a, u.b FROM users AS u(a, b)", true},
    {"TableColumnAliasesHideNames", "SELECT u.id FROM users AS u(a)", false, ""},
    {"SubqueryColumnAliases", "SELECT r.x FROM (SELECT id FROM users) AS r(x)", true},
    {"SubqueryColumnAliasesHideNames", "SELECT r.id FROM (SELECT id FROM users) AS r(x)", false,
     ""},
    // j hides u and o
    {"JoinAliasHidesTables", "SELECT u.name FROM (users u JOIN orders o ON TRUE) AS j", false, ""},
    // ValueTransform: std::stoll throws out_of_range; Postgres makes this a numeric
    {"IntegerAboveBigInt", "SELECT 9223372036854775808", true},
    // ColumnDefinition only looks at the last part of nope.int4
    {"CastTypeInMissingSchema", "SELECT 1::nope.int4", false, ""},

    // GROUP BY understands positions and aliases, like ORDER BY
    {"GroupByPosition", "SELECT age, count(*) FROM users GROUP BY 1", true},
    {"GroupByPositionTooLarge", "SELECT age FROM users GROUP BY 2", false, "not in select list"},
    {"GroupByAlias", "SELECT age + 1 AS x, count(*) FROM users GROUP BY x", true},
    // unlike ORDER BY, a table column wins over an alias, so this groups by users.name
    {"GroupByColumnWinsOverAlias", "SELECT age AS name FROM users GROUP BY name", false,
     "must appear in the GROUP BY clause"},

    // a quoted constant takes the type of the subquery's column
    {"InQuotedInt", "SELECT id FROM users WHERE '5' IN (SELECT total FROM orders)", true},
    {"RowQuotedInt", "SELECT id FROM users WHERE (id, '5') IN (SELECT user_id, total FROM orders)",
     true},

    {"UnaryPlusText", "SELECT +name FROM users", false, ""},

    // * of a table of the outer query
    {"OuterStarInSubquery", "SELECT id FROM users u WHERE EXISTS (SELECT u.* FROM orders)", true},
    // the same subquery as in GROUP BY, although it reads a column that isn't grouped
    {"SelectsSubqueryKey",
     "SELECT (SELECT max(o.total) FROM orders o WHERE o.user_id = u.id), count(*) FROM users u "
     "GROUP BY (SELECT max(o.total) FROM orders o WHERE o.user_id = u.id)",
     true},

    // casts that are done while binding
    {"CastDecimalToInt", "SELECT 1.5::int", true},
    {"CastIntToText", "SELECT 5::text", true},
    {"CastBooleanToInt", "SELECT TRUE::int", true},
    {"CastIntToBoolean", "SELECT 1::boolean", true},
    // boolean only casts to int and text
    {"CastBooleanToBigInt", "SELECT active::bigint FROM users", false, ""},
};
INSTANTIATE_TEST_SUITE_P(Gaps, BinderSelectTest, ::testing::ValuesIn(kGapCases), CaseName);

// -------------------------------------------------------------------------
// Queries that can hit an assert
// -------------------------------------------------------------------------

// OperatorExpression::DeriveReturnValueType asserts that operands are numbers, but UnifyOperands
// only checks that they are the same type. A failed assert would end the whole test run (and the
// server), so each query runs in a child process: exit code 0 = bound, 1 = threw, else = crashed.
class BinderDeathTest : public BinderSelectTest {
protected:
  static void BindAndExit(const char *sql) {
    prctl(PR_SET_DUMPABLE, 0); // no core dump if it crashes: writing one takes seconds
    try {
      Bind(sql);
    } catch (const std::exception &e) {
      std::fprintf(stderr, "%s\n", e.what());
      std::_Exit(1);
    }
    std::_Exit(0);
  }
};

TEST_P(BinderDeathTest, DoesNotCrash) {
  const auto &c = GetParam();
  EXPECT_EXIT(BindAndExit(c.sql), ::testing::ExitedWithCode(c.valid ? 0 : 1), c.error);
}

const SelectCase kCrashCases[] = {
    {"Concat", "SELECT name || 'x' FROM users", true},
    {"ConcatColumns", "SELECT name || name FROM users", true},
    {"ConcatConstants", "SELECT 'a' || 'b'", true},
    {"ConcatInWhere", "SELECT id FROM users WHERE name || 'x' = 'ax'", true},
    {"TextPlusText", "SELECT name + name FROM users", false},
    {"QuotedPlusQuoted", "SELECT 'a' + 'b'", false},
    {"TextMinusQuoted", "SELECT name - 'x' FROM users", false},
    {"BooleanPlusBoolean", "SELECT active + active FROM users", false},
    {"BooleanPlusInt", "SELECT active + 1 FROM users", false},
    {"BooleanTimesComparison", "SELECT active * (age > 1) FROM users", false},
    {"NullPlusNull", "SELECT NULL + NULL", false},
    {"MinusText", "SELECT -name FROM users", false},
    {"MinusBoolean", "SELECT -active FROM users", false},
    {"MinusNull", "SELECT -NULL", false},
    {"MinusQuoted", "SELECT -'x'", false},
    {"MinusTextSubquery", "SELECT -(SELECT max(name) FROM users)", false},
    {"MinusCase", "SELECT -(CASE WHEN active THEN age END) FROM users", true},
    {"CasePlusCase",
     "SELECT CASE WHEN active THEN age END + CASE WHEN active THEN id END FROM users", true},
    {"ConcatInGroupBy", "SELECT name || 'x' FROM users GROUP BY name || 'x'", true},
    {"SumOfText", "SELECT sum(name) FROM users", false},
    {"SumOfBoolean", "SELECT sum(active) FROM users", false},
    {"SumOfNull", "SELECT sum(NULL) FROM users", false},
    {"AvgOfText", "SELECT avg(name) FROM users", false},
    {"MaxOfBoolean", "SELECT max(active) FROM users", false},
    {"SumOfCaseColumn", "SELECT sum(CASE WHEN active THEN age END) FROM users", true},
    // only count can take a star
    {"SumStar", "SELECT sum(*) FROM users", false},
    {"MaxStar", "SELECT max(*) FROM users", false},
    // The 99999999999 wraps the other side in a cast, which copies it. Copy() must handle
    // everything that can be missing from a subquery or a CASE...
    {"CopySubqueryWithoutFrom", "SELECT 1 + (SELECT 1) = 99999999999", true},
    {"CopySubquery", "SELECT 1 + (SELECT max(id) FROM users) = 99999999999", true},
    {"CopyCaseWithoutElse", "SELECT id FROM users WHERE CASE WHEN active THEN 1 END = 99999999999",
     true},
    {"CopyDerivedTableWithoutFrom", "SELECT 1 + (SELECT r.x FROM (SELECT 1 AS x) r) = 99999999999",
     true},
    // ...and keep everything that can be there
    {"CopyDerivedTable",
     "SELECT 1 + (SELECT max(r.id) FROM (SELECT id FROM users) r) = 99999999999", true},
    {"CopyJoin",
     "SELECT 1 + (SELECT max(u.id) FROM users u JOIN orders o ON o.user_id = u.id) = 99999999999",
     true},
    {"CopyTableList", "SELECT 1 + (SELECT max(u.id) FROM users u, orders o) = 99999999999", true},
    {"CopyGroupByAndHaving",
     "SELECT 1 + (SELECT age FROM users GROUP BY age HAVING count(*) > 1) = 99999999999", true},
    {"CopyOrderByAndLimit",
     "SELECT 1 + (SELECT age FROM users ORDER BY id DESC LIMIT 1 OFFSET 1) = 99999999999", true},
    {"CopyFullSubquery",
     "SELECT 1 + (SELECT DISTINCT u.age FROM users u JOIN orders o ON o.user_id = u.id, "
     "(SELECT 1 AS x) r WHERE u.id > 1 GROUP BY u.age HAVING count(*) > 1 ORDER BY 1 LIMIT 1 "
     "OFFSET 1) = 99999999999",
     true},
    {"CopyExists", "SELECT CASE WHEN EXISTS (SELECT 1) THEN 1 ELSE 2 END = 99999999999", true},
    {"CopyNestedSubquery", "SELECT 1 + (SELECT (SELECT 1) + 1) = 99999999999", true},

    // keys are compared with ==, which must handle the same missing parts
    {"GroupBySubquery", "SELECT (SELECT 1), count(*) FROM users GROUP BY (SELECT 1)", true},
    {"GroupByCaseWithoutElse",
     "SELECT CASE WHEN active THEN age END FROM users GROUP BY CASE WHEN active THEN age END",
     true},
    {"GroupByExists",
     "SELECT count(*) FROM users GROUP BY EXISTS (SELECT 1 FROM orders ORDER BY id)", true},

    // Bind() passes no parameters
    {"ParameterWithoutValue", "SELECT id FROM users WHERE id = $1", false},
    {"ParameterZero", "SELECT id FROM users WHERE id = $0", false},

    // not supported, but that has to be an error and not DB7_UNIMPLEMENTED()
    {"With", "WITH x AS (SELECT 1) SELECT * FROM x", false},
    {"WithRecursive", "WITH RECURSIVE x AS (SELECT 1) SELECT * FROM x", false},
    {"DateConstant", "SELECT '2020-01-01'::date", false},
    {"TimestampConstant", "SELECT '2020-01-01 10:00'::timestamp", false},
};
INSTANTIATE_TEST_SUITE_P(Crash, BinderDeathTest, ::testing::ValuesIn(kCrashCases), CaseName);

// -------------------------------------------------------------------------
// Syntax errors: the parser must throw, not crash or return half a tree
// -------------------------------------------------------------------------

class ParserErrorTest : public ::testing::TestWithParam<SelectCase> {};

TEST_P(ParserErrorTest, Throws) {
  EXPECT_THROW(parser::PostgresParser::BuildParseTree(GetParam().sql), std::exception)
      << GetParam().sql;
}

const SelectCase kSyntaxErrorCases[] = {
    {"Misspelled", "SELEC id FROM users", false},
    {"OnlyAWord", "hello", false},
    {"TrailingComma", "SELECT id, FROM users", false},
    {"LeadingComma", "SELECT , id FROM users", false},
    {"MissingTableName", "SELECT id FROM", false},
    {"MissingFrom", "SELECT id WHERE id = 1 FROM users", false},
    {"MissingCondition", "SELECT id FROM users WHERE", false},
    {"MissingOperand", "SELECT id FROM users WHERE id =", false},
    {"MissingLeftOperand", "SELECT id FROM users WHERE = 1", false},
    {"DanglingAnd", "SELECT id FROM users WHERE id = 1 AND", false},
    {"DoubleWhere", "SELECT id FROM users WHERE id = 1 WHERE id = 2", false},
    {"UnclosedParenthesis", "SELECT (id FROM users", false},
    {"ExtraParenthesis", "SELECT id) FROM users", false},
    {"EmptyParentheses", "SELECT () FROM users", false},
    {"UnclosedString", "SELECT 'abc", false},
    {"UnclosedQuotedName", "SELECT \"id FROM users", false},
    {"EmptyQuotedName", "SELECT \"\" FROM users", false},
    {"UnclosedComment", "SELECT id /* comment FROM users", false},
    {"UnclosedDollarString", "SELECT $$abc", false},
    {"NumberThenLetters", "SELECT 1abc", false},
    {"KeywordAsColumn", "SELECT select FROM users", false},
    {"KeywordAsTable", "SELECT id FROM where", false},
    {"GroupWithoutBy", "SELECT id FROM users GROUP id", false},
    {"OrderByNothing", "SELECT id FROM users ORDER BY", false},
    {"OrderByBeforeGroupBy", "SELECT age FROM users ORDER BY age GROUP BY age", false},
    {"HavingBeforeGroupBy", "SELECT age FROM users HAVING age > 1 GROUP BY age", false},
    {"WhereAfterGroupBy", "SELECT age FROM users GROUP BY age WHERE age > 1", false},
    {"LimitTwice", "SELECT id FROM users LIMIT 1 LIMIT 2", false},
    {"JoinWithoutOn", "SELECT 1 FROM users u JOIN orders o", false},
    {"LeftJoinWithoutOn", "SELECT 1 FROM users u LEFT JOIN orders o WHERE TRUE", false},
    {"CrossJoinWithOn", "SELECT 1 FROM users u CROSS JOIN orders o ON TRUE", false},
    {"OnWithoutJoin", "SELECT 1 FROM users u ON u.id = 1", false},
    {"EmptyInList", "SELECT id FROM users WHERE id IN ()", false},
    {"InWithoutParentheses", "SELECT id FROM users WHERE id IN 1", false},
    {"BetweenWithoutAnd", "SELECT id FROM users WHERE id BETWEEN 1", false},
    {"ChainedComparison", "SELECT id FROM users WHERE 1 < id < 5", false},
    {"DoubleEqualsNot", "SELECT id FROM users WHERE id IS = 1", false},
    {"CaseWithoutEnd", "SELECT CASE WHEN active THEN 1 FROM users", false},
    {"CaseWithoutWhen", "SELECT CASE ELSE 1 END", false},
    {"CountDistinctStar", "SELECT count(DISTINCT *) FROM users", false},
    {"StarInExpression", "SELECT * + 1 FROM users", false},
    {"StarWithAlias", "SELECT * AS x FROM users", false},
    {"SubqueryWithoutParentheses", "SELECT id FROM users WHERE id = SELECT 1", false},
    {"ExistsWithoutSubquery", "SELECT id FROM users WHERE EXISTS (id)", false},
    {"CastWithoutType", "SELECT CAST(id AS) FROM users", false},
    {"SecondStatementBroken", "SELECT 1; SELECT FROM WHERE", false},
};
INSTANTIATE_TEST_SUITE_P(Syntax, ParserErrorTest, ::testing::ValuesIn(kSyntaxErrorCases), CaseName);

TEST(ParserTest, EmptyInputHasNoStatements) {
  for (const char *sql : {"", " \n\t", ";", ";;;", "-- comment", "/* comment */"}) {
    EXPECT_EQ(parser::PostgresParser::BuildParseTree(sql)->GetStatements().size(), 0u)
        << "sql: '" << sql << "'";
  }
}

TEST(ParserTest, SeveralStatements) {
  const auto result = parser::PostgresParser::BuildParseTree("SELECT 1; ; SELECT ';'; SELECT 3");
  EXPECT_EQ(result->GetStatements().size(), 3u);
}

// The parser allocates in a Postgres memory context: an error must not break the next query.
TEST(ParserTest, WorksAfterAnError) {
  for (int i = 0; i < 100; i++) {
    EXPECT_THROW(parser::PostgresParser::BuildParseTree("SELECT FROM WHERE"), std::exception);
    EXPECT_THROW(parser::PostgresParser::BuildParseTree("SELECT id FROM a UNION SELECT id FROM b"),
                 std::exception);
    EXPECT_EQ(parser::PostgresParser::BuildParseTree("SELECT 1")->GetStatements().size(), 1u);
  }
}

// =========================================================================
// WHAT THE PARSER AND BINDER BUILD
// =========================================================================

using Expr = ManagedPointer<parser::AbstractExpression>;
using Select = ManagedPointer<parser::SelectStatement>;

const char *TypeText(const SqlType &type) {
  switch (type.GetTypeId()) {
  case SqlTypeId::Invalid: return "invalid";
  case SqlTypeId::Unknown: return "unknown";
  case SqlTypeId::Boolean: return "bool";
  case SqlTypeId::TinyInt: return "tinyint";
  case SqlTypeId::SmallInt: return "smallint";
  case SqlTypeId::Integer: return "int";
  case SqlTypeId::BigInt: return "bigint";
  case SqlTypeId::Decimal: return "decimal";
  case SqlTypeId::Double: return "double";
  case SqlTypeId::Varchar: return "text";
  default: return "other";
  }
}

const char *OperatorText(const parser::ExpressionType type) {
  switch (type) {
  case parser::ExpressionType::OPERATOR_UNARY_MINUS: return "neg";
  case parser::ExpressionType::OPERATOR_PLUS: return "+";
  case parser::ExpressionType::OPERATOR_MINUS: return "-";
  case parser::ExpressionType::OPERATOR_MULTIPLY: return "*";
  case parser::ExpressionType::OPERATOR_DIVIDE: return "/";
  case parser::ExpressionType::OPERATOR_MOD: return "%";
  case parser::ExpressionType::OPERATOR_CONCAT: return "||";
  case parser::ExpressionType::OPERATOR_NOT: return "not";
  case parser::ExpressionType::OPERATOR_IS_NULL: return "isnull";
  case parser::ExpressionType::OPERATOR_IS_NOT_NULL: return "notnull";
  case parser::ExpressionType::OPERATOR_EXISTS: return "exists";
  case parser::ExpressionType::OPERATOR_NULL_IF: return "nullif";
  case parser::ExpressionType::OPERATOR_COALESCE: return "coalesce";
  case parser::ExpressionType::OPERATOR_ROW: return "row";
  case parser::ExpressionType::COMPARE_EQUAL: return "=";
  case parser::ExpressionType::COMPARE_NOT_EQUAL: return "<>";
  case parser::ExpressionType::COMPARE_LESS_THAN: return "<";
  case parser::ExpressionType::COMPARE_GREATER_THAN: return ">";
  case parser::ExpressionType::COMPARE_LESS_THAN_OR_EQUAL_TO: return "<=";
  case parser::ExpressionType::COMPARE_GREATER_THAN_OR_EQUAL_TO: return ">=";
  case parser::ExpressionType::COMPARE_LIKE: return "like";
  case parser::ExpressionType::COMPARE_NOT_LIKE: return "notlike";
  case parser::ExpressionType::COMPARE_IN: return "in";
  case parser::ExpressionType::COMPARE_IS_DISTINCT_FROM: return "distinct";
  case parser::ExpressionType::CONJUNCTION_AND: return "and";
  case parser::ExpressionType::CONJUNCTION_OR: return "or";
  case parser::ExpressionType::AGGREGATE_COUNT: return "count";
  case parser::ExpressionType::AGGREGATE_SUM: return "sum";
  case parser::ExpressionType::AGGREGATE_MIN: return "min";
  case parser::ExpressionType::AGGREGATE_MAX: return "max";
  case parser::ExpressionType::AGGREGATE_AVG: return "avg";
  default: return "?";
  }
}

/**
 * An expression as text, operator first: 1 + a * 2 is (+ 1 (* a 2)).
 *
 * Integers are printed by value, other constants by type: 'x' is text, 1.5 is double. A subquery
 * is <scalar ...>, <in ...> or <exists ...> with its select list.
 */
std::string Shape(const Expr expr) {
  if (expr == nullptr) return "nullptr";
  switch (expr->GetExpressionType()) {
  case parser::ExpressionType::COLUMN_VALUE:
    return std::string(expr.CastManagedPointerTo<parser::ColumnValueExpression>()
                           ->GetColumnName()
                           .GetIdentifierName());
  case parser::ExpressionType::STAR:
  case parser::ExpressionType::TABLE_STAR: return "*";
  case parser::ExpressionType::VALUE_CONSTANT: {
    const auto constant = expr.CastManagedPointerTo<parser::ConstantValueExpression>();
    if (constant->IsNull()) return "null";
    switch (constant->GetReturnValueType().GetTypeId()) {
    case SqlTypeId::TinyInt:
    case SqlTypeId::SmallInt:
    case SqlTypeId::Integer:
    case SqlTypeId::BigInt: return std::to_string(constant->GetInteger().val_);
    default: return TypeText(constant->GetReturnValueType());
    }
  }
  case parser::ExpressionType::ROW_SUBQUERY: {
    const auto subquery = expr.CastManagedPointerTo<parser::SubqueryExpression>();
    std::string out = subquery->GetKind() == parser::SubqueryKind::Scalar ? "<scalar"
                      : subquery->GetKind() == parser::SubqueryKind::In   ? "<in"
                                                                          : "<exists";
    for (const auto &column : subquery->GetSubselect()->GetSelectColumns()) {
      out += " " + Shape(column);
    }
    return out + ">";
  }
  case parser::ExpressionType::OPERATOR_CASE_EXPR: {
    const auto case_expr = expr.CastManagedPointerTo<parser::CaseExpression>();
    std::string out = "(case";
    for (size_t i = 0; i < case_expr->GetWhenClauseSize(); i++) {
      out += " " + Shape(case_expr->GetWhenClauseCondition(i));
      out += " " + Shape(case_expr->GetWhenClauseResult(i));
    }
    if (case_expr->GetDefaultClause() != nullptr) {
      out += " else " + Shape(case_expr->GetDefaultClause());
    }
    return out + ")";
  }
  default: break;
  }
  std::string out = "(";
  if (expr->GetExpressionType() == parser::ExpressionType::OPERATOR_CAST) {
    out += std::string("cast ") + TypeText(expr->GetReturnValueType());
  } else {
    out += OperatorText(expr->GetExpressionType());
  }
  for (const auto &child : expr->GetChildren()) out += " " + Shape(child);
  return out + ")";
}

// -------------------------------------------------------------------------
// Parser: precedence and rewrites
// -------------------------------------------------------------------------

class ParserShapeTest : public ::testing::TestWithParam<TextCase> {};

// Parses "SELECT <expression> FROM t" and checks the tree. Nothing is bound.
TEST_P(ParserShapeTest, HasShape) {
  const std::string sql = std::string("SELECT ") + GetParam().sql + " FROM t";
  const auto result = parser::PostgresParser::BuildParseTree(sql);
  const auto select = result->GetStatement(0).CastManagedPointerTo<parser::SelectStatement>();
  ASSERT_EQ(select->GetSelectColumns().size(), 1u);
  EXPECT_EQ(Shape(select->GetSelectColumns()[0]), GetParam().expected) << sql;
}

// a, b, c are ints and p, q, r booleans; s is text
const TextCase kShapeCases[] = {
    {"MultiplyFirst", "a + b * c", "(+ a (* b c))"},
    {"ParenthesesFirst", "(a + b) * c", "(* (+ a b) c)"},
    {"MinusFromTheLeft", "a - b - c", "(- (- a b) c)"},
    {"DivideFromTheLeft", "a / b * c", "(* (/ a b) c)"},
    {"ModLikeMultiply", "a + b % c", "(+ a (% b c))"},
    {"NegateFirst", "-a * b", "(* (neg a) b)"},
    {"NegateParentheses", "-(a + b)", "(neg (+ a b))"},
    {"NegativeConstantIsFolded", "a - -3", "(- a -3)"},
    {"NegativeConstantInProduct", "-2 * a", "(* -2 a)"},
    {"DoubleNegativeConstant", "- -5", "5"},
    {"UnaryPlusDisappears", "+a", "a"},
    {"IntMin", "-2147483648", "-2147483648"},
    {"BigIntMin", "-9223372036854775808", "-9223372036854775808"},
    {"LeadingZeros", "007", "7"},

    {"ArithmeticBeforeComparison", "a + 1 > b * 2", "(> (+ a 1) (* b 2))"},
    {"NotEqual", "a != b", "(<> a b)"},
    {"AndBeforeOr", "p OR q AND r", "(or p (and q r))"},
    {"AndBeforeOrLeft", "p AND q OR r", "(or (and p q) r)"},
    {"OrInParentheses", "(p OR q) AND r", "(and (or p q) r)"},
    {"NotBeforeAnd", "NOT p AND q", "(and (not p) q)"},
    {"NotAroundParentheses", "NOT (p AND q)", "(not (and p q))"},
    {"NotAfterComparison", "NOT a = b", "(not (= a b))"},
    {"DoubleNot", "NOT NOT p", "(not (not p))"},
    {"AndChainIsFlat", "p AND q AND r", "(and p q r)"},
    {"OrChainIsFlat", "p OR q OR r", "(or p q r)"},
    {"IsNullAfterComparison", "a = b IS NULL", "(isnull (= a b))"},
    {"IsNullAfterArithmetic", "a + b IS NOT NULL", "(notnull (+ a b))"},
    {"NotIsNull", "NOT a IS NULL", "(not (isnull a))"},

    {"Between", "a BETWEEN 1 AND 5", "(and (>= a 1) (<= a 5))"},
    {"NotBetween", "a NOT BETWEEN 1 AND 5", "(or (< a 1) (> a 5))"},
    {"BetweenExpression", "a + 1 BETWEEN b AND c", "(and (>= (+ a 1) b) (<= (+ a 1) c))"},
    {"BetweenKeepsItsAnd", "a BETWEEN 1 AND 5 AND p", "(and (and (>= a 1) (<= a 5)) p)"},
    {"NotAroundBetween", "NOT a BETWEEN 1 AND 5", "(not (and (>= a 1) (<= a 5)))"},
    {"InList", "a IN (1, 2, b)", "(in a 1 2 b)"},
    {"NotInList", "a NOT IN (1, 2)", "(not (in a 1 2))"},
    {"InListBeforeAnd", "a IN (1) AND p", "(and (in a 1) p)"},
    {"IsDistinctFrom", "a IS DISTINCT FROM b", "(distinct a b)"},
    {"IsNotDistinctFrom", "a IS NOT DISTINCT FROM NULL", "(not (distinct a null))"},
    {"Like", "s LIKE 'x%'", "(like s unknown)"},
    {"NotLike", "s NOT LIKE 'x%'", "(notlike s unknown)"},
    {"Concat", "s || 'x' || s", "(|| (|| s unknown) s)"},

    {"Constants", "COALESCE(NULL, 1, 'x', 1.5, TRUE)", "(coalesce null 1 unknown double bool)"},
    {"NullIf", "NULLIF(a, 0)", "(nullif a 0)"},
    {"CastBeforeArithmetic", "a + b::bigint", "(+ a (cast bigint b))"},
    {"CastBeforeMinus", "-a::bigint", "(neg (cast bigint a))"},
    {"CastFunctionSyntax", "CAST(a + b AS bigint)", "(cast bigint (+ a b))"},
    {"Case", "CASE WHEN p THEN 1 WHEN q THEN 2 ELSE 3 END", "(case p 1 q 2 else 3)"},
    {"CaseWithoutElse", "CASE WHEN p THEN 1 END", "(case p 1)"},
    {"CaseWithValue", "CASE a WHEN 1 THEN 'x' WHEN b THEN 'y' END",
     "(case (= a 1) unknown (= a b) unknown)"},
    {"CaseWithValueExpression", "CASE a + 1 WHEN 1 THEN 2 WHEN 3 THEN 4 END",
     "(case (= (+ a 1) 1) 2 (= (+ a 1) 3) 4)"},

    {"CountStar", "count(*)", "(count *)"},
    {"Aggregates", "sum(a) + max(b * c)", "(+ (sum a) (max (* b c)))"},

    {"Exists", "EXISTS (SELECT 1, 2)", "(exists <exists 1 2>)"},
    {"NotExists", "NOT EXISTS (SELECT 1)", "(not (exists <exists 1>))"},
    {"In", "a IN (SELECT 1)", "(in a <in 1>)"},
    {"NotIn", "a NOT IN (SELECT 1)", "(not (in a <in 1>))"},
    {"EqualsAny", "a = ANY (SELECT 1)", "(in a <in 1>)"},
    {"Scalar", "a = (SELECT 1)", "(= a <scalar 1>)"},
    // a subquery as one item of a list is a value, not the list itself
    {"InListWithSubquery", "a IN ((SELECT 1), 2)", "(in a <scalar 1> 2)"},
    {"InDoubleParentheses", "a IN ((SELECT 1))", "(in a <in 1>)"},
    {"ScalarLeftOfIn", "(SELECT 1) IN (SELECT 2)", "(in <scalar 1> <in 2>)"},
    {"RowIn", "(a, b) IN (SELECT 1, 2)", "(in (row a b) <in 1 2>)"},
    {"RowNotIn", "(a, b) NOT IN (SELECT 1, 2)", "(not (in (row a b) <in 1 2>))"},
    {"RowKeywordOfOne", "ROW(a) IN (SELECT 1)", "(in (row a) <in 1>)"},
    {"ParenthesesAreNotARow", "(a) IN (SELECT 1)", "(in a <in 1>)"},
    {"RowWithSubquery", "(a, (SELECT 1)) IN (SELECT 1, 2)", "(in (row a <scalar 1>) <in 1 2>)"},
    // BETWEEN and CASE copy their value: the copy must keep the kind
    {"BetweenCopiesSubquery", "(SELECT 1) BETWEEN 2 AND 3",
     "(and (>= <scalar 1> 2) (<= <scalar 1> 3))"},
    {"CaseCopiesIn", "CASE a IN (SELECT 1) WHEN p THEN 2 WHEN q THEN 3 END",
     "(case (= (in a <in 1>) p) 2 (= (in a <in 1>) q) 3)"},
    {"CaseCopiesExists", "CASE EXISTS (SELECT 1) WHEN p THEN 2 WHEN q THEN 3 END",
     "(case (= (exists <exists 1>) p) 2 (= (exists <exists 1>) q) 3)"},
};
INSTANTIATE_TEST_SUITE_P(Shapes, ParserShapeTest, ::testing::ValuesIn(kShapeCases), CaseName);

// -------------------------------------------------------------------------
// Binder: types of the select list
// -------------------------------------------------------------------------

std::string ColumnTypes(const Select select) {
  std::string types;
  for (const auto &column : select->GetSelectColumns()) {
    if (!types.empty()) types += " ";
    types += TypeText(column->GetReturnValueType());
  }
  return types;
}

class BinderTypeTest : public BinderSelectFixture,
                       public ::testing::WithParamInterface<TextCase> {};

// DOUBLE stands for constants with a decimal point, which are numeric in Postgres.
TEST_P(BinderTypeTest, HasTypes) {
  const auto result = Bind(GetParam().sql);
  EXPECT_EQ(ColumnTypes(GetSelect(result)), GetParam().expected) << GetParam().sql;
}

const TextCase kTypeCases[] = {
    {"Star", "SELECT * FROM users", "int text int bool"},
    {"StarOfSecondTable", "SELECT * FROM orders", "int int int text"},
    // * lists the columns of the tables in the order they are written, not by name
    {"StarOfJoin", "SELECT * FROM users u JOIN orders o ON TRUE",
     "int text int bool int int int text"},
    {"StarOfJoinSwapped", "SELECT * FROM orders a, users b", "int int int text int text int bool"},
    {"StarOfThreeTables", "SELECT * FROM orders z, users m, orders a",
     "int int int text int text int bool int int int text"},
    {"StarOfOneTable", "SELECT o.*, u.active FROM users u, orders o", "int int int text bool"},
    {"StarAroundColumns", "SELECT active, *, name FROM users", "bool int text int bool text"},
    {"StarOfSubquery", "SELECT * FROM (SELECT active, name, age FROM users) r", "bool text int"},
    {"StarOfOneSubquery", "SELECT r.* FROM users u, (SELECT note, total FROM orders) r",
     "text int"},
    {"StarOfTableThenSubquery", "SELECT o.*, r.* FROM (SELECT active FROM users) r, orders o",
     "int int int text bool"},
    {"StarKeepsUnnamedColumn", "SELECT * FROM (SELECT age + 1, name FROM users) r", "int text"},
    {"StarOfSubqueryKeepsOrder",
     "SELECT * FROM (SELECT name AS z, id AS y, active AS x, name AS w FROM users) r",
     "text int bool text"},
    {"StarOfSubqueryAndTable", "SELECT * FROM (SELECT name AS x FROM users) r, orders o",
     "text int int int text"},
    {"StarOfTableAndSubquery", "SELECT * FROM orders o, (SELECT name AS x FROM users) r",
     "int int int text text"},
    {"StarOfNestedStar", "SELECT * FROM (SELECT * FROM (SELECT name, id FROM users) a) b",
     "text int"},
    {"StarKeepsDuplicateNames",
     "SELECT * FROM (SELECT u.id, o.id, o.note AS id FROM users u, orders o) r", "int int text"},

    {"Constants", "SELECT 1, 'x', TRUE, NULL", "int text bool text"},
    {"IntLimits", "SELECT 2147483647, 2147483648, 9223372036854775807", "int bigint bigint"},
    {"Decimals", "SELECT 1.5, 1e3", "double double"},
    {"Arithmetic", "SELECT age + 1, -age, age % 2, age / 2 FROM users", "int int int int"},
    {"ArithmeticBigInt", "SELECT age + 2147483648, age::bigint * age FROM users", "bigint bigint"},
    {"ArithmeticDecimal", "SELECT age * 1.5 FROM users", "double"},
    {"ArithmeticWithNull", "SELECT age + NULL, NULL + age FROM users", "int int"},
    {"Conditions",
     "SELECT age > 1, active AND TRUE, NOT active, name IS NULL, age IN (1, 2), name LIKE 'x' "
     "FROM users",
     "bool bool bool bool bool bool"},
    {"SubqueryConditions",
     "SELECT EXISTS (SELECT 1), age IN (SELECT 1), age NOT IN (SELECT 1) FROM users",
     "bool bool bool"},
    {"RowIn", "SELECT (id, name) IN (SELECT id, name FROM users) FROM users", "bool"},
    {"Casts", "SELECT age::bigint, age::text, '5'::int, NULL::boolean FROM users",
     "bigint text int bool"},
    {"Coalesce",
     "SELECT COALESCE(name, 'x'), COALESCE(NULL, age), COALESCE(age, 99999999999) "
     "FROM users",
     "text int bigint"},
    {"NullIf", "SELECT NULLIF(name, 'x'), NULLIF(age, 0) FROM users", "text int"},
    {"MaxAndMin", "SELECT max(age), min(name) FROM users", "int text"},
    {"CaseConstants", "SELECT CASE WHEN active THEN 1 ELSE 2 END FROM users", "int"},
    {"CaseTextConstants", "SELECT CASE WHEN active THEN 'x' END FROM users", "text"},

    {"ScalarSubquery", "SELECT (SELECT max(note) FROM orders), (SELECT 1), (SELECT TRUE)",
     "text int bool"},
    {"ScalarSubqueryInExpression", "SELECT 1 + (SELECT max(total) FROM orders)", "int"},
    {"ScalarSubqueryInCoalesce", "SELECT COALESCE((SELECT max(note) FROM orders), 'x')", "text"},
    {"ScalarSubqueryBigInt", "SELECT 1 + (SELECT 2147483648)", "bigint"},
    {"ScalarSubqueryNested", "SELECT (SELECT (SELECT name FROM users LIMIT 1))", "text"},
    {"DerivedColumns", "SELECT r.y, r.x, r.x + 1 FROM (SELECT age AS x, age > 1 AS y FROM users) r",
     "bool int int"},
    {"DerivedColumnTwoLevels",
     "SELECT z FROM (SELECT y AS z FROM (SELECT name AS y FROM users) a) b", "text"},
    {"OuterColumn", "SELECT (SELECT u.name) FROM users u", "text"},
    {"CaseColumns", "SELECT CASE WHEN active THEN age ELSE 0 END FROM users", "int"},
    {"CaseTextColumn", "SELECT CASE WHEN active THEN name END FROM users", "text"},
    {"CaseNullFirst", "SELECT CASE WHEN active THEN NULL ELSE 1 END FROM users", "int"},
    {"CaseWidestType", "SELECT CASE WHEN active THEN 1 ELSE 99999999999 END FROM users", "bigint"},
    {"CaseWithoutElseInCast", "SELECT CASE WHEN active THEN age END + 99999999999 FROM users",
     "bigint"},
    // only NULLs: text, like SELECT NULL
    {"AllNull",
     "SELECT COALESCE(NULL, NULL), NULLIF(NULL, NULL), CASE WHEN TRUE THEN NULL END, NULL || NULL",
     "text text text text"},
    {"MaxOfNull", "SELECT max(NULL), min(NULL)", "text text"},
};
INSTANTIATE_TEST_SUITE_P(Types, BinderTypeTest, ::testing::ValuesIn(kTypeCases), CaseName);

const TextCase kGapTypeCases[] = {
    {"Aggregates", "SELECT count(*), sum(age), avg(age) FROM users", "bigint bigint double"},
    // the subquery is the only operand without a cast, so its own type isn't the result type
    {"CoalesceSubqueryWithBigInt", "SELECT COALESCE((SELECT max(total) FROM orders), 99999999999)",
     "bigint"},
};
INSTANTIATE_TEST_SUITE_P(GapsTypes, BinderTypeTest, ::testing::ValuesIn(kGapTypeCases), CaseName);

// -------------------------------------------------------------------------
// Binder: depth of every column
// -------------------------------------------------------------------------

void CollectColumns(Select select, std::string *out);

void CollectColumns(const Expr expr, std::string *out) {
  if (expr == nullptr) return;
  if (expr->GetExpressionType() == parser::ExpressionType::COLUMN_VALUE) {
    if (!out->empty()) *out += " ";
    *out += Shape(expr) + "@" + std::to_string(static_cast<int>(expr->GetDepth()));
  }
  for (const auto &child : expr->GetChildren()) CollectColumns(child, out);
  if (expr->GetExpressionType() == parser::ExpressionType::ROW_SUBQUERY) {
    CollectColumns(expr.CastManagedPointerTo<parser::SubqueryExpression>()->GetSubselect(), out);
  }
}

void CollectColumns(const ManagedPointer<parser::TableRef> table, std::string *out) {
  if (table->GetSelect() != nullptr) {
    CollectColumns(table->GetSelect(), out);
  } else if (table->GetJoin() != nullptr) {
    CollectColumns(table->GetJoin()->GetLeftTable(), out);
    CollectColumns(table->GetJoin()->GetRightTable(), out);
    CollectColumns(table->GetJoin()->GetJoinCondition(), out);
  } else {
    for (const auto &item : table->GetList()) CollectColumns(item, out);
  }
}

// SELECT list, FROM, WHERE, HAVING, in that order.
void CollectColumns(const Select select, std::string *out) {
  for (const auto &column : select->GetSelectColumns()) CollectColumns(column, out);
  if (select->GetSelectTable() != nullptr) CollectColumns(select->GetSelectTable(), out);
  CollectColumns(select->GetSelectCondition(), out);
  if (select->GetSelectGroupBy() != nullptr) {
    CollectColumns(select->GetSelectGroupBy()->GetHaving(), out);
  }
}

class BinderDepthTest : public BinderSelectFixture,
                        public ::testing::WithParamInterface<TextCase> {};

// column@depth, where depth 0 is the outermost query. GroupingChecker and unnesting rely on it.
TEST_P(BinderDepthTest, HasDepths) {
  const auto result = Bind(GetParam().sql);
  std::string columns;
  CollectColumns(GetSelect(result), &columns);
  EXPECT_EQ(columns, GetParam().expected) << GetParam().sql;
}

const TextCase kDepthCases[] = {
    {"NoSubquery", "SELECT name FROM users WHERE age > 1", "name@0 age@0"},
    {"Uncorrelated", "SELECT name FROM users WHERE id IN (SELECT user_id FROM orders)",
     "name@0 id@0 user_id@1"},
    {"Correlated",
     "SELECT name FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)",
     "name@0 user_id@1 id@0"},
    {"UnqualifiedOuterColumn",
     "SELECT name FROM users WHERE EXISTS (SELECT 1 FROM orders WHERE total > age)",
     "name@0 total@1 age@0"},
    {"InnerColumnWins", "SELECT name FROM users WHERE EXISTS (SELECT 1 FROM orders WHERE id = 1)",
     "name@0 id@1"},
    {"QualifiedReachesOverInner",
     "SELECT name FROM users WHERE EXISTS (SELECT 1 FROM orders WHERE users.id = id)",
     "name@0 id@0 id@1"},
    {"InnerAliasWins",
     "SELECT name FROM users u WHERE EXISTS (SELECT 1 FROM orders u WHERE u.id = 1)",
     "name@0 id@1"},
    {"SkipsALevel",
     "SELECT name FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE EXISTS "
     "(SELECT 1 FROM orders p WHERE p.user_id = u.id AND p.total > o.total))",
     "name@0 user_id@2 id@0 total@2 total@1"},
    {"NearestLevelWins",
     "SELECT name FROM users WHERE EXISTS (SELECT 1 FROM users WHERE EXISTS "
     "(SELECT 1 FROM orders WHERE total = age))",
     "name@0 total@2 age@1"},
    {"BackToOuterAfterSubquery",
     "SELECT name FROM users WHERE EXISTS (SELECT total FROM orders) AND age = 1",
     "name@0 total@1 age@0"},
    {"SubqueriesNextToEachOther",
     "SELECT name FROM users WHERE id IN (SELECT user_id FROM orders WHERE total = age) "
     "AND id IN (SELECT total FROM orders WHERE user_id = age)",
     "name@0 id@0 user_id@1 total@1 age@0 id@0 total@1 user_id@1 age@0"},
    {"InSelectList", "SELECT (SELECT max(total) FROM orders WHERE user_id = users.id) FROM users",
     "total@1 user_id@1 id@0"},
    {"InArithmetic", "SELECT age + (SELECT max(total) + age FROM orders) FROM users",
     "age@0 total@1 age@0"},
    {"InCase",
     "SELECT CASE WHEN EXISTS (SELECT 1 FROM orders WHERE user_id = users.id) THEN name "
     "ELSE (SELECT max(note) FROM orders) END FROM users",
     "user_id@1 id@0 name@0 note@1"},
    {"InHaving",
     "SELECT age FROM users GROUP BY age HAVING EXISTS (SELECT 1 FROM orders WHERE total = age)",
     "age@0 total@1 age@0"},
    {"Row", "SELECT name FROM users WHERE (id, age) IN (SELECT user_id, total FROM orders)",
     "name@0 id@0 age@0 user_id@1 total@1"},
    {"LeftOfIn",
     "SELECT name FROM users u WHERE (SELECT max(total) FROM orders o WHERE o.id = u.id) IN "
     "(SELECT user_id FROM orders)",
     "name@0 total@1 id@1 id@0 user_id@1"},
    {"DerivedTable", "SELECT r.x FROM (SELECT id AS x FROM users) r", "x@0 id@1"},
    {"DerivedTableStar", "SELECT * FROM (SELECT name, id FROM users) r", "name@0 id@0 name@1 id@1"},
    {"DerivedTableTwoLevels", "SELECT y FROM (SELECT x AS y FROM (SELECT id AS x FROM users) a) b",
     "y@0 x@1 id@2"},
    {"Lateral",
     "SELECT r.total FROM users u, LATERAL (SELECT total FROM orders o WHERE o.user_id = u.id) r",
     "total@0 total@1 user_id@1 id@0"},
    {"DerivedTableInSubquery",
     "SELECT name FROM users u WHERE EXISTS (SELECT 1 FROM (SELECT total FROM orders o "
     "WHERE o.user_id = u.id) r WHERE r.total > u.age)",
     "name@0 total@2 user_id@2 id@0 total@1 age@0"},
    {"OuterAggregate", "SELECT (SELECT sum(u.age)) FROM users u", "age@0"},
    {"NoTableInside", "SELECT (SELECT (SELECT u.name)) FROM users u", "name@0"},
    // binding to the wrong u gives no error here: both have an id
    {"SubqueryHidesTable",
     "SELECT name FROM users u WHERE EXISTS (SELECT 1 FROM (SELECT id FROM orders) u "
     "WHERE u.id = 1)",
     "name@0 id@2 id@1"},
    {"TableHidesSubquery",
     "SELECT 1 FROM (SELECT id FROM users) u WHERE EXISTS (SELECT 1 FROM orders u WHERE u.id = 1)",
     "id@1 id@1"},
    {"SubqueryHidesTableTwoLevelsUp",
     "SELECT name FROM users u WHERE EXISTS (SELECT 1 FROM (SELECT id FROM orders) u WHERE EXISTS "
     "(SELECT 1 FROM orders o WHERE o.total = u.id))",
     "name@0 id@2 total@2 id@1"},
    {"AliasInsideItself", "SELECT (SELECT u.age FROM (SELECT u.age) u) FROM users u",
     "age@1 age@0"},
    // the cast to bigint copies the left side, with the subquery and its depths
    {"CopiedSubquery",
     "SELECT name FROM users u WHERE 1 + (SELECT max(o.total) FROM orders o WHERE o.user_id = "
     "u.id) "
     "= 99999999999",
     "name@0 total@1 user_id@1 id@0"},
};
INSTANTIATE_TEST_SUITE_P(Depths, BinderDepthTest, ::testing::ValuesIn(kDepthCases), CaseName);

// -------------------------------------------------------------------------
// Binder: random queries with the answer from Postgres
// -------------------------------------------------------------------------

struct CorpusCase {
  const char *name;
  const char *sql;
  const char *types;   // nullptr: Postgres rejects the query. "?": not compared
  const char *columns; // column@depth, sorted, each one once
};
void PrintTo(const CorpusCase &c, std::ostream *os) { *os << c.sql; }

const CorpusCase kCorpus[] = {
#include "../tests/binder_corpus.inc"
};

class BinderCorpusTest : public BinderSelectFixture,
                         public ::testing::WithParamInterface<CorpusCase> {};

TEST_P(BinderCorpusTest, AgreesWithPostgres) {
  const auto &c = GetParam();
  std::unique_ptr<parser::ParseResult> result;
  try {
    result = Bind(c.sql);
  } catch (const std::exception &e) {
    EXPECT_TRUE(c.types == nullptr)
        << "Postgres accepts this, db7 says: " << e.what() << "\nsql: " << c.sql;
    return;
  }
  ASSERT_TRUE(c.types != nullptr) << "Postgres rejects this, db7 accepts it.\nsql: " << c.sql;

  if (std::string(c.types) != "?") {
    EXPECT_EQ(ColumnTypes(GetSelect(result)), c.types) << "types, sql: " << c.sql;
  }

  std::string columns;
  CollectColumns(GetSelect(result), &columns);
  std::istringstream words(columns);
  std::set<std::string> sorted{std::istream_iterator<std::string>(words), {}};
  columns.clear();
  for (const auto &column : sorted) columns += (columns.empty() ? "" : " ") + column;
  EXPECT_EQ(columns, c.columns) << "column@depth, sql: " << c.sql;
}
INSTANTIATE_TEST_SUITE_P(Corpus, BinderCorpusTest, ::testing::ValuesIn(kCorpus), CaseName);

// -------------------------------------------------------------------------
// Binder: $1 parameters
// -------------------------------------------------------------------------

struct ParameterCase {
  const char *name;
  const char *condition;               // SELECT id FROM users WHERE <condition>
  std::vector<const char *> constants; // $1, $2, ... as SQL
  const char *expected;                // type=value of each one afterwards, or "" for an error
};
void PrintTo(const ParameterCase &c, std::ostream *os) { *os << c.condition; }

class BinderParameterTest : public BinderSelectFixture,
                            public ::testing::WithParamInterface<ParameterCase> {
protected:
  // A template, so that this file also compiles if constants can't be copied.
  template <typename Constant>
  static void Add(std::vector<Constant> *out, const Constant &value) {
    if constexpr (std::is_copy_constructible_v<Constant>) out->push_back(value);
  }
};

// A quoted parameter gets the type of what it's compared with, like a quoted constant. The caller
// reads these types to convert the values of the next execution.
TEST_P(BinderParameterTest, GetsType) {
  if (!std::is_copy_constructible_v<parser::ConstantValueExpression>) {
    GTEST_SKIP() << "ConstantValueExpression can't be copied";
  }
  const auto &c = GetParam();
  const std::string sql = std::string("SELECT id FROM users WHERE ") + c.condition;

  std::vector<std::unique_ptr<parser::ParseResult>> parsed; // keeps the text of the constants alive
  std::vector<parser::ConstantValueExpression> parameters;
  for (const char *constant : c.constants) {
    parsed.push_back(parser::PostgresParser::BuildParseTree(std::string("SELECT ") + constant));
    const auto column = GetSelect(parsed.back())->GetSelectColumns()[0];
    Add(&parameters, *column.CastManagedPointerTo<parser::ConstantValueExpression>().Get());
  }
  std::vector<SqlType> types(parameters.size());

  const auto result = parser::PostgresParser::BuildParseTree(sql);
  binder::BindNodeVisitor binder(ManagedPointer(accessor_.get()));
  const auto bind = [&] {
    binder.BindNameToNode(ManagedPointer(result.get()), ManagedPointer(&parameters),
                          ManagedPointer(&types));
  };
  if (std::string(c.expected).empty()) {
    // In a child process, because reading past the last parameter can crash.
    const auto bind_and_exit = [&] {
      prctl(PR_SET_DUMPABLE, 0);
      try {
        bind();
      } catch (const std::exception &) { std::_Exit(1); }
      std::_Exit(0);
    };
    EXPECT_EXIT(bind_and_exit(), ::testing::ExitedWithCode(1), "") << sql;
    return;
  }
  ASSERT_NO_THROW(bind()) << sql;
  std::string out;
  for (size_t i = 0; i < parameters.size(); i++) {
    if (i > 0) out += " ";
    out += std::string(TypeText(types[i])) + "=" +
           Shape(ManagedPointer<parser::AbstractExpression>(&parameters[i]));
  }
  EXPECT_EQ(out, c.expected) << sql;
}

const ParameterCase kParameterCases[] = {
    {"Int", "age = $1", {"18"}, "int=18"},
    {"QuotedInt", "age = $1", {"'18'"}, "int=18"},
    {"QuotedIntOnTheLeft", "$1 < age", {"'18'"}, "int=18"},
    {"Text", "name = $1", {"'x'"}, "text=text"},
    {"QuotedBoolean", "active = $1", {"'true'"}, "bool=bool"},
    {"Null", "age = $1", {"NULL"}, "int=null"},
    {"BigInt", "age = $1", {"99999999999"}, "bigint=99999999999"},
    {"Between", "age BETWEEN $1 AND $2", {"'1'", "'5'"}, "int=1 int=5"},
    {"InList", "id IN ($1, 2, $2)", {"'1'", "'3'"}, "int=1 int=3"},
    {"Arithmetic", "age + $1 > 0", {"'5'"}, "int=5"},
    {"UsedTwice", "age = $1 OR id = $1", {"'7'"}, "int=7"},
    {"InSubquery", "EXISTS (SELECT 1 FROM orders WHERE total = $1)", {"'7'"}, "int=7"},
    {"Cast", "age = $1::int", {"'7'"}, "int=7"},
    {"InInSubquery", "$1 IN (SELECT total FROM orders)", {"'7'"}, "int=7"},
    {"Condition", "$1", {"'true'"}, "bool=bool"},
    // IS NULL doesn't decide the type, the comparison after it does
    {"IsNullBeforeComparison", "$1 IS NULL OR age = $1", {"'7'"}, "int=7"},
    {"NullIsNullBeforeComparison", "$1 IS NULL OR age = $1", {"NULL"}, "int=null"},
    // nothing decides, so it's text
    {"OnlyIsNull", "$1 IS NULL", {"'7'"}, "text=text"},
    // the text stays text, and the cast is done for every row
    {"TextAndCast", "name = $1 AND age = $1::int", {"'7'"}, "text=text"},

    {"NotANumber", "age = $1", {"'abc'"}, ""},
    {"WrongType", "age = $1", {"TRUE"}, ""},
    {"UsedAsTwoTypes", "name = $1 OR age = $1", {"'x'"}, ""},
    {"Missing", "age = $2", {"1"}, ""},
    {"NoneGiven", "age = $1", {}, ""},
};
INSTANTIATE_TEST_SUITE_P(Parameters, BinderParameterTest, ::testing::ValuesIn(kParameterCases),
                         CaseName);

// -------------------------------------------------------------------------
// Binder: conditions and ORDER BY after binding
// -------------------------------------------------------------------------

class BinderWhereShapeTest : public BinderSelectFixture,
                             public ::testing::WithParamInterface<TextCase> {};

// Binds "SELECT id FROM users WHERE <condition>" and checks the tree of the condition.
TEST_P(BinderWhereShapeTest, HasShape) {
  const std::string sql = std::string("SELECT id FROM users WHERE ") + GetParam().sql;
  const auto result = Bind(sql);
  EXPECT_EQ(Shape(GetSelect(result)->GetSelectCondition()), GetParam().expected) << sql;
}

const TextCase kWhereShapeCases[] = {
    {"Unchanged", "age > 1 AND name = 'x'", "(and (> age 1) (= name text))"},
    // constants are converted once, here, instead of for every row
    {"QuotedInt", "age = '18'", "(= age 18)"},
    {"QuotedIntOnTheLeft", "'18' < age", "(< 18 age)"},
    {"QuotedNegativeInt", "age = '-18'", "(= age -18)"},
    {"QuotedIntsInBetween", "age BETWEEN '1' AND '5'", "(and (>= age 1) (<= age 5))"},
    {"QuotedBoolean", "active = 'true'", "(= active bool)"},
    {"CastConstantDisappears", "age = CAST('18' AS int)", "(= age 18)"},
    {"NullStaysNull", "age = NULL", "(= age null)"},
    // columns get a cast to the common type
    {"IntWithBigInt", "age = 99999999999", "(= (cast bigint age) 99999999999)"},
    {"BigIntWithInt", "99999999999 = age", "(= 99999999999 (cast bigint age))"},
    {"IntWithDecimal", "age > 1.5", "(> (cast double age) double)"},
    {"SameTypeNoCast", "age = id", "(= age id)"},
    {"TextNoCast", "name = 'abc'", "(= name text)"},
    {"InListOneBigInt", "id IN (1, 99999999999)", "(in (cast bigint id) 1 99999999999)"},
    // a subquery gets a cast like any other operand
    {"ScalarSubqueryCast", "99999999999 > (SELECT max(total) FROM orders)",
     "(> 99999999999 (cast bigint <scalar (max total)>))"},
    {"StarExpandedInExists", "EXISTS (SELECT * FROM orders)",
     "(exists <exists id user_id total note>)"},
    {"RowUnchanged", "(id, name) IN (SELECT user_id, note FROM orders)",
     "(in (row id name) <in user_id note>)"},
    // a copied IN (SELECT ...) must stay an IN
    {"CopiedInSubquery", "CASE WHEN id IN (SELECT 1) THEN 1 ELSE 2 END = 99999999999",
     "(= (cast bigint (case (in id <in 1>) 1 else 2)) 99999999999)"},
    // in a CASE only the results that need it get a cast
    {"CastInThen", "CASE WHEN active THEN age ELSE 99999999999 END = 1",
     "(= (case active (cast bigint age) else 99999999999) 1)"},
    {"CastInElse", "CASE WHEN active THEN 99999999999 WHEN id = 1 THEN 2 ELSE age END = 1",
     "(= (case active 99999999999 (= id 1) 2 else (cast bigint age)) 1)"},
};
INSTANTIATE_TEST_SUITE_P(WhereShapes, BinderWhereShapeTest, ::testing::ValuesIn(kWhereShapeCases),
                         CaseName);

class BinderOrderByTest : public BinderSelectFixture,
                          public ::testing::WithParamInterface<TextCase> {};

// What ORDER BY really sorts by, one expression after the other.
TEST_P(BinderOrderByTest, SortsBy) {
  const auto result = Bind(GetParam().sql);
  std::string shapes;
  for (const auto &expr : GetSelect(result)->GetSelectOrderBy()->GetOrderByExpressions()) {
    if (!shapes.empty()) shapes += ", ";
    shapes += Shape(expr);
  }
  EXPECT_EQ(shapes, GetParam().expected) << GetParam().sql;
}

const TextCase kSortCases[] = {
    {"Column", "SELECT id FROM users ORDER BY age", "age"},
    {"Position", "SELECT id, age + 1 FROM users ORDER BY 2, 1", "(+ age 1), id"},
    {"PositionInStar", "SELECT * FROM users ORDER BY 2", "name"},
    {"PositionAfterStar", "SELECT *, age * 2 FROM users ORDER BY 5", "(* age 2)"},
    {"Alias", "SELECT age * 2 AS x FROM users ORDER BY x", "(* age 2)"},
    // an alias wins over a table column with the same name...
    {"AliasWinsOverColumn", "SELECT name AS age FROM users ORDER BY age", "name"},
    {"AliasOfNegatedColumn", "SELECT -age AS age FROM users ORDER BY age", "(neg age)"},
    // ...but not when it's qualified or inside an expression
    {"QualifiedIsTheColumn", "SELECT name AS age FROM users ORDER BY users.age", "age"},
    {"FunctionName", "SELECT age, count(*) FROM users GROUP BY age ORDER BY count", "(count *)"},
    {"ExpressionUsesTheColumn", "SELECT name AS age FROM users ORDER BY age + 1", "(+ age 1)"},
    {"ConstantExpression", "SELECT id FROM users ORDER BY 1 + 1", "(+ 1 1)"},
    {"Aggregate", "SELECT age, count(*) FROM users GROUP BY age ORDER BY 2, age", "(count *), age"},
    // two items swap names: each position and name must still find its own
    {"SwappedNames", "SELECT name AS age, age AS name FROM users ORDER BY age, name, 1",
     "name, age, name"},
};
INSTANTIATE_TEST_SUITE_P(Sorting, BinderOrderByTest, ::testing::ValuesIn(kSortCases), CaseName);

// -------------------------------------------------------------------------
// Names of the columns in a SELECT list
// -------------------------------------------------------------------------

class BinderColumnNameTest : public BinderSelectFixture,
                             public ::testing::WithParamInterface<TextCase> {};

// The names that Postgres shows above the result, separated by commas.
TEST_P(BinderColumnNameTest, HasNames) {
  const auto result = Bind(GetParam().sql);
  std::string names;
  for (const auto &column : GetSelect(result)->GetSelectColumns()) {
    if (!names.empty()) names += ",";
    names += column->GetExpressionName();
  }
  EXPECT_EQ(names, GetParam().expected) << GetParam().sql;
}

const TextCase kColumnNameCases[] = {
    {"Alias", "SELECT id AS x, count(*) AS n FROM users GROUP BY id", "x,n"},
    {"Column", "SELECT id, u.age FROM users u", "id,age"},
    {"Star", "SELECT * FROM users", "id,name,age,active"},
    {"StarOfSubquery", "SELECT * FROM (SELECT count(*), max(age) AS m, 1 FROM users) r",
     "count,m,?column?"},
    {"Aggregates", "SELECT count(*), count(id), sum(age), min(age), max(age), avg(age) FROM users",
     "count,count,sum,min,max,avg"},
    {"FunctionInUpperCase", "SELECT COUNT(*) FROM users", "count"},
    {"Coalesce", "SELECT COALESCE(age, 0), NULLIF(age, 1) FROM users", "coalesce,nullif"},
    {"Exists", "SELECT EXISTS (SELECT 1), NOT EXISTS (SELECT 1)", "exists,?column?"},
    {"Constants", "SELECT 1, -1, 1.5, 'x', NULL, true",
     "?column?,?column?,?column?,?column?,?column?,?column?"},
    {"Operators", "SELECT age + 1, -age, age > 1, name || 'x', NOT active FROM users",
     "?column?,?column?,?column?,?column?,?column?"},
    {"Conditions", "SELECT age IS NULL, age IN (1, 2), id IN (SELECT 1), active OR true FROM users",
     "?column?,?column?,?column?,?column?"},
    {"FunctionInOperator", "SELECT max(age) + 1 FROM users", "?column?"},
    // a cast keeps the name inside it, or uses the name of its type
    {"CastOfColumn", "SELECT id::text, u.age::bigint FROM users u", "id,age"},
    {"CastOfFunction", "SELECT max(age)::bigint FROM users", "max"},
    {"CastOfConstant", "SELECT 5::int, 5::bigint, '5'::text, '5'::varchar",
     "int4,int8,text,varchar"},
    {"CastOfOperator", "SELECT (age + 1)::bigint FROM users", "int8"},
    {"CastOfCast", "SELECT 5::int::bigint, age::int::bigint FROM users", "int8,age"},
    // the same for CASE and its ELSE
    {"Case", "SELECT CASE WHEN active THEN age END FROM users", "case"},
    {"CaseElseColumn", "SELECT CASE WHEN active THEN 1 ELSE age END FROM users", "age"},
    {"CaseElseFunction", "SELECT CASE WHEN count(*) > 1 THEN 1 ELSE max(age) END FROM users",
     "max"},
    {"CaseElseConstant", "SELECT CASE WHEN active THEN 1 ELSE 2 END FROM users", "case"},
    {"CaseElseCast", "SELECT CASE WHEN active THEN 1 ELSE 2::int END FROM users", "case"},
    {"CastOfCase", "SELECT (CASE WHEN active THEN 1 END)::bigint FROM users", "int8"},
    // a subquery is called like its column
    {"SubqueryColumn", "SELECT (SELECT id FROM orders LIMIT 1)", "id"},
    {"SubqueryFunction", "SELECT (SELECT max(id) FROM orders) FROM users", "max"},
    {"SubqueryAlias", "SELECT (SELECT max(id) AS m FROM orders) FROM users", "m"},
    {"SubqueryConstant", "SELECT (SELECT 1), (SELECT 1)::bigint", "?column?,?column?"},
    {"SubqueryInSubquery", "SELECT (SELECT (SELECT max(id) FROM orders))", "max"},
};
INSTANTIATE_TEST_SUITE_P(ColumnNames, BinderColumnNameTest, ::testing::ValuesIn(kColumnNameCases),
                         CaseName);

// -------------------------------------------------------------------------
// Binder: the subquery flag
// -------------------------------------------------------------------------

// The flag of an expression and then of each child: "1:01" means that it has a subquery, and that
// the subquery is in its second child.
std::string SubqueryFlags(const Expr expr) {
  std::string out = expr->HasSubquery() ? "1:" : "0:";
  for (const auto &child : expr->GetChildren()) out += child->HasSubquery() ? "1" : "0";
  return out;
}

class BinderSubqueryFlagTest : public BinderSelectFixture,
                               public ::testing::WithParamInterface<TextCase> {};

// The transformer only looks for subqueries where this flag is set.
TEST_P(BinderSubqueryFlagTest, HasFlags) {
  const std::string sql = std::string("SELECT id FROM users WHERE ") + GetParam().sql;
  const auto result = Bind(sql);
  EXPECT_EQ(SubqueryFlags(GetSelect(result)->GetSelectCondition()), GetParam().expected) << sql;
}

const TextCase kFlagCases[] = {
    {"None", "age > 1 AND active", "0:00"},
    {"ScalarRight", "age > (SELECT max(total) FROM orders)", "1:01"},
    // every child needs its own flag, not just the first one that has a subquery
    {"BothSides", "(SELECT max(total) FROM orders) > (SELECT min(total) FROM orders)", "1:11"},
    {"SecondAndThird", "active AND age > (SELECT 1) AND id IN (SELECT 1) AND age = 5", "1:0110"},
    {"Exists", "EXISTS (SELECT 1 FROM orders)", "1:1"},
    {"NotExists", "NOT EXISTS (SELECT 1 FROM orders)", "1:1"},
    {"In", "id IN (SELECT user_id FROM orders)", "1:01"},
    {"InListItem", "id IN (1, (SELECT 2), 3)", "1:0010"},
    {"DeepInArithmetic", "age > 1 + 2 * (SELECT max(total) FROM orders)", "1:01"},
    {"RowField", "(id, (SELECT 1)) IN (SELECT user_id, total FROM orders)", "1:11"},
    {"InCast", "age = (SELECT 1)::bigint", "1:01"},
    {"InCase", "age = CASE WHEN EXISTS (SELECT 1) THEN 1 ELSE 2 END", "1:01"},
    {"InCaseElse", "age = CASE WHEN active THEN 1 ELSE (SELECT 2) END", "1:01"},
};
INSTANTIATE_TEST_SUITE_P(Flags, BinderSubqueryFlagTest, ::testing::ValuesIn(kFlagCases), CaseName);

// After DISTINCT only the select items are left, so ORDER BY must use the item itself.
TEST_F(BinderSelectFixture, DistinctOrderByUsesTheSelectItem) {
  const auto result = Bind("SELECT DISTINCT id, age + 1 FROM users ORDER BY age + 1");
  const auto select = GetSelect(result);
  EXPECT_EQ(select->GetSelectOrderBy()->GetOrderByExpressions()[0].Get(),
            select->GetSelectColumns()[1].Get());
}

TEST_F(BinderSelectFixture, SubqueryFlagInHaving) {
  const auto result =
      Bind("SELECT count(*) FROM users HAVING count(*) > (SELECT count(*) FROM orders)");
  EXPECT_EQ(SubqueryFlags(GetSelect(result)->GetSelectGroupBy()->GetHaving()), "1:01");
}

TEST_F(BinderSelectFixture, SubqueryFlagInSelectList) {
  const auto result = Bind("SELECT id, age + (SELECT max(total) FROM orders) FROM users");
  const auto &columns = GetSelect(result)->GetSelectColumns();
  EXPECT_EQ(SubqueryFlags(columns[0]), "0:");
  EXPECT_EQ(SubqueryFlags(columns[1]), "1:01");
}

TEST_F(BinderSelectFixture, SubqueryFlagInOn) {
  const auto result =
      Bind("SELECT 1 FROM users u JOIN orders o ON o.user_id = u.id AND o.id IN (SELECT 1)");
  EXPECT_EQ(SubqueryFlags(GetSelect(result)->GetSelectTable()->GetJoin()->GetJoinCondition()),
            "1:01");
}

// -------------------------------------------------------------------------
// Everything else
// -------------------------------------------------------------------------

// Binding must not leave anything behind in the catalog or in static state.
TEST_F(BinderSelectFixture, SameQueryBindsTheSameWayAgain) {
  const char *sql = "SELECT *, (SELECT max(total) FROM orders o WHERE o.user_id = u.id) "
                    "FROM users u WHERE id IN (SELECT 5 FROM orders ORDER BY 1)";
  std::string first;
  for (int i = 0; i < 5; i++) {
    const auto result = Bind(sql);
    std::string columns;
    CollectColumns(GetSelect(result), &columns);
    if (i == 0) first = columns;
    EXPECT_EQ(columns, first);
  }
}

TEST_F(BinderSelectFixture, ErrorDoesNotAffectTheNextQuery) {
  for (const char *broken :
       {"SELECT nope FROM users u", "SELECT 1 FROM users u WHERE EXISTS (SELECT nope FROM orders)",
        "SELECT r.nope FROM (SELECT id FROM users) r", "SELECT name, count(*) FROM users"}) {
    ExpectBindError(broken, "");
    EXPECT_NO_THROW(Bind("SELECT u.id FROM users u WHERE u.age > 1")) << "after: " << broken;
    ExpectBindError("SELECT r.id FROM users", ""); // r must not be left over
  }
}

TEST_F(BinderSelectFixture, ManyColumns) {
  std::string sql = "SELECT id";
  for (int i = 1; i < 1000; i++)
    sql += ", age + " + std::to_string(i) + " AS c" + std::to_string(i);
  sql += " FROM users ORDER BY 1000";
  const auto result = Bind(sql);
  EXPECT_EQ(GetSelect(result)->GetSelectColumns().size(), 1000u);
  EXPECT_EQ(Shape(GetSelect(result)->GetSelectOrderBy()->GetOrderByExpressions()[0]),
            "(+ age 999)");
}

TEST_F(BinderSelectFixture, LongInList) {
  std::string sql = "SELECT id FROM users WHERE id IN (0";
  for (int i = 1; i < 5000; i++) sql += ", " + std::to_string(i);
  sql += ")";
  const auto result = Bind(sql);
  EXPECT_EQ(GetSelect(result)->GetSelectCondition()->GetChildrenSize(), 5001u);
}

TEST_F(BinderSelectFixture, LongOrChain) {
  std::string sql = "SELECT id FROM users WHERE id = 0";
  for (int i = 1; i < 1000; i++) sql += " OR id = " + std::to_string(i);
  const auto result = Bind(sql);
  EXPECT_EQ(GetSelect(result)->GetSelectCondition()->GetChildrenSize(), 1000u);
}

TEST_F(BinderSelectFixture, DeepArithmetic) {
  std::string sql = "SELECT age";
  for (int i = 0; i < 500; i++) sql += " + 1";
  EXPECT_NO_THROW(Bind(sql + " FROM users"));
}

TEST_F(BinderSelectFixture, ManyTables) {
  std::string sql = "SELECT t0.id FROM users t0";
  for (int i = 1; i < 50; i++) {
    const std::string t = "t" + std::to_string(i);
    sql += " JOIN users " + t + " ON " + t + ".id = t" + std::to_string(i - 1) + ".id";
  }
  EXPECT_NO_THROW(Bind(sql));
  ExpectBindError(sql + " WHERE t50.id = 1", ""); // one past the last table
}

TEST_F(BinderSelectFixture, DeepDerivedTables) {
  std::string sql = "SELECT id, name FROM users";
  for (int i = 0; i < 30; i++) sql = "SELECT * FROM (" + sql + ") r";
  const auto result = Bind(sql);
  EXPECT_EQ(GetSelect(result)->GetSelectColumns().size(), 2u);
}

// Every level reads a column of the outermost query. If AND and IN visit their children twice, the
// innermost subquery is bound 4^8 = 65536 times instead of once.
TEST_F(BinderSelectFixture, DeepSubqueriesAreBoundOnce) {
  std::string sql = "SELECT user_id FROM orders WHERE total = u.age";
  for (int i = 0; i < 8; i++) {
    sql = "SELECT user_id FROM orders WHERE total = u.age AND id IN (" + sql + ")";
  }
  const auto start = std::chrono::steady_clock::now();
  EXPECT_NO_THROW(Bind("SELECT id FROM users u WHERE id IN (" + sql + ")"));
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(1));
}

// The same for ORDER BY 1, which refers to the select item: 2^22 times instead of once.
TEST_F(BinderSelectFixture, SortedSubqueriesAreBoundOnce) {
  std::string sql = "SELECT 1";
  for (int i = 0; i < 22; i++) sql = "SELECT (" + sql + ") ORDER BY 1";
  const auto start = std::chrono::steady_clock::now();
  EXPECT_NO_THROW(Bind(sql));
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(1));
}

} // namespace