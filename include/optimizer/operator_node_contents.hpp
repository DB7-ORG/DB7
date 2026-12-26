#pragma once

#include "optimizer/abstract_optimizer_node_contents.hpp"
#include "optimizer/operator_visitor.hpp"

namespace db7::optimizer {
class BaseOperatorNodeContents : public AbstractOptimizerNodeContents {
protected:
  BaseOperatorNodeContents() = default;

public:
  virtual BaseOperatorNodeContents *Copy() const = 0;

  void Accept(ManagedPointer<OperatorVisitor> v) const override = 0;

  std::string GetName() const override = 0;

  OperatorType GetOpType() const override = 0;

  parser::ExpressionType GetExpType() const override = 0;

  bool IsLogical() const override = 0;

  bool IsPhysical() const override = 0;

  hash_t Hash() const override {
    OperatorType t = GetOpType();
    return HashUtil::Hash(t);
  }

  // Entry point when the memo compares through the abstract base: only another operator
  // can be equal to an operator.
  bool operator==(const AbstractOptimizerNodeContents &r) const override {
    const auto *op = dynamic_cast<const BaseOperatorNodeContents *>(&r);
    return op != nullptr && *this == *op;
  }

  // Each concrete operator overrides this to compare its own fields.
  virtual bool operator==(const BaseOperatorNodeContents &r) const {
    return GetOpType() == r.GetOpType();
  }

  virtual bool operator!=(const BaseOperatorNodeContents &r) { return !operator==(r); }
};

template <typename T>
class OperatorNodeContents : public BaseOperatorNodeContents {
protected:
  void Accept(ManagedPointer<OperatorVisitor> v) const override {
    v->Visit(reinterpret_cast<const T *>(this));
  }

  BaseOperatorNodeContents *Copy() const override {
    DB7_UNIMPLEMENTED();
    return nullptr;
  };

  std::string GetName() const override { return std::string(T::kName); }

  OperatorType GetOpType() const override { return T::kType; }

  parser::ExpressionType GetExpType() const override { return parser::ExpressionType::INVALID; }

  bool IsLogical() const override { return T::kType < OperatorType::LOGICAL_PHYSICAL_DELIMITER; }

  bool IsPhysical() const override { return T::kType > OperatorType::LOGICAL_PHYSICAL_DELIMITER; }
};

class Operator : public AbstractOptimizerNodeContents {
public:
  Operator() noexcept = default;

  Operator(ManagedPointer<BaseOperatorNodeContents> contents)
      : AbstractOptimizerNodeContents(
            contents.CastManagedPointerTo<AbstractOptimizerNodeContents>()) {}

  Operator(Operator &&o) noexcept : AbstractOptimizerNodeContents(o.contents_) {}

  void Accept(ManagedPointer<OperatorVisitor> v) const override { contents_->Accept(v); }

  std::string GetName() const override {
    if (IsDefined()) { return contents_->GetName(); }
    return "Undefined";
  }

  OperatorType GetOpType() const override {
    if (IsDefined()) { return contents_->GetOpType(); }

    return OperatorType::UNDEFINED;
  }

  parser::ExpressionType GetExpType() const override { return parser::ExpressionType::INVALID; }

  bool IsLogical() const override {
    if (IsDefined()) { return contents_->IsLogical(); }
    return false;
  }

  bool IsPhysical() const override {
    if (IsDefined()) { return contents_->IsPhysical(); }
    return false;
  }

  hash_t Hash() const override {
    if (IsDefined()) { return contents_->Hash(); }
    return 0;
  }

  bool operator==(const Operator &rhs) const {
    if (IsDefined() && rhs.IsDefined()) { return *contents_ == *rhs.contents_; }

    return !IsDefined() && !rhs.IsDefined();
  }

  bool IsDefined() const override { return contents_ != nullptr; }

  nlohmann::json ToJson() const override { return contents_->ToJson(); }
};

} // namespace db7::optimizer

namespace std {

/**
 * Hash function object of a BaseOperatorNodeContents
 */
template <>
struct hash<db7::optimizer::BaseOperatorNodeContents> {
  /**
   * Argument type of the base operator
   */
  using argument_type = db7::optimizer::BaseOperatorNodeContents;

  /**
   * Result type of the base operator
   */
  using result_type = std::size_t;

  /**
   * std::hash operator for BaseOperatorNodeContents
   * @param s a BaseOperatorNodeContents
   * @return hashed value
   */
  result_type operator()(argument_type const &s) const { return s.Hash(); }
};
} // namespace std