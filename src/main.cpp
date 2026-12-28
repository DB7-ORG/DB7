
#include "access/data_table.hpp"
#include "binder/bind_node_visitor.hpp"
#include "catalog/catalog_accessor.hpp"
#include "catalog/constraints/constraint.hpp"
#include "catalog/constraints/foreign_key_constraint.hpp"
#include "catalog/constraints/unique_constraint.hpp"
#include "catalog/database_catalog.hpp"
#include "catalog/dependency/dependency_list.hpp"
#include "catalog/entries/schema_catalog_entry.hpp"
#include "catalog/entries/table_catalog_entry.hpp"
#include "catalog/objects/column_list.hpp"
#include "common.hpp"
#include "execution/codegen/codegen.hpp"
#include "execution/codegen/expression_compiler.hpp"
#include "execution/execution_context.hpp"
#include "execution/executor.hpp"
#include "execution/query_context.hpp"
#include "optimizer/plan_generator.hpp"
#include "optimizer/query_to_operator_transformer.hpp"
#include "parser/create_statements/create_table_statement.hpp"
#include "profile.hpp"
#include "shared/arena/fixed_bump_arena.hpp"
#include "shared/arena/object_pool.hpp"
#include "shared/types/sql_type_defs.hpp"
#include "shared/types/type_defs.hpp"
#include "storage/buffer_pool/iostream.hpp"
#include "storage/storage_manager.hpp"
#include "transaction/transaction_manager.hpp"

#include "common.hpp"
#include "execution/compilers/compiler.hpp"
#include "parser/postgres_parser.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fmt/core.h>
#include <fstream>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>
#include <span>
#include <string>
#include <thread>
#include <tpde-llvm/LLVMCompiler.hpp>
#include <vector>

using namespace db7;

[[maybe_unused]] static inline u64 now_ns() {
  std::atomic_signal_fence(std::memory_order_seq_cst);

  timespec ts;
  clock_gettime(CLOCK_MONOTONIC_RAW, &ts);

  std::atomic_signal_fence(std::memory_order_seq_cst);

  return u64(ts.tv_sec) * 1000000000ull + ts.tv_nsec;
}

using namespace db7;

template <typename Fn>
inline double run_parallel(unsigned nthreads, Fn &&fn) {
  std::atomic<unsigned> ready{0};
  std::atomic<bool> go{false};
  std::vector<std::thread> ts;
  ts.reserve(nthreads);

  for (unsigned t = 0; t < nthreads; t++) {
    ts.emplace_back([&, t] {
      ready.fetch_add(1, std::memory_order_acq_rel);
      while (!go.load(std::memory_order_acquire)) { /* spin */
      }
      fn(t);
    });
  }
  while (ready.load(std::memory_order_acquire) < nthreads) { /* spin */
  }
  auto t0 = std::chrono::steady_clock::now();
  go.store(true, std::memory_order_release);
  for (auto &th : ts) th.join();
  auto t1 = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::nano>(t1 - t0).count();
}

inline unsigned default_threads() {
  unsigned n = std::thread::hardware_concurrency();
  return n ? n : 4;
}

int main3() {
  const std::string query = "SELECT id, name FROM users WHERE id > 10 ORDER BY name LIMIT 5";

  try {
    auto result = parser::PostgresParser::BuildParseTree(query);
    for (auto statement : result->GetStatements()) {
      // Quick way to see the whole tree
      // std::cout << statement->ToJson().dump(2) << "\n";

      if (statement->GetType() == parser::StatementType::SELECT) {
        auto select = statement.CastManagedPointerTo<parser::SelectStatement>();
        auto j = select->ToJson();
        std::cout << j.dump(2) << "\n";
        std::cout << "table: " << select->GetSelectTable()->GetTableName() << "\n";

        for (auto column : select->GetSelectColumns()) {
          column->DeriveExpressionName();
          std::cout << "column: " << column->GetExpressionName() << "\n";
        }
      }
    }
  } catch (const ParserException &e) {
    // Syntax errors and unsupported features end up here
    std::cerr << "parse error at position " << e.GetCursorPos() << ": " << e.what() << "\n";
    return 1;
  } catch (const Exception &e) {
    std::cerr << e << "\n";
    return 1;
  }
  return 0;
}

