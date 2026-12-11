#pragma once

#include "common.hpp"
#include "shared/macro_helper.hpp"

namespace db7::optimizer {

enum class OperatorType : u8 { INVALID, CREATE_TABLE };

class AbstractOptimizerNodeContents {
protected:
  OperatorType type_;

public:
  AbstractOptimizerNodeContents() = default;

  explicit AbstractOptimizerNodeContents(OperatorType type) : type_(type) {}

  virtual ~AbstractOptimizerNodeContents() = default;

public:
  template <class TARGET>
  TARGET &Cast() {
    DB7_ASSERT(type_ == TARGET::TYPE, "optimizer operator cast to the wrong type");
    return reinterpret_cast<TARGET &>(*this);
  }
  template <class TARGET>
  const TARGET &Cast() const {
    DB7_ASSERT(type_ == TARGET::TYPE, "optimizer operator cast to the wrong type");
    return reinterpret_cast<const TARGET &>(*this);
  }
};
} // namespace db7::optimizer