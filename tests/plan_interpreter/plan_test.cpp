// Logical plan tests: does the plan return the same rows as Postgres?
//
// Each case goes through the parser, the binder and QueryToOperatorTransformer. PlanInterpreter
// then runs the plan, and the rows are compared with the answer from Postgres in plan_corpus.inc.
//
//   p001, p002, ...   from plan_queries.sql, written for the plan builder
//   corpus0001, ...   the valid random queries of binder_corpus.inc
//
// Skipped: queries the transformer rejects as "not supported". They start to run by themselves once
// it supports them.
//
// Every failure is also written to plan_failures.txt.
//
// To add a query, put it in plan_queries.sql and run gen_plan_corpus.py (needs a Postgres).
//
// Once there are optimizer rules, run them between the transformer and the interpreter in RunQuery:
// a rule must never change the rows.

#include <gtest/gtest.h>

#include "plan_interpreter.hpp"

#include "binder/bind_node_visitor.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/database_catalog.hpp"
#include "catalog/entries/schema_catalog_entry.hpp"
#include "catalog/objects/column_list.hpp"
#include "catalog/objects/create_table_info.hpp"
#include "optimizer/query_to_operator_transformer.hpp"
#include "parser/parse_result.hpp"
#include "parser/postgres_parser.hpp"
#include "storage/storage_manager.hpp"
#include "transaction/transaction_manager.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <ostream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

using namespace db7;
using namespace db7::test;

