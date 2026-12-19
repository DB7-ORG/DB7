// Binder tests for CREATE TABLE: columns, PRIMARY KEY, UNIQUE and FOREIGN KEY.
//
// Each case is one SQL statement and the expected outcome:
//   valid = true   -> must bind without error
//   valid = false  -> must fail, and the error message must contain `error`
//                     ("" accepts any error, e.g. when the parser rejects it)
//
// Expected outcomes follow Postgres, except where a case says DEVIATION
// (a deliberate simplification in this binder). Cases marked GAP follow
// Postgres but are not implemented yet, so they fail until you add them.
//
// The binder never creates the table, so every case starts from the same
// catalog: the parent tables created in SetUp() below.

#include <gtest/gtest.h>

#include "binder/bind_node_visitor.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/constraints/unique_constraint.hpp" // CHECK: real path
#include "catalog/database_catalog.hpp"
#include "catalog/entries/schema_catalog_entry.hpp"
#include "catalog/objects/column_list.hpp"
#include "catalog/objects/create_table_info.hpp"
#include "optimizer/query_to_operator_transformer.hpp"
#include "parser/create_statements/create_table_statement.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/parse_result.hpp"
#include "parser/postgres_parser.hpp"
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

struct CreateTableCase {
  const char *name;                   // test name: letters, digits and underscores only
  const char *sql;                    // one CREATE TABLE statement
  bool valid;                         // expected to bind?
  const char *error = "";             // for invalid cases: substring of the error message
  const char *create_error = nullptr; // set: binds, but the transformer must reject it
};

// Makes gtest print the SQL instead of raw bytes when a case fails.
void PrintTo(const CreateTableCase &c, std::ostream *os) { *os << c.sql; }

std::string CaseName(const ::testing::TestParamInfo<CreateTableCase> &info) {
  return info.param.name;
}

constexpr const char *kDataDir = ".data_binder_create_table_test";

/**
 * Parent tables, created in the catalog directly (the binder only reads them):
 *
 *   users       (id INT PRIMARY KEY, email TEXT UNIQUE, name TEXT, age INT)
 *   big_users   (id BIGINT PRIMARY KEY)
 *   order_items (order_id INT, line_no INT, qty INT, PRIMARY KEY (order_id, line_no))
 *   accounts    (id INT PRIMARY KEY, tenant_id INT, username TEXT, UNIQUE (tenant_id, username))
 *   logs        (msg TEXT, level INT)                                -- no keys at all
 */
class BinderCreateTableTest : public ::testing::TestWithParam<CreateTableCase> {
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

  // Built the same way as ColumnDefinition::GetValueType() builds a column's type,
  // so parent and child types compare equal when they should.
  const SqlType kInt{SqlTypeId::Integer};
  const SqlType kBigInt{SqlTypeId::BigInt};
  const SqlType kText{SqlTypeId::Varchar};

