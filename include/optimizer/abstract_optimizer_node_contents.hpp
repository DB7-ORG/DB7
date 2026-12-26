#pragma once

#include "common.hpp"
#include "parser/expression_defs.hpp"
#include "shared/hash_util.hpp"
#include "shared/managed_pointer.hpp"
#include "third_party/json.hpp"

namespace db7::optimizer {

class OperatorVisitor;

enum class OperatorType {
  UNDEFINED = 0,
  LEAF,
  LOGICAL_CREATE_TABLE,
  LOGICAL_GET,
  LOGICAL_FILTER,
  LOGICAL_PROJECTION,
  LOGICAL_DEPENDENT_JOIN,
  LOGICAL_MARK_JOIN,
  LOGICAL_SINGLE_JOIN,
  LOGICAL_INNER_JOIN,
  LOGICAL_LEFT_JOIN,
  LOGICAL_RIGHT_JOIN,
  LOGICAL_OUTER_JOIN,
  LOGICAL_SEMI_JOIN,
  LOGICAL_AGGREGATE_AND_GROUP_BY,
  LOGICAL_LIMIT,
  LOGICAL_QUERY_DERIVED_GET,
  LOGICAL_DISTINCT,
  LOGICAL_PHYSICAL_DELIMITER,
};

class AbstractOptimizerNodeContents {
protected:
  ManagedPointer<AbstractOptimizerNodeContents> contents_{};

protected:
  ~AbstractOptimizerNodeContents() = default;

public:
  AbstractOptimizerNodeContents() = default;

  explicit AbstractOptimizerNodeContents(ManagedPointer<AbstractOptimizerNodeContents> contents)
      : contents_(contents) {}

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

  template <typename T>
  ManagedPointer<T> Cast() {
    DB7_ASSERT(dynamic_cast<T *>(this) != nullptr, "Cast to the wrong type");
    return ManagedPointer<T>(static_cast<T *>(this));
  }

  virtual hash_t Hash() const {
    OperatorType op_type = GetOpType();
    parser::ExpressionType exp_type = GetExpType();
    return (op_type != OperatorType::UNDEFINED) ? HashUtil::Hash(op_type)
                                                : HashUtil::Hash(exp_type);
  }

  virtual nlohmann::json ToJson() const {
    nlohmann::json j;
    j["type"] = "Unknown";
    j["op_type"] = static_cast<int>(GetOpType());
    return j;
  }
};
} // namespace db7::optimizer