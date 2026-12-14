#pragma once

#include "common.hpp"
#include "parser/expression_defs.hpp"
#include "shared/hash_util.hpp"
#include "shared/managed_pointer.hpp"

namespace db7::optimizer {

class OperatorVisitor;

enum class OperatorType {
  UNDEFINED = 0,
  LEAF,
  LOGICALCREATETABLE,
  LOGICALPHYSICALDELIMITER,
};

class AbstractOptimizerNodeContents {
protected:
  ManagedPointer<AbstractOptimizerNodeContents> contents_{};

public:
  AbstractOptimizerNodeContents() = default;

  explicit AbstractOptimizerNodeContents(ManagedPointer<AbstractOptimizerNodeContents> contents)
      : contents_(contents) {}

  virtual ~AbstractOptimizerNodeContents() = default;

public:
  virtual void Accept(ManagedPointer<OperatorVisitor> v) const = 0;

  virtual std::string GetName() const = 0;

  virtual OperatorType GetOpType() const = 0;

  virtual parser::ExpressionType GetExpType() const = 0;

  virtual bool IsPhysical() const = 0;

  virtual bool IsLogical() const = 0;

  virtual bool IsDefined() const { return contents_ != nullptr; }

  virtual bool operator==(const AbstractOptimizerNodeContents &r) const {
    bool equal = GetOpType() == r.GetOpType() && GetExpType() == r.GetExpType();

    if (equal && IsDefined() && r.IsDefined()) { return *contents_ == *r.contents_; }

    return equal && !IsDefined() && !r.IsDefined();
  }

  template <typename T>
  ManagedPointer<T> GetContentsAs() const {
    if (contents_) {
      auto &n = *contents_;
      if (typeid(n) == typeid(T)) { return ManagedPointer<T>(dynamic_cast<T *>(contents_.Get())); }
    }
    return nullptr;
  }

  virtual hash_t Hash() const {
    OperatorType op_type = GetOpType();
    parser::ExpressionType exp_type = GetExpType();
    return (op_type != OperatorType::UNDEFINED) ? HashUtil::Hash(op_type)
                                                : HashUtil::Hash(exp_type);
  }
};
} // namespace db7::optimizer