#pragma once

#include "execution/codegen/codegen.hpp"
#include "execution/codegen/expression_compiler.hpp"

namespace db7::execution {

class ExecutionContext {
private:
  ColumnsMap cols_map_;
  execution::Codegen codegen_;
  ExpressionCompiler expr_compiler_;
  /** Result of that u  get after compiling the code */
  IRFunction fn_ = nullptr;

public:
  ExecutionContext(llvm::Module &mod) : codegen_(mod), expr_compiler_(codegen_, cols_map_) {}
  ExecutionContext(const ExecutionContext &) = delete;
  ExecutionContext &operator=(const ExecutionContext &) = delete;

  Codegen &Codegen() { return codegen_; }
  ColumnsMap &ColsMap() { return cols_map_; }
  ExpressionCompiler &ExprCompiler() { return expr_compiler_; }

  ColumnBinding BindingOf(const parser::ColumnValueExpression &col) {
    const parser::AliasType &table = col.GetTableAlias();
    DB7_ASSERT(table.IsSerialNoValid(), "Invalid serial");
    return ColumnBinding{table.GetSerialNo(), col.GetColumnOid()};
  }

  void AddExpressionColumns(const parser::AbstractExpression &node) {
    if (node.GetExpressionType() == parser::ExpressionType::COLUMN_VALUE) {
      auto &col_val = static_cast<const parser::ColumnValueExpression &>(node);
      cols_map_.try_emplace(BindingOf(col_val), SqlValue(col_val.GetReturnValueType()));
    }
    for (size_t i = 0; i < node.GetChildrenSize(); i++) AddExpressionColumns(*node.GetChild(i));
  }

  void SetResultFn(IRFunction fn) { fn_ = fn; }
  IRFunction GetResultFn() const { return fn_; }
};
} // namespace db7::execution