  void SetUp() override {
    ASSERT_EQ(catalog_->GetDefaultSchema().GetIdentifierName(), "main")
        << "the SQL in this file hardcodes the default schema name";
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

    CreateTableWithKeys("users", {{"id", kInt}, {"email", kText}, {"name", kText}, {"age", kInt}},
                        /*primary_key=*/{"id"}, /*unique_keys=*/{{"email"}});
    CreateTableWithKeys("big_users", {{"id", kBigInt}}, {"id"}, {});
    CreateTableWithKeys("order_items", {{"order_id", kInt}, {"line_no", kInt}, {"qty", kInt}},
                        {"order_id", "line_no"}, {});
    CreateTableWithKeys("accounts", {{"id", kInt}, {"tenant_id", kInt}, {"username", kText}},
                        {"id"}, {{"tenant_id", "username"}});
    CreateTableWithKeys("logs", {{"msg", kText}, {"level", kInt}}, {}, {});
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

  /** Creates a table with a PRIMARY KEY (empty: none) and UNIQUE constraints. */
  void CreateTableWithKeys(const std::string &name,
                           const std::vector<std::pair<std::string, SqlType>> &columns,
                           const std::vector<std::string> &primary_key,
                           const std::vector<std::vector<std::string>> &unique_keys) {
    catalog::ColumnList list;
    for (const auto &[col, type] : columns) { list.AddColumn({Identifier(col), type}); }

    catalog::CreateTableInfo info(*schema_, Identifier(name));
    info.columns = std::move(list);

    // CHECK: adjust to your UniqueConstraint constructor.
    if (!primary_key.empty()) {
      info.constraints.push_back(
          std::make_unique<catalog::UniqueConstraint>(ToIdentifiers(primary_key), true));
    }
    for (const auto &key : unique_keys) {
      info.constraints.push_back(
          std::make_unique<catalog::UniqueConstraint>(ToIdentifiers(key), false));
    }

    ASSERT_NE(catalog_->CreateTable(*txn_, info, *schema_), nullptr) << "creating " << name;
  }

  static std::vector<Identifier> ToIdentifiers(const std::vector<std::string> &names) {
    std::vector<Identifier> ids;
    for (const auto &n : names) { ids.emplace_back(n); }
    return ids;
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

  /// Binds, then runs the transformer, which creates the table.
  void BindAndCreate(const std::string &sql) {
    auto result = Bind(sql);
    // CHECK: use your own way to get the statement
    auto stmt = result->GetStatement(0).CastManagedPointerTo<parser::CreateTableStatement>();

    optimizer::QueryToOperatorTransformer transformer(ManagedPointer(accessor_.get()),
                                                      ManagedPointer(result.get()));
    transformer.Visit(stmt);

    auto entry = catalog_->GetEntry(*txn_, stmt->GetNamespaceName(),
                                    {catalog::CatalogType::TABLE_ENTRY, stmt->GetTableName()});
    EXPECT_TRUE(entry) << "table is not in the catalog: " << sql;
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

TEST_P(BinderCreateTableTest, Binds) {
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

TEST_P(BinderCreateTableTest, CreatesTable) {
  const auto &c = GetParam();
  if (!c.valid) return; // covered by Binds
  try {
    BindAndCreate(c.sql);
    if (c.create_error) ADD_FAILURE() << "expected the transformer to reject: " << c.sql;
  } catch (const std::exception &e) {
    if (!c.create_error) {
      ADD_FAILURE() << "failed to create: " << e.what() << "\nsql: " << c.sql;
    } else {
      EXPECT_NE(std::string(e.what()).find(c.create_error), std::string::npos) << e.what();
    }
  }
}

// -------------------------------------------------------------------------
// Columns and table names
// -------------------------------------------------------------------------

const CreateTableCase kColumnCases[] = {
    {"OneColumn", "CREATE TABLE t (a INT)", true},
    {"SeveralTypes", "CREATE TABLE t (a INT, b BIGINT, c TEXT, d SMALLINT, e BOOLEAN)", true},
    {"NotNull", "CREATE TABLE t (a INT NOT NULL, b TEXT NULL)", true},
    {"DefaultValue", "CREATE TABLE t (a INT DEFAULT 5)", true},
    {"ColumnCheck", "CREATE TABLE t (a INT CHECK (a > 0))", true},
    {"QualifiedName", "CREATE TABLE main.t (a INT)", true},
    {"NoColumns", "CREATE TABLE t ()", true}, // Postgres allows a table with no columns

    {"DuplicateColumn", "CREATE TABLE t (a INT, a INT)", false, "specified more than once"},
    {"DuplicateColumnDifferentType", "CREATE TABLE t (a INT, a TEXT)", false,
     "specified more than once"},
    {"DuplicateColumnDifferentCase", "CREATE TABLE t (a INT, A INT)", false,
     "specified more than once"}, // unquoted names fold to lower case

    {"TableAlreadyExists", "CREATE TABLE users (x INT)", false, "already exists"},
    {"QualifiedTableAlreadyExists", "CREATE TABLE main.users (x INT)", false, "already exists"},
    {"TableAlreadyExistsDifferentCase", "CREATE TABLE USERS (x INT)", false, "already exists"},
    // GAP: IF NOT EXISTS on an existing table is a no-op in Postgres, not an error.
    {"IfNotExistsOnExistingTable", "CREATE TABLE IF NOT EXISTS users (x INT)", true},
};
INSTANTIATE_TEST_SUITE_P(Columns, BinderCreateTableTest, ::testing::ValuesIn(kColumnCases),
                         CaseName);

const CreateTableCase kDefaultCases[] = {

    {"NegativeNumber", "CREATE TABLE t (a INT DEFAULT -5)", true},
    {"Expression", "CREATE TABLE t (a INT DEFAULT 1 + 2)", true},
    {"Text", "CREATE TABLE t (a TEXT DEFAULT 'abc')", true},
    {"Boolean", "CREATE TABLE t (a BOOLEAN DEFAULT true)", true},

    // a default is computed without a row, so it can't read columns
    {"OtherColumn", "CREATE TABLE t (a INT, b INT DEFAULT a)", false,
     "cannot use column reference in DEFAULT expression"},
    {"OwnColumn", "CREATE TABLE t (a INT DEFAULT a)", false,
     "cannot use column reference in DEFAULT expression"},
    {"MissingColumn", "CREATE TABLE t (a INT DEFAULT nope)", false,
     "cannot use column reference in DEFAULT expression"},
    {"Subquery", "CREATE TABLE t (a INT DEFAULT (SELECT 1))", false,
     "cannot use subquery in DEFAULT expression"},
    {"Aggregate", "CREATE TABLE t (a INT DEFAULT count(*))", false,
     "aggregate functions are not allowed in DEFAULT expressions"},

    // TODO default expression type casting not implemented yet
    // {"TwoDefaults", "CREATE TABLE t (a INT DEFAULT 1 DEFAULT 2)", false,
    //  "multiple default values specified"},
    // {"IntLiteralForBigInt", "CREATE TABLE t (a BIGINT DEFAULT 5)", true}, // widening is fine
    // {"NullValue", "CREATE TABLE t (a INT DEFAULT NULL)", true},
    // {"TextForInt", "CREATE TABLE t (a INT DEFAULT 'abc')", false,
    //  "invalid input syntax for type integer"},
    // {"BooleanForInt", "CREATE TABLE t (a INT DEFAULT true)", false,
    //  "is of type integer but default expression is of type boolean"},
    // {"IntForBoolean", "CREATE TABLE t (a BOOLEAN DEFAULT 5)", false,
    //  "is of type boolean but default expression is of type integer"},
};
INSTANTIATE_TEST_SUITE_P(Defaults, BinderCreateTableTest, ::testing::ValuesIn(kDefaultCases),
                         CaseName);

// -------------------------------------------------------------------------
// CHECK
// -------------------------------------------------------------------------

const CreateTableCase kCheckCases[] = {
    {"TableLevel", "CREATE TABLE t (a INT, CHECK (a > 0))", true},
    {"TableLevelTwoColumns", "CREATE TABLE t (a INT, b INT, CHECK (a < b))", true},
    {"ColumnLevelReadsLaterColumn", "CREATE TABLE t (a INT CHECK (a < b), b INT)", true},
    {"DeclaredBeforeColumns", "CREATE TABLE t (CHECK (a > 0), a INT)", true},
    {"TwoOnOneColumn", "CREATE TABLE t (a INT CHECK (a > 0) CHECK (a < 10))", true},
    {"Conjunction", "CREATE TABLE t (a INT CHECK (a > 0 AND a < 10))", true},
    {"IsNotNull", "CREATE TABLE t (a INT CHECK (a IS NOT NULL))", true},
    {"BooleanColumn", "CREATE TABLE t (a BOOLEAN CHECK (a))", true},
    {"QualifiedColumn", "CREATE TABLE t (a INT CHECK (t.a > 0))", true},
    {"DifferentCase", "CREATE TABLE t (a INT CHECK (A > 0))", true},

    // names that don't resolve
    {"MissingColumn", "CREATE TABLE t (a INT CHECK (nope > 0))", false, "does not exist"},
    {"MissingColumnTableLevel", "CREATE TABLE t (a INT, CHECK (nope > 0))", false,
     "does not exist"},
    // every check is bound, not just the first or last
    {"FirstOfTwoInvalid", "CREATE TABLE t (a INT CHECK (nope > 0) CHECK (a > 0))", false,
     "does not exist"},
    {"SecondOfTwoInvalid", "CREATE TABLE t (a INT CHECK (a > 0) CHECK (nope > 0))", false,
     "does not exist"},
    {"OtherTable", "CREATE TABLE t (a INT CHECK (users.id > 0))", false, ""},

    // must be a boolean
    {"IntExpression", "CREATE TABLE t (a INT CHECK (a + 1))", false,
     "argument of CHECK must be type boolean"},
    {"IntColumn", "CREATE TABLE t (a INT CHECK (a))", false,
     "argument of CHECK must be type boolean"},

    // only the row being written may be read
    {"Subquery", "CREATE TABLE t (a INT CHECK (a IN (SELECT id FROM users)))", false,
     "cannot use subquery in check constraint"},
    {"Aggregate", "CREATE TABLE t (a INT CHECK (count(a) > 0))", false,
     "aggregate functions are not allowed in check constraints"},
};
INSTANTIATE_TEST_SUITE_P(Checks, BinderCreateTableTest, ::testing::ValuesIn(kCheckCases), CaseName);

// -------------------------------------------------------------------------
// IF NOT EXISTS
// -------------------------------------------------------------------------

const CreateTableCase kIfNotExistsCases[] = {
    {"NewTable", "CREATE TABLE IF NOT EXISTS t (a INT)", true},
    {"ExistingTableQualified", "CREATE TABLE IF NOT EXISTS main.users (x INT)", true},
    // the table exists, so the rest of the statement is not even looked at
    {"ExistingTableBadColumns", "CREATE TABLE IF NOT EXISTS users (a INT, a INT)", true},
    {"ExistingTableBadForeignKey", "CREATE TABLE IF NOT EXISTS users (a INT REFERENCES nope(id))",
     true},

    {"NewTableBadColumns", "CREATE TABLE IF NOT EXISTS t (a INT, a INT)", false,
     "specified more than once"},
    {"MissingSchema", "CREATE TABLE IF NOT EXISTS nosuch.t (a INT)", false,
     "schema \"nosuch\" does not exist"},
};
INSTANTIATE_TEST_SUITE_P(IfNotExists, BinderCreateTableTest, ::testing::ValuesIn(kIfNotExistsCases),
                         CaseName);

// -------------------------------------------------------------------------
// PRIMARY KEY
// -------------------------------------------------------------------------

const CreateTableCase kPrimaryKeyCases[] = {
    {"ColumnLevel", "CREATE TABLE t (id INT PRIMARY KEY)", true},
    {"TableLevel", "CREATE TABLE t (id INT, PRIMARY KEY (id))", true},
    {"Composite", "CREATE TABLE t (a INT, b INT, PRIMARY KEY (a, b))", true},
    {"DeclaredBeforeColumns", "CREATE TABLE t (PRIMARY KEY (a), a INT)", true},
    {"WithNotNull", "CREATE TABLE t (id INT NOT NULL PRIMARY KEY)", true},

    // GAP: the binder only sees PK flags on existing columns, so these pass today.
    {"MissingColumn", "CREATE TABLE t (a INT, PRIMARY KEY (nope))", false,
     "named in key does not exist"},
    {"DuplicateColumn", "CREATE TABLE t (a INT, b INT, PRIMARY KEY (a, a))", false,
     "appears twice in primary key constraint"},
    {"TwoColumnLevel", "CREATE TABLE t (a INT PRIMARY KEY, b INT PRIMARY KEY)", false,
     "multiple primary keys"},
    {"ColumnAndTableLevel", "CREATE TABLE t (a INT PRIMARY KEY, b INT, PRIMARY KEY (b))", false,
     "multiple primary keys"},
};
INSTANTIATE_TEST_SUITE_P(PrimaryKeys, BinderCreateTableTest, ::testing::ValuesIn(kPrimaryKeyCases),
                         CaseName);

// -------------------------------------------------------------------------
// UNIQUE
// -------------------------------------------------------------------------

const CreateTableCase kUniqueCases[] = {
    {"ColumnLevel", "CREATE TABLE t (a INT UNIQUE)", true},
    {"TableLevelOneColumn", "CREATE TABLE t (a INT, UNIQUE (a))", true},
    {"TableLevelComposite", "CREATE TABLE t (a INT, b INT, UNIQUE (a, b))", true},
    {"Several", "CREATE TABLE t (a INT UNIQUE, b INT, c INT, UNIQUE (b, c))", true},
    {"Overlapping", "CREATE TABLE t (a INT, b INT, c INT, UNIQUE (a, b), UNIQUE (b, c))", true},
    {"SameConstraintTwice", "CREATE TABLE t (a INT, UNIQUE (a), UNIQUE (a))", true},
    {"OnPrimaryKeyColumn", "CREATE TABLE t (a INT PRIMARY KEY UNIQUE)", true},
    {"DeclaredBeforeColumns", "CREATE TABLE t (UNIQUE (a, b), a INT, b INT)", true},

    {"MissingColumn", "CREATE TABLE t (a INT, UNIQUE (nope))", false,
     "named in key does not exist"},
    {"MissingColumnInComposite", "CREATE TABLE t (a INT, UNIQUE (a, nope))", false,
     "named in key does not exist"},
    {"DuplicateColumn", "CREATE TABLE t (a INT, UNIQUE (a, a))", false,
     "appears twice in unique constraint"},
};
INSTANTIATE_TEST_SUITE_P(UniqueKeys, BinderCreateTableTest, ::testing::ValuesIn(kUniqueCases),
                         CaseName);

// -------------------------------------------------------------------------
// FOREIGN KEY to another table, one column
// -------------------------------------------------------------------------

const CreateTableCase kForeignKeyCases[] = {
    // valid targets
    {"ColumnLevelToPrimaryKey", "CREATE TABLE t (uid INT REFERENCES users(id))", true},
    {"TableLevelToPrimaryKey", "CREATE TABLE t (uid INT, FOREIGN KEY (uid) REFERENCES users(id))",
     true},
    {"ToUniqueColumn", "CREATE TABLE t (mail TEXT REFERENCES users(email))", true},
    {"QualifiedTable", "CREATE TABLE t (uid INT REFERENCES main.users(id))", true},
    {"BothQualified", "CREATE TABLE main.t (uid INT REFERENCES main.users(id))", true},
    {"DifferentCaseNames", "CREATE TABLE t (uid INT REFERENCES USERS(ID))", true},
    {"SourceDeclaredAfterConstraint",
     "CREATE TABLE t (FOREIGN KEY (uid) REFERENCES users(id), uid INT)", true},
    {"SourceIsPrimaryKey", "CREATE TABLE t (id INT PRIMARY KEY REFERENCES users(id))", true},
    {"NotNullSource", "CREATE TABLE t (uid INT NOT NULL REFERENCES users(id))", true},

    // referenced columns are not a key
    {"ToNonKeyColumn", "CREATE TABLE t (n TEXT REFERENCES users(name))", false,
     "no unique constraint matching given keys"},
    {"ToTableWithoutKeys", "CREATE TABLE t (m TEXT REFERENCES logs(msg))", false,
     "no unique constraint matching given keys"},
    {"ToPartOfCompositePrimaryKey", "CREATE TABLE t (o INT REFERENCES order_items(order_id))",
     false, "no unique constraint matching given keys"},
    {"ToPartOfCompositeUnique", "CREATE TABLE t (u TEXT REFERENCES accounts(username))", false,
     "no unique constraint matching given keys"},

    // names that don't resolve
    {"MissingTable", "CREATE TABLE t (x INT REFERENCES nope(id))", false,
     "relation \"nope\" does not exist"},
    {"MissingSchema", "CREATE TABLE t (x INT REFERENCES nosuch.users(id))", false, ""},
    {"MissingReferencedColumn", "CREATE TABLE t (x INT REFERENCES users(nope))", false,
     "referenced in foreign key constraint does not exist"},
    {"MissingSourceColumn", "CREATE TABLE t (x INT, FOREIGN KEY (nope) REFERENCES users(id))",
     false, "referenced in foreign key constraint does not exist"},
    // quoted names are case-sensitive: "USERS" is not users
    {"QuotedTableNameDifferentCase", "CREATE TABLE t (x INT REFERENCES \"USERS\"(id))", true,
     "does not exist"},

    // column lists
    {"MoreSourcesThanTargets",
     "CREATE TABLE t (a INT, b INT, FOREIGN KEY (a, b) REFERENCES users(id))", false, "disagree"},
    {"MoreTargetsThanSources",
     "CREATE TABLE t (a INT, FOREIGN KEY (a) REFERENCES order_items(order_id, line_no))", false,
     "disagree"},
    {"DuplicateTargetColumn",
     "CREATE TABLE t (a INT, b INT, FOREIGN KEY (a, b) REFERENCES order_items(order_id, order_id))",
     false, "must not contain duplicates"},
    // DEVIATION: Postgres uses the parent's primary key; the parser requires a column list.
    {"NoReferencedColumnList", "CREATE TABLE t (uid INT, FOREIGN KEY (uid) REFERENCES users)",
     false, ""},

    // types
    {"TypeMismatchTextToInt", "CREATE TABLE t (uid TEXT REFERENCES users(id))", false,
     "type does not match"},
    {"TypeMismatchIntToText", "CREATE TABLE t (mail INT REFERENCES users(email))", false,
     "type does not match"},
    // DEVIATION: Postgres accepts int8 -> int4 and int4 -> int8; this binder requires equal types.
    {"BigIntToInt", "CREATE TABLE t (uid BIGINT REFERENCES users(id))", false,
     "type does not match"},
    {"IntToBigInt", "CREATE TABLE t (uid INT REFERENCES big_users(id))", false,
     "type does not match"},
    {"BigIntToBigInt", "CREATE TABLE t (uid BIGINT REFERENCES big_users(id))", true},
};
INSTANTIATE_TEST_SUITE_P(ForeignKeys, BinderCreateTableTest, ::testing::ValuesIn(kForeignKeyCases),
                         CaseName);

// -------------------------------------------------------------------------
// FOREIGN KEY to another table, several columns
// -------------------------------------------------------------------------

const CreateTableCase kCompositeForeignKeyCases[] = {
    {"ToCompositePrimaryKey",
     "CREATE TABLE t (o INT, l INT, FOREIGN KEY (o, l) REFERENCES order_items(order_id, line_no))",
     true},
    {"ToCompositePrimaryKeyReversed",
     "CREATE TABLE t (o INT, l INT, FOREIGN KEY (l, o) REFERENCES order_items(line_no, order_id))",
     true},
    {"ToCompositeUnique",
     "CREATE TABLE t (tn INT, un TEXT, FOREIGN KEY (tn, un) REFERENCES accounts(tenant_id, "
     "username))",
     true},
    {"ToCompositeUniqueReversed",
     "CREATE TABLE t (tn INT, un TEXT, FOREIGN KEY (un, tn) REFERENCES accounts(username, "
     "tenant_id))",
     true},
    {"SourceColumnsInOtherOrder",
     "CREATE TABLE t (l INT, x INT, o INT, FOREIGN KEY (o, l) REFERENCES order_items(order_id, "
     "line_no))",
     true},

    {"SupersetOfPrimaryKey",
     "CREATE TABLE t (o INT, l INT, q INT, "
     "FOREIGN KEY (o, l, q) REFERENCES order_items(order_id, line_no, qty))",
     false, "no unique constraint matching given keys"},
    {"PrimaryKeyPlusUniqueColumn",
     "CREATE TABLE t (a INT, b TEXT, FOREIGN KEY (a, b) REFERENCES users(id, email))", false,
     "no unique constraint matching given keys"},
    {"MixOfTwoKeys",
     "CREATE TABLE t (a INT, b INT, FOREIGN KEY (a, b) REFERENCES accounts(id, tenant_id))", false,
     "no unique constraint matching given keys"},

    // types are matched by position: l (TEXT) pairs with order_id (INT)
    {"TypesPairedByPosition",
     "CREATE TABLE t (o INT, l TEXT, FOREIGN KEY (l, o) REFERENCES order_items(order_id, line_no))",
     false, "type does not match"},
    {"SecondColumnTypeMismatch",
     "CREATE TABLE t (tn INT, un INT, FOREIGN KEY (tn, un) REFERENCES accounts(tenant_id, "
     "username))",
     false, "type does not match"},
    {"MissingSecondSourceColumn",
     "CREATE TABLE t (o INT, FOREIGN KEY (o, nope) REFERENCES order_items(order_id, line_no))",
     false, "referenced in foreign key constraint does not exist"},
    {"MissingSecondReferencedColumn",
     "CREATE TABLE t (o INT, l INT, FOREIGN KEY (o, l) REFERENCES order_items(order_id, nope))",
     false, "referenced in foreign key constraint does not exist"},
};
INSTANTIATE_TEST_SUITE_P(CompositeForeignKeys, BinderCreateTableTest,
                         ::testing::ValuesIn(kCompositeForeignKeyCases), CaseName);

// -------------------------------------------------------------------------
// FOREIGN KEY to the table being created
// -------------------------------------------------------------------------

const CreateTableCase kSelfReferenceCases[] = {
    {"ColumnLevel", "CREATE TABLE emp (id INT PRIMARY KEY, boss INT REFERENCES emp(id))", true},
    {"TableLevel",
     "CREATE TABLE emp (id INT PRIMARY KEY, boss INT, FOREIGN KEY (boss) REFERENCES emp(id))",
     true},
    {"ToTableLevelPrimaryKey",
     "CREATE TABLE emp (id INT, boss INT, PRIMARY KEY (id), FOREIGN KEY (boss) REFERENCES emp(id))",
     true},
    {"ToUniqueColumn", "CREATE TABLE emp (code TEXT UNIQUE, boss TEXT REFERENCES emp(code))", true},
    {"ToTableLevelUnique",
     "CREATE TABLE emp (code TEXT, boss TEXT, UNIQUE (code), FOREIGN KEY (boss) REFERENCES "
     "emp(code))",
     true},
    {"ToCompositePrimaryKey",
     "CREATE TABLE n (a INT, b INT, pa INT, pb INT, PRIMARY KEY (a, b), "
     "FOREIGN KEY (pa, pb) REFERENCES n(a, b))",
     true},
    {"ToCompositePrimaryKeyReversed",
     "CREATE TABLE n (a INT, b INT, pa INT, pb INT, PRIMARY KEY (a, b), "
     "FOREIGN KEY (pb, pa) REFERENCES n(b, a))",
     true},
    {"ToCompositeUnique",
     "CREATE TABLE n (a INT, b INT, pa INT, pb INT, UNIQUE (a, b), "
     "FOREIGN KEY (pa, pb) REFERENCES n(a, b))",
     true},
    {"ReferencedColumnDeclaredLater",
     "CREATE TABLE emp (boss INT REFERENCES emp(id), id INT PRIMARY KEY)", true},
    {"ColumnReferencesItself", "CREATE TABLE emp (id INT PRIMARY KEY REFERENCES emp(id))", true},
    {"BothQualified",
     "CREATE TABLE main.emp (id INT PRIMARY KEY, boss INT REFERENCES main.emp(id))", true},
    {"OnlyReferenceQualified",
     "CREATE TABLE emp (id INT PRIMARY KEY, boss INT REFERENCES main.emp(id))", true},
    {"OnlyTableQualified",
     "CREATE TABLE main.emp (id INT PRIMARY KEY, boss INT REFERENCES emp(id))", true},
    {"DifferentCase", "CREATE TABLE emp (id INT PRIMARY KEY, boss INT REFERENCES EMP(ID))", true},

    {"ToNonKeyColumn",
     "CREATE TABLE emp (id INT PRIMARY KEY, name TEXT, boss TEXT REFERENCES emp(name))", false,
     "no unique constraint matching given keys"},
    {"TableWithoutKeys", "CREATE TABLE emp (id INT, boss INT REFERENCES emp(id))", false,
     "no unique constraint matching given keys"},
    {"ToPartOfCompositePrimaryKey",
     "CREATE TABLE n (a INT, b INT, pa INT, PRIMARY KEY (a, b), FOREIGN KEY (pa) REFERENCES n(a))",
     false, "no unique constraint matching given keys"},
    {"ToPartOfCompositeUnique",
     "CREATE TABLE n (a INT, b INT, pa INT, UNIQUE (a, b), FOREIGN KEY (pa) REFERENCES n(a))",
     false, "no unique constraint matching given keys"},
    {"ToSupersetOfPrimaryKey",
     "CREATE TABLE n (a INT PRIMARY KEY, b INT, pa INT, pb INT, FOREIGN KEY (pa, pb) REFERENCES "
     "n(a, b))",
     false, "no unique constraint matching given keys"},
    {"ToPairOfSeparateUniqueColumns",
     "CREATE TABLE n (a INT UNIQUE, b INT UNIQUE, pa INT, pb INT, "
     "FOREIGN KEY (pa, pb) REFERENCES n(a, b))",
     false, "no unique constraint matching given keys"},
    {"MissingReferencedColumn",
     "CREATE TABLE emp (id INT PRIMARY KEY, boss INT REFERENCES emp(nope))", false,
     "referenced in foreign key constraint does not exist"},
    {"MissingSourceColumn",
     "CREATE TABLE emp (id INT PRIMARY KEY, FOREIGN KEY (nope) REFERENCES emp(id))", false,
     "referenced in foreign key constraint does not exist"},
    {"TypeMismatch", "CREATE TABLE emp (id INT PRIMARY KEY, boss TEXT REFERENCES emp(id))", false,
     "type does not match"},
    {"DuplicateTargetColumn",
     "CREATE TABLE n (a INT, b INT, pa INT, pb INT, PRIMARY KEY (a, b), "
     "FOREIGN KEY (pa, pb) REFERENCES n(a, a))",
     false, "must not contain duplicates"},
    {"CountMismatch",
     "CREATE TABLE emp (id INT PRIMARY KEY, x INT, y INT, FOREIGN KEY (x, y) REFERENCES emp(id))",
     false, "disagree"},
};
INSTANTIATE_TEST_SUITE_P(SelfReference, BinderCreateTableTest,
                         ::testing::ValuesIn(kSelfReferenceCases), CaseName);

// -------------------------------------------------------------------------
// Several foreign keys in one table
// -------------------------------------------------------------------------

const CreateTableCase kMultipleForeignKeyCases[] = {
    {"ToTwoTables",
     "CREATE TABLE t (uid INT REFERENCES users(id), aid INT REFERENCES accounts(id))", true},
    {"ToOtherTableAndSelf",
     "CREATE TABLE t (id INT PRIMARY KEY, uid INT REFERENCES users(id), parent INT REFERENCES "
     "t(id))",
     true},
    {"SameColumnTwoTargets", "CREATE TABLE t (id INT REFERENCES users(id) REFERENCES accounts(id))",
     true},
    {"SameForeignKeyTwice",
     "CREATE TABLE t (uid INT REFERENCES users(id), FOREIGN KEY (uid) REFERENCES users(id))", true},
    {"SingleAndComposite",
     "CREATE TABLE t (uid INT REFERENCES users(id), o INT, l INT, "
     "FOREIGN KEY (o, l) REFERENCES order_items(order_id, line_no))",
     true},

    // every foreign key is checked, not just the first
    {"SecondOneInvalid",
     "CREATE TABLE t (uid INT REFERENCES users(id), n TEXT REFERENCES users(name))", false,
     "no unique constraint matching given keys"},
    {"FirstOneInvalid",
     "CREATE TABLE t (n TEXT REFERENCES users(name), uid INT REFERENCES users(id))", false,
     "no unique constraint matching given keys"},
    {"SecondOneMissingTable",
     "CREATE TABLE t (uid INT REFERENCES users(id), x INT REFERENCES nope(id))", false,
     "does not exist"},
};
INSTANTIATE_TEST_SUITE_P(MultipleForeignKeys, BinderCreateTableTest,
                         ::testing::ValuesIn(kMultipleForeignKeyCases), CaseName);

// -------------------------------------------------------------------------
// Referential actions and MATCH
//
// The binder does not look at these: unsupported ones are rejected later by
// the transformer (ValidateFkActionType). They are here to make sure the
// parser accepts them and the binder lets them through.
// -------------------------------------------------------------------------

const CreateTableCase kForeignKeyActionCases[] = {
    {"NoAction", "CREATE TABLE t (uid INT REFERENCES users(id) ON DELETE NO ACTION)", true},
    {"Restrict",
     "CREATE TABLE t (uid INT REFERENCES users(id) ON DELETE RESTRICT ON UPDATE RESTRICT)", true},
    {"Cascade", "CREATE TABLE t (uid INT REFERENCES users(id) ON DELETE CASCADE)", true},
    {"SetNull", "CREATE TABLE t (uid INT REFERENCES users(id) ON DELETE SET NULL)", true},
    {"SetDefault", "CREATE TABLE t (uid INT DEFAULT 0 REFERENCES users(id) ON UPDATE SET DEFAULT)",
     true},
    {"MatchSimple", "CREATE TABLE t (uid INT REFERENCES users(id) MATCH SIMPLE)", true},
    {"MatchFull",
     "CREATE TABLE t (o INT, l INT, FOREIGN KEY (o, l) REFERENCES order_items(order_id, line_no) "
     "MATCH FULL)",
     true},
};
INSTANTIATE_TEST_SUITE_P(ForeignKeyActions, BinderCreateTableTest,
                         ::testing::ValuesIn(kForeignKeyActionCases), CaseName);

} // namespace