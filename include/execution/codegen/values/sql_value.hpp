#pragma once

#include "execution/codegen/code_builder.hpp"
#include "execution/codegen/values/value.hpp"
#include "shared/types/sql_type_defs.hpp"

namespace db7::execution {

class SqlValue {
private:
  SqlType type_;
  IRValue value_;                   // payload, see table below
  std::optional<Value<bool>> null_; // empty = can't be NULL; no code emitted
public:
  SqlValue(SqlType type) : type_(type) {}

  SqlValue(SqlType type, IRValue value, std::optional<Value<bool>> null)
      : type_(type), value_(value), null_(std::move(null)) {}

  const SqlType &Type() const { return type_; }
  IRValue IR() const { return value_; }
  const std::optional<Value<bool>> &Null() const { return null_; }
  bool MaybeNull() const { return null_.has_value(); }

  template <class T>
  Value<T> As(CodeBuilder &cb) const {
    return {cb, value_};
  }
};

} // namespace db7::execution