int main2() {
  using namespace db7::catalog;

  storage::StorageManager storage(".data");

  db7::transaction::TimestampManager timestamp_manager;

  db7::shared::ObjectPool<shared::FixedBumpArena> pool(10'000, 2000);

  db7::transaction::TransactionManager txn_manager(&timestamp_manager, &storage.GetBufferPool(),
                                                   &storage.GetVersionManager(), &pool);

  auto context = txn_manager.BeginTransaction();

  auto catalogName = Identifier("katalog");
  auto catalog = DatabaseCatalog(storage, catalogName);

  auto schema_name = Identifier("schema_default");
  auto schema = catalog.CreateSchema(*context, schema_name);
  auto &schema_entry = schema->Cast<SchemaCatalogEntry>();

  /////
  auto cust_tbl_name = Identifier("customers");
  ColumnList columns_cust;
  columns_cust.AddColumn({"id", SqlType(SqlTypeId::BigInt)});
  UniqueConstraint pk({"id"}, true);
  columns_cust.AddColumn({"name", SqlType(SqlTypeId::Varchar)});

  CreateTableInfo customer_info(schema_entry, cust_tbl_name);
  customer_info.columns = std::move(columns_cust);
  customer_info.constraints.push_back(pk.Copy());
  auto table_customer = catalog.CreateTable(*context, customer_info, schema_entry);
  TableCatalogEntry &customers = table_customer->Cast<TableCatalogEntry>();

  // CreateIndexInfo customer_index_info;
  // customer_index_info.table = tbl_name;
  // customer_index_info.index_name = "customer index";
  // customer_index_info.constraint_type = IndexConstraintType::PRIMARY;
  // customer_index_info.column_ids = {0};

  // auto index_customer = catalog.CreateIndex(*context, customer_index_info, customers);

  // (void)index_customer;
  ////

  auto orders_tbl_name = Identifier("orders");
  ColumnList columns;
  columns.AddColumn({"order_id", SqlType(SqlTypeId::BigInt)});
  UniqueConstraint pk2({"order_id"}, true);
  columns.AddColumn({"product_name", SqlType(SqlTypeId::Varchar)});
  columns.AddColumn({"customer_id", SqlType(SqlTypeId::BigInt)});

  ForeignKeyInfo key_info;
  key_info.type = ForeignKeyType::FK_TYPE_FOREIGN_KEY_TABLE;
  key_info.schema = schema_name;
  key_info.table = cust_tbl_name;
  key_info.pk_keys = {0};
  key_info.fk_keys = {2};
  auto costraint = std::make_unique<ForeignKeyConstraint>(
      std::vector<Identifier>{
          std::vector<Identifier>{"id"},
      },
      std::vector<Identifier>{
          std::vector<Identifier>{"customer_id"},
      },
      std::move(key_info));
  std::vector<std::unique_ptr<catalog::Constraint>> constraints;
  constraints.push_back(pk2.Copy());
  constraints.push_back(std::move(costraint));

  LogicalDependencyList deps;

  CreateTableInfo info(schema_entry, orders_tbl_name);
  info.columns = std::move(columns);
  info.constraints = std::move(constraints);
  info.dependencies = std::move(deps);

  auto table_orders = catalog.CreateTable(*context, info, schema_entry);
  auto &orders = table_orders->Cast<TableCatalogEntry>();
  std::cout << "CREATED OK" << std::endl;
  {
    // insert to customer
    auto *initializer = customers.storage->Initializer();
    auto *chunk = DataChunk::BuildDataChunk(initializer, 0);
    u64 id = 1;
    std::string name = "jovan katanic";
    chunk->WriteByIdxNullCheck(0, std::span<byte>(reinterpret_cast<byte *>(&id), sizeof(u64)));
    chunk->WriteVarlenByIdx(1, std::span<byte>(reinterpret_cast<byte *>(name.data()), name.size()));
    bool r = customers.storage->Insert(*context, customers, chunk);
    if (!r) { throw CATALOG_EXCEPTION(""); }
  }
  {
    // insert to orders
    auto *initializer2 = orders.storage->Initializer();
    u64 order_id = 1;
    std::string product_name = "neki proizvod "; // sa jako dugackim imenom";
    u64 customer_id = 1;
    auto *chunk2 = DataChunk::BuildDataChunk(initializer2, 0);

    chunk2->WriteByIdxNullCheck(0,
                                std::span<byte>(reinterpret_cast<byte *>(&order_id), sizeof(u64)));
    chunk2->WriteVarlenByIdx(
        1, std::span<byte>(reinterpret_cast<byte *>(product_name.data()), product_name.size()));
    chunk2->WriteByIdxNullCheck(
        2, std::span<byte>(reinterpret_cast<byte *>(&customer_id), sizeof(u64)));
    bool r = orders.storage->Insert(*context, orders, chunk2);
    if (!r) { throw CATALOG_EXCEPTION(""); }
  }

  {
    // delete from customer
    auto entry =
        catalog.GetEntry(*context, schema_name, {CatalogType::TABLE_ENTRY, orders_tbl_name});
    TableCatalogEntry &o = entry->Cast<TableCatalogEntry>();
    bool r = o.storage->Delete(*context, o, {0, 1});
    if (!r) { throw CATALOG_EXCEPTION(""); }
  }

  {
    // delete from customer
    auto entry = catalog.GetEntry(*context, schema_name, {CatalogType::TABLE_ENTRY, cust_tbl_name});
    TableCatalogEntry &c = entry->Cast<TableCatalogEntry>();
    bool r = c.storage->Delete(*context, c, {0, 1});
    if (!r) { throw CATALOG_EXCEPTION(""); }
  }
  //////////////////////2
  {
    // insert to customer
    auto *initializer = customers.storage->Initializer();
    auto *chunk = DataChunk::BuildDataChunk(initializer, 0);
    u64 id = 1;
    std::string name = "jovan katanic";
    chunk->WriteByIdxNullCheck(0, std::span<byte>(reinterpret_cast<byte *>(&id), sizeof(u64)));
    chunk->WriteVarlenByIdx(1, std::span<byte>(reinterpret_cast<byte *>(name.data()), name.size()));
    bool r = customers.storage->Insert(*context, customers, chunk);
    if (!r) { throw CATALOG_EXCEPTION(""); }
  }

  {
    // insert to orders
    auto *initializer2 = orders.storage->Initializer();
    u64 order_id = 1;
    std::string product_name = "neki proizvod "; // sa jako dugackim imenom";
    u64 customer_id = 1;
    auto *chunk2 = DataChunk::BuildDataChunk(initializer2, 0);

    chunk2->WriteByIdxNullCheck(0,
                                std::span<byte>(reinterpret_cast<byte *>(&order_id), sizeof(u64)));
    chunk2->WriteVarlenByIdx(
        1, std::span<byte>(reinterpret_cast<byte *>(product_name.data()), product_name.size()));
    chunk2->WriteByIdxNullCheck(
        2, std::span<byte>(reinterpret_cast<byte *>(&customer_id), sizeof(u64)));
    bool r = orders.storage->Insert(*context, orders, chunk2);
    if (!r) { throw CATALOG_EXCEPTION(""); }
  }

  {
    std::vector<ChunkColumn> columns = {{1, SizeOf(db7::PhysicalType::STRING)}};
    auto initializer2 = orders.storage->Initializer(columns);
    auto *chunk = DataChunk::BuildDataChunk(initializer2.get(), 0);
    std::string product_name = "neki drugi";
    chunk->WriteVarlenByIdx(
        0, std::span<byte>(reinterpret_cast<byte *>(product_name.data()), product_name.size()));
    bool r = orders.storage->Update(*context, orders, {1, 1}, chunk);
    if (!r) { throw CATALOG_EXCEPTION(""); }
  }

  {
    std::vector<ChunkColumn> columns = {{0, SizeOf(PhysicalType::I64)},
                                        {2, SizeOf(PhysicalType::I64)}};
    auto initializer2 = orders.storage->Initializer(columns);
    auto *chunk = DataChunk::BuildDataChunk(initializer2.get(), 0);
    u64 order_id = 2;
    u64 customer_id = 2;
    chunk->WriteByIdxNullCheck(0,
                               std::span<byte>(reinterpret_cast<byte *>(&order_id), sizeof(u64)));
    chunk->WriteByIdxNullCheck(
        1, std::span<byte>(reinterpret_cast<byte *>(&customer_id), sizeof(u64)));
    bool r = orders.storage->Update(*context, orders, {1, 1}, chunk);
    if (!r) { throw CATALOG_EXCEPTION(""); }
  }
  return 0;
}

void FillTable(const char *path, u32 first, u32 npages) {
  int fd = open(path, O_WRONLY);
  DB7_ASSERT(fd >= 0, "open failed");

  constexpr u32 kChunk = 128;
  std::vector<u8> buf(size_t(kChunk) * DB7_PAGE_SIZE, 0xAB);

  const u32 end = first + npages;
  for (u32 p = first; p < end; p += kChunk) {
    u32 cnt = std::min(kChunk, end - p);
    for (u32 k = 0; k < cnt; k++) {
      u32 pid = p + k;
      std::memcpy(buf.data() + size_t(k) * DB7_PAGE_SIZE, &pid, sizeof pid);
    }
    ssize_t w = pwrite(fd, buf.data(), size_t(cnt) * DB7_PAGE_SIZE, off_t(p - 1) * DB7_PAGE_SIZE);
    DB7_ASSERT(w == ssize_t(cnt) * DB7_PAGE_SIZE, "pwrite failed");
  }

  fsync(fd);
  close(fd);
}
#include <sys/resource.h>
double CpuSeconds() {
  rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  auto s = [](timeval t) { return double(t.tv_sec) + double(t.tv_usec) / 1e6; };
  return s(ru.ru_utime) + s(ru.ru_stime);
}

int main7() {
  using namespace db7::catalog;

  storage::StorageManager storage(".data");

  db7::transaction::TimestampManager timestamp_manager;

  db7::shared::ObjectPool<shared::FixedBumpArena> pool(10'000, 2000);

  db7::transaction::TransactionManager txn_manager(&timestamp_manager, &storage.GetBufferPool(),
                                                   &storage.GetVersionManager(), &pool);

  auto context = txn_manager.BeginTransaction();

  auto catalogName = Identifier("katalog");
  auto catalog = DatabaseCatalog(storage, catalogName);

  auto schema_name = Identifier("schema_default");
  auto schema = catalog.CreateSchema(*context, schema_name);
  auto &schema_entry = schema->Cast<SchemaCatalogEntry>();

  /////
  auto cust_tbl_name = Identifier("customers");
  ColumnList columns_cust;
  columns_cust.AddColumn({"id", SqlType(SqlTypeId::BigInt)});
  UniqueConstraint pk({"id"}, true);
  columns_cust.AddColumn({"name", SqlType(SqlTypeId::Varchar)});

  CreateTableInfo customer_info(schema_entry, cust_tbl_name);
  customer_info.columns = std::move(columns_cust);
  customer_info.constraints.push_back(pk.Copy());
  auto table_customer = catalog.CreateTable(*context, customer_info, schema_entry);
  TableCatalogEntry &customers = table_customer->Cast<TableCatalogEntry>();

  std::cout << customers.storage->GetTableId() << std::endl;

  constexpr u32 kThreads = 16;      // ≈ batches in flight; try 1, 4, 16, 32
  constexpr u32 kPages = 64'000;    // 500 MB; each page is read exactly once
  constexpr u32 kN = 8;             // pages per batch
  constexpr bool kVectored = true;  // false = solution A, true = solution B
  constexpr u32 kFirstPid = 1 + 64; // skip pages the catalog may own

  const u32 tbl = u32(customers.storage->GetTableId());
  char path[256];
  std::snprintf(path, sizeof path, ".data/table_%u.db", tbl);
  FillTable(path, kFirstPid, kPages);

  auto &buffer_pool = storage.GetBufferPool();
  auto &disk_scheduler = storage.GetDiskScheduler();
  const u32 nbatches = kPages / kN;
  std::atomic<bool> go{false};
  std::atomic<u32> ready{0};

  auto worker = [&](u32 t) {
    storage::Page *state[IO_MAX_COMBINE];
    disk_scheduler.RegisterThread();
    ready.fetch_add(1, std::memory_order_release);
    while (!go.load(std::memory_order_acquire)) std::this_thread::yield();

    // this thread's batches: [b_begin, b_end)
    const u32 per = nbatches / kThreads;
    const u32 b_begin = t * per;
    const u32 b_end = (t == kThreads - 1) ? nbatches : b_begin + per;

    u32 next_pg = kFirstPid + b_begin * kN;
    const u32 pg_end = kFirstPid + b_end * kN;
    storage::AccessStrategy strategy(db7::storage::AccessStrategyType::NORMAL);
    storage::PinOptions opts(PageKind::Heap, strategy);
    storage::ReadIoStream stream(
        &buffer_pool, strategy, tbl,
        [&next_pg, pg_end]() { return next_pg < pg_end ? next_pg++ : storage::INVALID_BLOCK; }, 32);

    for (u32 b = b_begin; b < b_end; b++) {
      u32 first = kFirstPid + b * kN;

      if (kVectored) {
        for (u32 done = 0; done < kN;) { // PinRange may stop early at a hit
          db7::storage::PageIdentifier firstid = {tbl, first + done};
          auto r = buffer_pool.PinRange({firstid, kN - done}, state + done, opts);
          done += r.count;
        }
      } else {
        for (u32 j = 0; j < kN; j++) { state[j] = buffer_pool.Pin({tbl, first + j}, opts); }
      }

      for (u32 j = 0; j < kN; j++) {
        // state[j]->WaitIO();
        // u32 stamp;
        // std::memcpy(&stamp, state[j]->GetData(), sizeof stamp);
        // if (stamp != first + j) {
        //   std::fprintf(stderr, "wrong page: expected %u got %u\n", first + j, stamp);
        //   std::abort();
        // }
        buffer_pool.Unpin(state[j], false);
      }
    }
  };

  std::vector<std::thread> threads;
  for (u32 t = 0; t < kThreads; t++) threads.emplace_back(worker, t);
  while (ready.load(std::memory_order_acquire) < kThreads) std::this_thread::yield();

  double cpu0 = CpuSeconds();
  auto start = now_ns();
  go.store(true, std::memory_order_release); // all threads start together
  for (auto &t : threads) t.join();
  auto end = now_ns();
  double cpu = CpuSeconds() - cpu0;

  double secs = (end - start) / 1e9;
  double mb = double(kPages) * DB7_PAGE_SIZE / 1e6;
  printf("%s threads=%u n=%u: %.1f ms, %.0f MB/s, cpu %.2f us/page\n",
         kVectored ? "readv" : "single", kThreads, kN, secs * 1e3, mb / secs, cpu * 1e6 / kPages);

  storage.GetDiskScheduler().Stop();

  return 0;
}
#include <bit>
#include <variant>

// 8-byte input slot -> value of the column's type
static execution::IRValue FromSlot(execution::CodeBuilder &cb, execution::Value<int64_t> raw,
                                   const SqlType &t) {
  switch (t.ToPhysical()) {
  case PhysicalType::BOOL: return execution::Cast<bool>(raw).ir();
  case PhysicalType::F64: return cb.Bitcast(raw.ir(), cb.Type<double>());
  case PhysicalType::I64:
  case PhysicalType::U64: return raw.ir();
  case PhysicalType::I128: return cb.SExt(raw.ir(), cb.Type<__int128>());
  default: return cb.Trunc(raw.ir(), execution::PayloadType(cb, t)); // narrower integers
  }
}

// value of any type -> 64 bits for the return
static execution::IRValue ToSlot(execution::CodeBuilder &cb, const execution::SqlValue &r) {
  execution::IRType i64 = cb.Type<int64_t>();
  switch (r.Type().ToPhysical()) {
  case PhysicalType::BOOL:
  case PhysicalType::U8:
  case PhysicalType::U16:
  case PhysicalType::U32: return cb.ZExt(r.IR(), i64);
  case PhysicalType::F64: return cb.Bitcast(r.IR(), i64);
  case PhysicalType::I64:
  case PhysicalType::U64: return r.IR();
  case PhysicalType::I128: return cb.Trunc(r.IR(), i64);
  default: return cb.SExt(r.IR(), i64); // I8 / I16 / I32
  }
}

static void PrintResult(int64_t bits, const SqlType &t) {

  if (t.id == SqlTypeId::Decimal) {
    int64_t p10 = 1;
    for (int i = 0; i < t.scale; i++) p10 *= 10;
    const int64_t whole = bits / p10, frac = std::abs(bits % p10);
    if (bits < 0 && whole == 0) std::cout << '-'; // -0.25 has whole part 0
    std::cout << whole;
    if (t.scale > 0) std::cout << '.' << std::setw(t.scale) << std::setfill('0') << frac;
    std::cout << '\n';
    return;
  }
  switch (t.ToPhysical()) {
  case PhysicalType::BOOL: std::cout << (bits ? "true" : "false"); break;
  case PhysicalType::F64: std::cout << std::bit_cast<double>(bits); break;
  case PhysicalType::U8:
  case PhysicalType::U16:
  case PhysicalType::U32:
  case PhysicalType::U64: std::cout << static_cast<uint64_t>(bits); break;
  default: std::cout << bits;
  }
  std::cout << '\n';
}
int main9() {
  // Column types and nullability come from the catalog (columns_cust below).
  // Note: if the binder still ignores the schema qualifier, use schema "main" and "FROM t".
  std::string sql = "SELECT a + CAST(b AS DOUBLE PRECISION) FROM schema_default.t";

  // test input per column name, and which columns are NULL in this row
  std::unordered_map<std::string, std::variant<int64_t, double>> input = {{"a", int64_t{12345}},
                                                                          {"b", int64_t{12}}};
  std::unordered_set<std::string> null_input = {}; // e.g. {"a"}; only affects nullable columns

  storage::StorageManager storage(".data");

  db7::transaction::TimestampManager timestamp_manager;

  db7::shared::ObjectPool<shared::FixedBumpArena> pool(10'000, 2000);

  db7::transaction::TransactionManager txn_manager(&timestamp_manager, &storage.GetBufferPool(),
                                                   &storage.GetVersionManager(), &pool);

  auto context = txn_manager.BeginTransaction();

  auto catalogName = Identifier("katalog");
  auto catalog = catalog::DatabaseCatalog(storage, catalogName);

  auto schema_name = Identifier("schema_default");
  auto schema = catalog.CreateSchema(*context, schema_name);
  auto &schema_entry = schema->Cast<db7::catalog::SchemaCatalogEntry>();

  auto tbl_name = Identifier("t");
  db7::catalog::ColumnList columns_cust;
  columns_cust.AddColumn({"a", SqlType(SqlTypeId::BigInt)});
  columns_cust.AddColumn({"b", SqlType(SqlTypeId::SmallInt)});

  db7::catalog::CreateTableInfo customer_info(schema_entry, tbl_name);
  customer_info.columns = std::move(columns_cust);
  auto table_ = catalog.CreateTable(*context, customer_info, schema_entry);
  (void)table_;
  auto &tbl = table_->Cast<catalog::TableCatalogEntry>();
  std::unordered_map<std::string, bool> nullable_by_name;
  for (auto &col : tbl.GetColumns()) {
    // check nullable
    (void)col;
  }

  auto accessor = catalog::CatalogAccessor(ManagedPointer(&catalog), *context);

  try {
    // ---- parse + bind -----------------------------------------------------
    auto result = parser::PostgresParser::BuildParseTree(sql);
    ManagedPointer<parser::SelectStatement> select;
    for (auto statement : result->GetStatements()) {
      if (statement->GetType() == parser::StatementType::SELECT) {
        select = statement.CastManagedPointerTo<parser::SelectStatement>();
        break;
      }
    }
    if (!select) throw std::runtime_error("no SELECT statement");

    auto visitor = binder::BindNodeVisitor(ManagedPointer(&accessor));
    visitor.BindNameToNode(ManagedPointer(result), nullptr, nullptr);

    ManagedPointer<parser::AbstractExpression> expr = select->GetSelectColumns()[0];

    // column oid -> column name, read from the bound tree (single table, so oids are unique)
    std::unordered_map<int64_t, Identifier> oid_to_name;
    std::function<void(ManagedPointer<parser::AbstractExpression>)> collect =
        [&](ManagedPointer<parser::AbstractExpression> e) {
          if (e->GetExpressionType() == parser::ExpressionType::COLUMN_VALUE) {
            auto c = e.CastManagedPointerTo<parser::ColumnValueExpression>();
            oid_to_name[static_cast<int64_t>(c->GetColumnOid())] = c->GetColumnName();
          }
          for (auto child : e->GetChildren()) collect(child);
        };
    collect(expr);

    // ---- module + context -------------------------------------------------
    llvm::LLVMContext ctx;
    llvm::Module mod("playground", ctx);
    llvm::Triple triple(llvm::sys::getProcessTriple());
    mod.setTargetTriple(triple); // TPDE needs it

    execution::ExecutionContext context(mod);
    execution::Codegen &cg = context.Codegen();
    execution::CodeBuilder &cb = cg.Builder();

    // ---- produce: one placeholder per column the expression reads ---------
    context.AddExpressionColumns(*expr);

    // ---- function: int64_t eval(int64_t *vals, uint8_t *nulls, uint8_t *out_null)
    llvm::Function *fn = cg.BeginFunction<int64_t, int64_t *, uint8_t *, uint8_t *>("eval");
    execution::Value<int64_t *> vals(cb, fn->getArg(0));
    execution::Value<uint8_t *> nulls(cb, fn->getArg(1));

    // ---- consume: slot i = i-th column the expression reads ----------------
    std::vector<std::string> cols; // slot -> column name
    for (auto &[binding, v] : context.ColsMap()) {
      const int64_t i = static_cast<int64_t>(cols.size());
      const std::string &name =
          cols.emplace_back(oid_to_name.at(static_cast<int64_t>(binding.column_index)));

      const SqlType t = v.Type(); // type and nullability from the binder/catalog
      std::optional<execution::Value<bool>> null;
      if (nullable_by_name.contains(name)) null = execution::Cast<bool>(nulls[i]);

      v = execution::SqlValue(t, FromSlot(cb, vals[i], t), null);
    }
    const size_t n = cols.size();

    // ---- compile the expression ---------------------------------------------
    execution::SqlValue r({});
    {
      // new function/module each time, or the same one, whichever matches real use
      MeasureScope m("ExprCompile");
      r = context.ExprCompiler().Compile(*expr);
    }
    const SqlType result_type = r.Type();
    std::cout << SqlTypeName(result_type) << ": ";

    execution::Value<bool> is_null = r.Null() ? *r.Null() : execution::Value<bool>(cb, false);
    cb.Store(execution::Cast<uint8_t>(is_null).ir(), fn->getArg(2));
    cb.Ret(ToSlot(cb, r));
    cg.EndFunction();

    // ---- compile ------------------------------------------------------------
    // Backend and debugging come from DB7_JIT_* env vars; or set them here:
    //   execution::JitOptions opts; opts.backend = execution::Backend::Llvm; opts.debug = true;
    auto compiler = execution::MakeCompiler(execution::Backend::Llvm);
    std::unique_ptr<execution::CompiledModule> code;
    {
      MeasureScope m("Backend");
      code = compiler->Compile(mod, execution::OptLevel::O0); // may modify `mod`
    }

    using EvalFn = int64_t (*)(int64_t *, uint8_t *, uint8_t *);
    auto eval = code->Get<EvalFn>("eval"); // valid while `code` is alive

    // ---- run --------------------------------------------------------------
    std::vector<int64_t> values(n);
    std::vector<uint8_t> null_flags(n);
    for (size_t i = 0; i < n; i++) {
      const auto &in = input.at(cols[i]);
      values[i] = std::holds_alternative<double>(in) ? std::bit_cast<int64_t>(std::get<double>(in))
                                                     : std::get<int64_t>(in);
      null_flags[i] = null_input.count(cols[i]) ? 1 : 0;
    }
    uint8_t out_null = 0;
    int64_t res = eval(values.data(), null_flags.data(), &out_null);

    if (out_null)
      std::cout << "NULL\n";
    else
      PrintResult(res, result_type);

  } catch (const std::exception &ex) {
    std::cerr << "error: " << ex.what() << '\n';
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

int main8() {
  // Column types and nullability come from the catalog (columns_cust below).
  // Note: if the binder still ignores the schema qualifier, use schema "main" and "FROM t".
  std::string sql = R"sql(
    WITH big_orders AS (
      SELECT b FROM schema_default.t WHERE a > 1000
    )
    SELECT t.a + big_orders.b FROM schema_default.t, big_orders
  )sql";

  // test input per column name, and which columns are NULL in this row
  std::unordered_map<std::string, std::variant<int64_t, double>> input = {{"a", int64_t{12345}},
                                                                          {"b", int64_t{12}}};
  std::unordered_set<std::string> null_input = {}; // e.g. {"a"}; only affects nullable columns

  storage::StorageManager storage(".data");

  db7::transaction::TimestampManager timestamp_manager;

  db7::shared::ObjectPool<shared::FixedBumpArena> pool(10'000, 2000);

  db7::transaction::TransactionManager txn_manager(&timestamp_manager, &storage.GetBufferPool(),
                                                   &storage.GetVersionManager(), &pool);

  auto context = txn_manager.BeginTransaction();

  auto catalogName = Identifier("katalog");
  auto catalog = catalog::DatabaseCatalog(storage, catalogName);

  auto schema_name = Identifier("schema_default");
  auto schema = catalog.CreateSchema(*context, schema_name);
  auto &schema_entry = schema->Cast<db7::catalog::SchemaCatalogEntry>();

  auto tbl_name = Identifier("t");
  db7::catalog::ColumnList columns_cust;
  columns_cust.AddColumn({"a", SqlType(SqlTypeId::BigInt)});
  columns_cust.AddColumn({"b", SqlType(SqlTypeId::SmallInt)});

  db7::catalog::CreateTableInfo customer_info(schema_entry, tbl_name);
  customer_info.columns = std::move(columns_cust);
  auto table_ = catalog.CreateTable(*context, customer_info, schema_entry);
  (void)table_;

  auto accessor = catalog::CatalogAccessor(ManagedPointer(&catalog), *context);

  // ---- parse + bind -----------------------------------------------------
  auto result = parser::PostgresParser::BuildParseTree(sql);
  ManagedPointer<parser::SelectStatement> select;
  for (auto statement : result->GetStatements()) {
    if (statement->GetType() == parser::StatementType::SELECT) {
      select = statement.CastManagedPointerTo<parser::SelectStatement>();
      break;
    }
  }
  if (!select) throw std::runtime_error("no SELECT statement");

  auto visitor = binder::BindNodeVisitor(ManagedPointer(&accessor));
  visitor.BindNameToNode(ManagedPointer(result), nullptr, nullptr);
  return 0;
}

void CreateTable(Identifier table, std::string sql, binder::BindNodeVisitor &visitor) {
  // parser
  auto result = parser::PostgresParser::BuildParseTree(std::move(sql));

  // binder
  visitor.BindNameToNode(ManagedPointer(result), nullptr, nullptr);

  // optimizer
  QueryArena arena;
  auto opt =
      optimizer::QueryToOperatorTransformer(arena, visitor.Catalog(), ManagedPointer(result));
  opt.Visit(result->GetStatement(0).CastManagedPointerTo<parser::CreateTableStatement>());
  auto node = opt.TakeResult();

  // planner
  optimizer::PlanGenerator plangen;
  node->Contents()->Accept(ManagedPointer<optimizer::OperatorVisitor>(&plangen));
  auto plan = plangen.TakeResult();

  execution::QueryContext cc;
  execution::parallel::TaskScheduler scheduler;
  execution::Completion comp;
  comp.fn = [](void *) { std::puts("query done"); };
  comp.ctx = nullptr;
  execution::DDLEXecutor ex(cc, visitor.Catalog());
  ex.Execute(ManagedPointer(plan));

  if (!visitor.Catalog()->GetTable(DEFAULT_SCHEMA, table)) { throw CATALOG_EXCEPTION("WRONG"); }
}

int main() {
  std::string sql = R"(
                      SELECT u.id, o.id
                      FROM users u LEFT JOIN orders o
                        ON o.user_id = u.id
                        AND EXISTS (SELECT 1 FROM customer c WHERE c.id = u.id AND c.age = o.total)
                    )";
  storage::StorageManager storage(".data");

  db7::transaction::TimestampManager timestamp_manager;

  db7::shared::ObjectPool<shared::FixedBumpArena> pool(10'000, 2000);

  db7::transaction::TransactionManager txn_manager(&timestamp_manager, &storage.GetBufferPool(),
                                                   &storage.GetVersionManager(), &pool);

  auto context = txn_manager.BeginTransaction();

  auto catalogName = Identifier("katalog");
  auto catalog = catalog::DatabaseCatalog(storage, catalogName);

  auto obj = catalog::CatalogAccessor(ManagedPointer(&catalog), *context);
  auto accessor = ManagedPointer(&obj);
  auto visitor = binder::BindNodeVisitor(accessor);

  auto schema_name = Identifier(DEFAULT_SCHEMA);
  catalog.CreateSchema(*context, schema_name);

  CreateTable("users", "CREATE TABLE users (id INT, name INT)", visitor);
  CreateTable("orders", "CREATE TABLE orders (id INT, user_id INT, total INT)", visitor);
  CreateTable("customer", "CREATE TABLE customer (id INT, age INT)", visitor);

  // parser
  auto result = parser::PostgresParser::BuildParseTree(sql);

  // binder
  visitor.BindNameToNode(ManagedPointer(result), nullptr, nullptr);

  // optimizer
  QueryArena arena;
  auto opt = optimizer::QueryToOperatorTransformer(arena, accessor, ManagedPointer(result));
  opt.Visit(result->GetStatement(0).CastManagedPointerTo<parser::SelectStatement>());
  auto node = opt.TakeResult();

  std::ofstream file("./tools/plan_viewer/plan.json");
  file << node->ToJson().dump(2) << '\n';

  // planner
  // optimizer::PlanGenerator plangen;
  // node->Contents()->Accept(ManagedPointer<optimizer::OperatorVisitor>(&plangen));
  // auto plan = plangen.TakeResult();

  // execution::QueryContext cc;
  // execution::parallel::TaskScheduler scheduler;
  // execution::Completion comp;
  // comp.fn = [](void *) { std::puts("query done"); };
  // comp.ctx = nullptr;
  // execution::DDLEXecutor ex(cc, accessor);
  // ex.Execute(ManagedPointer(plan));

  // auto info = catalog::EntryLookupInfo(catalog::CatalogType::TABLE_ENTRY, "t");
  // if (!catalog.GetEntry(*context, DEFAULT_SCHEMA, info)) { throw CATALOG_EXCEPTION("WRONG"); }

  return 0;
}