namespace {

struct TableCase {
  const char *name;
  const char *columns; // "id integer\nname text"
  const char *rows;
  size_t row_count; // tells no rows from one row with an empty text
};

struct PlanCase {
  const char *name;
  const char *sql;
  const char *rows; // nullptr: Postgres gives an error
  size_t row_count;
  bool in_order = false;  // ORDER BY allows only this order
  const char *error = ""; // the error from Postgres
};

void PrintTo(const PlanCase &c, std::ostream *os) { *os << c.sql; }

#include "plan_corpus.inc"

constexpr const char *kDataDir = ".data_plan_test";
constexpr const char *kFailureFile = "./tests/plan_interpreter/plan_failures.txt";

std::vector<std::string> Split(const std::string &text, char separator) {
  std::vector<std::string> parts(1);
  for (const char c : text) {
    if (c == separator) {
      parts.emplace_back();
    } else {
      parts.back() += c;
    }
  }
  return parts;
}

/// 3.3333333333333333 (Postgres) and 3.333333333 (the interpreter) must be the same text.
std::string Normalize(const std::string &field) {
  static const std::regex kDecimal("-?[0-9]+\\.[0-9]+");
  return std::regex_match(field, kDecimal) ? ToText(std::strtod(field.c_str(), nullptr)) : field;
}

/// One line per row. Sorted, unless their order matters: SQL gives no order without ORDER BY.
std::string RowsToText(std::vector<std::vector<std::string>> rows, bool in_order) {
  std::vector<std::string> lines;
  for (const auto &row : rows) {
    std::string line;
    for (size_t i = 0; i < row.size(); i++) line += (i > 0 ? " | " : "") + Normalize(row[i]);
    lines.push_back(std::move(line));
  }
  if (!in_order) std::sort(lines.begin(), lines.end());
  std::string text;
  for (const auto &line : lines) text += line + "\n";
  return text;
}

std::vector<std::vector<std::string>> ParseRows(const char *rows, size_t row_count) {
  std::vector<std::vector<std::string>> result;
  if (row_count == 0) return result;
  for (const auto &line : Split(rows, '\n')) result.push_back(Split(line, '\t'));
  return result;
}

SqlType TypeOf(const std::string &name) {
  if (name == "integer") return SqlType(SqlTypeId::Integer);
  if (name == "bigint") return SqlType(SqlTypeId::BigInt);
  if (name == "boolean") return SqlType(SqlTypeId::Boolean);
  if (name == "text") return SqlType(SqlTypeId::Varchar);
  throw std::runtime_error("plan_tables.sql: type not supported here: " + name);
}

Value ParseValue(const std::string &field, const SqlType &type) {
  if (field == "\\N") return kNull;
  if (type.id == SqlTypeId::Boolean) return field == "t";
  if (type.id == SqlTypeId::Varchar) return field;
  return static_cast<i64>(std::stoll(field));
}

/// Creates the tables of plan_tables.sql in the catalog, and keeps their rows for the interpreter.
/// Once per suite: creating the storage is slow.
class PlanFixture : public ::testing::Test {
public:
  static void SetUpTestSuite() {
    std::filesystem::remove_all(kDataDir);
    storage_ = std::make_unique<storage::StorageManager>(kDataDir);
    timestamps_ = std::make_unique<transaction::TimestampManager>();
    pool_ = std::make_unique<shared::ObjectPool<shared::FixedBumpArena>>(10'000, 2000);
    txn_manager_ = std::make_unique<transaction::TransactionManager>(
        timestamps_.get(), &storage_->GetBufferPool(), &storage_->GetVersionManager(), pool_.get());
    txn_ = txn_manager_->BeginTransaction();

    catalog_ = std::make_unique<catalog::DatabaseCatalog>(*storage_, Identifier("plan_test_db"));
    auto created = catalog_->CreateSchema(*txn_, catalog_->GetDefaultSchema());
    if (created) {
      schema_ = &created->Cast<catalog::SchemaCatalogEntry>();
    } else { // the catalog may create its default schema itself
      auto existing = catalog_->GetSchema(*txn_, catalog_->GetDefaultSchema(),
                                          catalog::OnEntryNotFound::THROW_EXCEPTION);
      schema_ = &existing->Cast<catalog::SchemaCatalogEntry>();
    }
    accessor_ = std::make_unique<catalog::CatalogAccessor>(ManagedPointer(catalog_.get()), *txn_);
    for (const auto &table : kPlanTables) CreateTable(table);
    failures_.open(kFailureFile); // empties the file of the last run
  }

  static void TearDownTestSuite() {
    failures_.close();
    accessor_.reset();
    catalog_.reset();
    txn_.reset();
    txn_manager_.reset();
    pool_.reset();
    timestamps_.reset();
    storage_.reset();
    tables_.clear();
    std::filesystem::remove_all(kDataDir);
    db7::shared::detail::ResetQueueId();
  }

protected:
  inline static std::unique_ptr<storage::StorageManager> storage_;
  inline static std::unique_ptr<transaction::TimestampManager> timestamps_;
  inline static std::unique_ptr<shared::ObjectPool<shared::FixedBumpArena>> pool_;
  inline static std::unique_ptr<transaction::TransactionManager> txn_manager_;
  inline static std::unique_ptr<transaction::TransactionContext> txn_;
  inline static std::unique_ptr<catalog::DatabaseCatalog> catalog_;
  inline static catalog::SchemaCatalogEntry *schema_ = nullptr;
  inline static std::unique_ptr<catalog::CatalogAccessor> accessor_;
  inline static Tables tables_;
  inline static std::ofstream failures_;

  void SetUp() override { ASSERT_TRUE(accessor_ != nullptr) << "SetUpTestSuite failed"; }

  static void CreateTable(const TableCase &table) {
    catalog::ColumnList list;
    std::vector<SqlType> types;
    Table data;
    for (const auto &column : Split(table.columns, '\n')) {
      const auto space = column.find(' ');
      data.columns.push_back(column.substr(0, space));
      types.push_back(TypeOf(column.substr(space + 1)));
      list.AddColumn({Identifier(data.columns.back()), types.back()});
    }
    for (const auto &fields : ParseRows(table.rows, table.row_count)) {
      std::vector<Value> row;
      for (size_t i = 0; i < fields.size(); i++) row.push_back(ParseValue(fields[i], types[i]));
      data.rows.push_back(std::move(row));
    }
    tables_[table.name] = std::move(data);

    catalog::CreateTableInfo info(*schema_, Identifier(std::string(table.name)));
    info.columns = std::move(list);
    ASSERT_NE(catalog_->CreateTable(*txn_, info, *schema_), nullptr) << "creating " << table.name;
  }

  struct Outcome {
    std::string rows;       // one per line, see RowsToText
    std::string error;      // set if the query failed
    bool is_broken = false; // it failed because of DB7, not because of the query itself
  };

  /// Throws if the query can't be planned, or if the plan is broken.
  static Outcome RunQuery(const std::string &sql, bool in_order, std::string *plan_text) {
    auto result = parser::PostgresParser::BuildParseTree(sql);
    std::vector<parser::ConstantValueExpression> *params = nullptr;
    std::vector<SqlType> *param_types = nullptr;
    binder::BindNodeVisitor binder(ManagedPointer(accessor_.get()));
    binder.BindNameToNode(ManagedPointer(result.get()), ManagedPointer(params),
                          ManagedPointer(param_types));

    QueryArena arena;
    optimizer::QueryToOperatorTransformer transformer(arena, ManagedPointer(accessor_.get()),
                                                      ManagedPointer(result.get()));
    result->GetStatement(0)->Accept(
        ManagedPointer(&transformer).CastManagedPointerTo<binder::SqlNodeVisitor>());
    const auto plan = transformer.TakeResult();
    const auto subquery_aliases = transformer.TakeSubqueryAliases();
    const ManagedPointer<optimizer::AbstractOptimizerNode> root(plan.get());
    *plan_text = PlanToString(root);

    Outcome outcome;
    try {
      std::vector<std::vector<std::string>> rows;
      for (const auto &values : PlanInterpreter(tables_, subquery_aliases).Run(root)) {
        std::vector<std::string> row;
        for (const auto &value : values) row.push_back(ToText(value));
        rows.push_back(std::move(row));
      }
      outcome.rows = RowsToText(std::move(rows), in_order);
    } catch (const ExecutionError &e) { outcome.error = e.what(); }
    return outcome;
  }
};

/// Prints the totals of the plan tests after everything else, below gtest's long list of skipped
/// tests.
class PlanSummary : public ::testing::EmptyTestEventListener {
public:
  inline static size_t passed_ = 0, failed_ = 0;
  inline static std::map<std::string, size_t> skipped_; // reason -> number of queries

