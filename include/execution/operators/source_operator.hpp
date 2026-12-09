#pragma once

#include "execution/operators/operator_base.hpp"
// TODO rewrite this again
namespace db7::execution {
class SourceOperator final : public OperatorBase {
private:
  parser::alias_oid_t alias_;
  std::vector<std::pair<ColumnBinding, SqlType>> scan_cols_;
  std::vector<bool> nullable_;

  // value of a fixed-size column at `row`: *(T *)(base + row * sizeof(T))
  static IRValue LoadSlot(CodeBuilder &cb, Value<u8 *> base, Value<u64> row, const SqlType &type) {
    Value<u8 *> addr = base + row * u64(type.PhysicalSize());
    if (type.ToPhysical() == PhysicalType::BOOL) // stored as a byte: load i8, compare
      return execution::Cast<bool>(Load(addr)).ir();
    return cb.Load(PayloadType(cb, type), addr.ir());
  }

  // bit `row` of the null bitmap: (bitmap[row / 8] >> (row % 8)) & 1
  static Value<bool> NullBit(Value<u8 *> bitmap, Value<u64> row) {
    Value<u8> byte = bitmap[row >> u64(3)];
    Value<u8> shift = execution::Cast<u8>(row & u64(7));
    return execution::Cast<bool>((byte >> shift) & u8(1));
  }

public:
  static constexpr OperatorType kType = SOURCE;
  SourceOperator(parser::alias_oid_t alias, std::vector<bool> nullable_by_col)
      : OperatorBase(kType), alias_(alias), nullable_(std::move(nullable_by_col)) {}
  ~SourceOperator() = default;

  const auto &ScanColumns() const { return scan_cols_; }

  void Generate(ExecutionContext &context, GenCallback callback) override {
    auto &cg = context.Codegen();
    auto &builder = cg.Builder();
    auto &map = context.ColsMap();

    // 1. which of the required columns belong to this FROM item, in a fixed order
    scan_cols_.clear();
    for (auto &[b, v] : map)
      if (b.table_index == alias_) scan_cols_.emplace_back(b, v.Type());

    // 2. void pipeline(u32 count, u8 **data, u8 **nulls)   -- one call per chunk
    IRFunction fn = cg.BeginFunction<void, uint32_t, u8 **, u8 **>("pipeline");
    Value<uint32_t> count(builder, fn->getArg(0));
    Value<u8 **> data(builder, fn->getArg(1));
    Value<u8 **> nulls(builder, fn->getArg(2));

    // 3. column base pointers: loaded once per chunk, before the loop
    std::vector<Value<u8 *>> col_data, col_nulls;
    for (size_t k = 0; k < scan_cols_.size(); k++) {
      col_data.push_back(data[k]);
      col_nulls.push_back(nulls[k]);
    }

    context.Codegen().For(Value<u32>(builder, 0u), count, [&](Value<u32> row32) {
      Value<u64> row = execution::Cast<u64>(row32);
      for (size_t k = 0; k < scan_cols_.size(); k++) {
        const auto &[binding, type] = scan_cols_[k];
        std::optional<Value<bool>> null;
        if (nullable_[scan_cols_[k].first.column_index])
          null = NullBit(col_nulls[k], row); // only for nullable columns
        context.ColsMap().insert_or_assign(
            binding, SqlValue(type, LoadSlot(builder, col_data[k], row, type), null));
      }
      callback(context);
    });

    builder.RetVoid();
    cg.EndFunction();

    context.SetResultFn(fn);
  }
};
} // namespace db7::execution