  static bool Register() {
    ::testing::UnitTest::GetInstance()->listeners().Append(new PlanSummary()); // gtest deletes it
    return true;
  }

  void OnTestProgramEnd(const ::testing::UnitTest &) override {
    size_t skipped = 0;
    for (const auto &[reason, count] : skipped_) skipped += count;
    if (passed_ + failed_ + skipped == 0) return; // no plan tests in this run
    std::cout << "\nPlan tests: " << passed_ << " passed, " << failed_ << " failed, " << skipped
              << " skipped\n";
    for (const auto &[reason, count] : skipped_) {
      std::cout << "  " << std::setw(5) << count << " skipped: " << reason << "\n";
    }
    if (failed_ > 0) std::cout << "  the failures are in " << kFailureFile << "\n";
  }
};
const bool kSummaryRegistered = PlanSummary::Register();

class PlanTest : public PlanFixture, public ::testing::WithParamInterface<PlanCase> {};

/// "error: ..." or the rows, indented. Long results are cut.
std::string Describe(const std::string &rows, const std::string &error) {
  constexpr size_t kMaxRows = 50;
  if (!error.empty()) return "  error: " + error + "\n";
  if (rows.empty()) return "  (no rows)\n";
  auto lines = Split(rows, '\n');
  lines.pop_back(); // rows ends with \n
  std::string text;
  for (size_t i = 0; i < std::min(lines.size(), kMaxRows); i++) text += "  " + lines[i] + "\n";
  if (lines.size() > kMaxRows) text += "  ... " + std::to_string(lines.size()) + " rows in total\n";
  return text;
}

TEST_P(PlanTest, SameRowsAsPostgres) {
  const auto &c = GetParam();
  std::string plan;
  Outcome db7;
  try {
    db7 = RunQuery(c.sql, c.in_order, &plan);
  } catch (const UnsupportedError &e) {
    PlanSummary::skipped_[std::string("interpreter: ") + e.what()]++;
    GTEST_SKIP() << "interpreter: " << e.what();
  } catch (const std::exception &e) { // it can't be planned, or the plan is broken
    db7.error = e.what();
    db7.is_broken = true;
    if (db7.error.find("not supported") != std::string::npos) {
      PlanSummary::skipped_[db7.error]++;
      GTEST_SKIP() << db7.error;
    }
  }

  const bool postgres_fails = c.rows == nullptr;
  const std::string expected =
      postgres_fails ? "" : RowsToText(ParseRows(c.rows, c.row_count), c.in_order);

  // The error messages may differ, as long as both fail.
  const bool same = postgres_fails ? !db7.error.empty() : db7.error.empty() && db7.rows == expected;
  if (same && !db7.is_broken) {
    PlanSummary::passed_++;
    return;
  }
  PlanSummary::failed_++;

  const std::string message = "\nsql:\n  " + std::string(c.sql) + "\n\nDB7:\n" +
                              Describe(db7.rows, db7.error) + "\nPostgres:\n" +
                              Describe(expected, c.error) + "\nplan:\n" +
                              (plan.empty() ? "(none)\n" : plan);
  failures_ << "======== " << c.name << " ========\n" << message << std::endl;
  FAIL() << message << "(also in " << kFailureFile << ")";
}

// Where the joins of ORDER BY and LIMIT subqueries go. The rows are checked above.
class PlanShapeTest : public PlanFixture {
protected:
  static std::string Plan(const std::string &sql) {
    std::string plan;
    RunQuery(sql, false, &plan);
    return "\n" + plan;
  }
};

TEST_F(PlanShapeTest, ConstantLimitNeedsNoJoin) {
  EXPECT_EQ(Plan("SELECT id FROM users LIMIT 2 OFFSET 1 + 1"), R"(
LogicalProjection
  LogicalLimit
    LogicalGet users users
)");
}

TEST_F(PlanShapeTest, LimitAllIsNoLimit) {
  EXPECT_EQ(Plan("SELECT id FROM users LIMIT ALL OFFSET NULL"), R"(
LogicalProjection
  LogicalGet users users
)");
}

// Above DISTINCT, so that DISTINCT doesn't see the extra column.
TEST_F(PlanShapeTest, SubqueryInLimitIsASingleJoin) {
  EXPECT_EQ(Plan("SELECT DISTINCT age FROM users LIMIT (SELECT count(*) FROM orders)"), R"(
LogicalProjection
  LogicalLimit
    LogicalSingleJoin adds subquery#1
      LogicalDistinct
        LogicalGet users users
      LogicalProjection
        LogicalAggregateAndGroupBy
          LogicalGet orders orders
)");
}

TEST_F(PlanShapeTest, OuterColumnInLimitIsADependentJoin) {
  EXPECT_EQ(Plan("SELECT (SELECT o.id FROM orders o LIMIT 1 OFFSET u.id) FROM users u"), R"(
LogicalProjection
  LogicalDependentJoin [SINGLE] adds subquery#1
    LogicalGet users u
    LogicalProjection
      LogicalLimit
        LogicalGet orders o
)");
}

// ORDER BY without LIMIT is the same operator.
TEST_F(PlanShapeTest, OrderByIsALimit) {
  EXPECT_EQ(Plan("SELECT id FROM users ORDER BY age"), R"(
LogicalProjection
  LogicalLimit
    LogicalGet users users
)");
}

TEST_F(PlanShapeTest, SubqueryInOrderByIsASingleJoin) {
  EXPECT_EQ(Plan("SELECT id FROM users ORDER BY (SELECT max(id) FROM orders)"), R"(
LogicalProjection
  LogicalLimit
    LogicalSingleJoin adds subquery#1
      LogicalGet users users
      LogicalProjection
        LogicalAggregateAndGroupBy
          LogicalGet orders orders
)");
}

// ORDER BY 1 and ORDER BY n use the join that the select list already has.
TEST_F(PlanShapeTest, OrderBySelectItemAddsNoSecondJoin) {
  EXPECT_EQ(Plan("SELECT (SELECT max(id) FROM orders) AS n FROM users ORDER BY n, 1 LIMIT 1"), R"(
LogicalProjection
  LogicalLimit
    LogicalSingleJoin adds subquery#1
      LogicalGet users users
      LogicalProjection
        LogicalAggregateAndGroupBy
          LogicalGet orders orders
)");
}

INSTANTIATE_TEST_SUITE_P(Postgres, PlanTest, ::testing::ValuesIn(kPlanCases),
                         [](const auto &info) { return std::string(info.param.name); });

} // namespace
