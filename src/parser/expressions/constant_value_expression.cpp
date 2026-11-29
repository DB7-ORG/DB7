#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/value_util.hpp"
#include "shared/types/sql_type_defs.hpp"

#include <cmath>
#include <limits>
#include <fmt/format.h>
#include <stdexcept>

namespace db7::parser {

template <typename T>
ConstantValueExpression::ConstantValueExpression(const SqlType type, const T value)
    : AbstractExpression(ExpressionType::VALUE_CONSTANT, type, {}), value_(value) {
  Validate();
}

ConstantValueExpression::ConstantValueExpression(const SqlType type, const StringVal value,
                                                 std::unique_ptr<byte[]> buffer)
    : AbstractExpression(ExpressionType::VALUE_CONSTANT, type, {}), value_(value),
      buffer_(std::move(buffer)) {
  Validate();
}

void ConstantValueExpression::Validate() const {
  const SqlTypeId id = return_value_type_.id;

  if (std::holds_alternative<Val>(value_)) {
    assert(std::get<Val>(value_).is_null_ &&
           "Should have only constructed a base-type Val in the event of a "
           "NULL (likely coming out of PostgresParser).");
  } else if (std::holds_alternative<BoolVal>(value_)) {
    assert(id == SqlTypeId::Boolean && "Invalid SqlTypeId for BoolVal.");
  } else if (std::holds_alternative<Integer>(value_)) {
    assert((id == SqlTypeId::TinyInt || id == SqlTypeId::SmallInt || id == SqlTypeId::Integer ||
            id == SqlTypeId::BigInt || id == SqlTypeId::UTinyInt || id == SqlTypeId::USmallInt ||
            id == SqlTypeId::UInteger || id == SqlTypeId::UBigInt) &&
           "Invalid SqlTypeId for Integer.");
  } else if (std::holds_alternative<Real>(value_)) {
    assert(id == SqlTypeId::Double && "Invalid SqlTypeId for Real.");
  } else if (std::holds_alternative<DecimalVal>(value_)) {
    assert(id == SqlTypeId::Decimal && "Invalid SqlTypeId for DecimalVal.");
    assert(return_value_type_.precision >= 1 && return_value_type_.precision <= 38 &&
           return_value_type_.scale <= return_value_type_.precision &&
           "Invalid DECIMAL precision/scale.");
    // } else if (std::holds_alternative<DateVal>(value_)) {
    //   assert(id == SqlTypeId::Date && "Invalid SqlTypeId for DateVal.");
    // } else if (std::holds_alternative<TimestampVal>(value_)) {
    //   assert(id == SqlTypeId::Timestamp && "Invalid SqlTypeId for TimestampVal.");
  } else if (std::holds_alternative<StringVal>(value_)) {
    assert((id == SqlTypeId::Varchar || id == SqlTypeId::Varbinary) &&
           "Invalid SqlTypeId for StringVal.");
  } else {
    DB7_UNREACHABLE();
  }
}

template <typename T>
T ConstantValueExpression::Peek() const {
  // NOLINTNEXTLINE: bugprone-suspicious-semicolon: seems like a false positive
  // because of constexpr
  if constexpr (std::is_same_v<T, bool>) { return static_cast<T>(GetBoolVal().val_); }
  // NOLINTNEXTLINE: bugprone-suspicious-semicolon: seems like a false positive
  // because of constexpr
  if constexpr (std::is_same_v<T, i8> || std::is_same_v<T, i16> || std::is_same_v<T, i32> ||
                std::is_same_v<T,
                               i64>) { // NOLINT: bugprone-suspicious-semicolon:
                                       // seems like a false positive
    // because of constexpr
    return static_cast<T>(GetInteger().val_);
  }
  // NOLINTNEXTLINE: bugprone-suspicious-semicolon: seems like a false positive
  // because of constexpr
  if constexpr (std::is_same_v<T, float> || std::is_same_v<T, double>) {
    return static_cast<T>(GetReal().val_);
  }
  // NOLINTNEXTLINE: bugprone-suspicious-semicolon: seems like a false positive
  // because of constexpr
  if constexpr (std::is_same_v<T, Decimal32> || std::is_same_v<T, Decimal64> ||
                std::is_same_v<T,

                               Decimal128>) { // NOLINT:
                                              // bugprone-suspicious-semicolon:
                                              // seems like a
                                              // false positive
    return static_cast<T>(GetDecimalVal().val_);
  }
  // NOLINTNEXTLINE: bugprone-suspicious-semicolon: seems like a false positive
  // because of constexpr
  if constexpr (std::is_same_v<T, std::string_view>) {
    return std::get<StringVal>(value_).StringView();
  }
  // NOLINTNEXTLINE: bugprone-suspicious-semicolon: seems like a false positive
  // because of constexpr
  if constexpr (std::is_same_v<T, std::string>) { return GetStringVal().val_; }
  __builtin_unreachable();
}

ConstantValueExpression &ConstantValueExpression::operator=(const ConstantValueExpression &other) {
  if (this != &other) { // self-assignment check expected
    // AbstractExpression fields we need copied over
    expression_type_ = other.expression_type_;
    expression_name_ = other.expression_name_;
    alias_ = other.alias_;
    return_value_type_ = other.return_value_type_;
    depth_ = other.depth_;
    has_subquery_ = other.has_subquery_;
    // ConstantValueExpression fields
    if (std::holds_alternative<StringVal>(other.value_)) {
      auto string_val = ValueUtil::CreateStringVal(other.GetStringVal());

      value_ = string_val.first;
      buffer_ = std::move(string_val.second);
    } else {
      value_ = other.value_;
      buffer_ = nullptr;
    }
  }
  Validate();
  return *this;
}

ConstantValueExpression::ConstantValueExpression(const ConstantValueExpression &other)
    : AbstractExpression(other) {
  if (std::holds_alternative<StringVal>(other.value_)) {
    auto string_val = ValueUtil::CreateStringVal(other.GetStringVal());

    value_ = string_val.first;
    buffer_ = std::move(string_val.second);
  } else {
    value_ = other.value_;
  }
  Validate();
}

ConstantValueExpression &
ConstantValueExpression::operator=(ConstantValueExpression &&other) noexcept {
  if (this != &other) { // self-assignment check expected
    // AbstractExpression fields we need moved over
    expression_type_ = other.expression_type_;
    expression_name_ = std::move(other.expression_name_);
    alias_ = std::move(other.alias_);
    return_value_type_ = other.return_value_type_;
    depth_ = other.depth_;
    has_subquery_ = other.has_subquery_;
    // ConstantValueExpression fields
    value_ = other.value_;
    buffer_ = std::move(other.buffer_);
    // Set other to NULL because unclear what else it would be in this case
    other.value_ = Val(true);
  }
  Validate();
  return *this;
}

ConstantValueExpression::ConstantValueExpression(ConstantValueExpression &&other) noexcept
    : AbstractExpression(other) {
  value_ = other.value_;
  buffer_ = std::move(other.buffer_);
  // Set other to NULL because unclear what else it would be in this case
  other.value_ = Val(true);
  Validate();
}

hash_t ConstantValueExpression::Hash() const {
  const auto hash = HashUtil::CombineHashes(AbstractExpression::Hash(), HashUtil::Hash(IsNull()));
  if (IsNull()) return hash;

  switch (GetReturnValueType().id) {
  case SqlTypeId::Boolean: return HashUtil::CombineHashes(hash, HashUtil::Hash(Peek<bool>()));

  case SqlTypeId::TinyInt:
  case SqlTypeId::SmallInt:
  case SqlTypeId::Integer:
  case SqlTypeId::BigInt:
  case SqlTypeId::UTinyInt:
  case SqlTypeId::USmallInt:
  case SqlTypeId::UInteger:
  case SqlTypeId::UBigInt: return HashUtil::CombineHashes(hash, HashUtil::Hash(Peek<i64>()));

  case SqlTypeId::Double: {
    double d = Peek<double>();
    // equal values must hash equally: -0.0 == 0.0, and operator== treats all
    // NaNs as equal, whatever their bit pattern
    if (d == 0.0) d = 0.0;
    else if (std::isnan(d)) d = std::numeric_limits<double>::quiet_NaN();
    return HashUtil::CombineHashes(hash, HashUtil::Hash(d));
  }

  // use whatever Peek<> supports for these in your ConstantValueExpression
  case SqlTypeId::Decimal: {
    // the storage width follows the precision, like ToPhysical()
    hash_t h =
        GetReturnValueType().precision <= 18 ? Peek<Decimal64>().Hash() : Peek<Decimal128>().Hash();
    return HashUtil::CombineHashes(hash, h);
  }
  // no DateVal / TimestampVal yet: a DATE / TIMESTAMP constant can only be NULL,
  // which returned above
  case SqlTypeId::Date:
  case SqlTypeId::Timestamp: break;

  case SqlTypeId::Varchar:
  case SqlTypeId::Varbinary:
    return HashUtil::CombineHashes(hash, HashUtil::Hash(Peek<std::string_view>()));

  case SqlTypeId::Invalid: break;
  }
  DB7_UNREACHABLE();
}

bool ConstantValueExpression::operator==(const AbstractExpression &other) const {
  if (!AbstractExpression::operator==(other)) return false;
  const auto &other_cve = dynamic_cast<const ConstantValueExpression &>(other);

  if (IsNull() != other_cve.IsNull()) return false;
  if (IsNull() && other_cve.IsNull()) return true;

  const SqlType &type = GetReturnValueType();
  switch (type.id) {
  case SqlTypeId::Boolean: return Peek<bool>() == other_cve.Peek<bool>();

  case SqlTypeId::TinyInt:
  case SqlTypeId::SmallInt:
  case SqlTypeId::Integer:
  case SqlTypeId::BigInt:
  case SqlTypeId::UTinyInt:
  case SqlTypeId::USmallInt:
  case SqlTypeId::UInteger:
  case SqlTypeId::UBigInt: return Peek<i64>() == other_cve.Peek<i64>();

  case SqlTypeId::Double: {
    double a = Peek<double>();
    double b = other_cve.Peek<double>();
    // a constant must equal itself: treat NaN == NaN (as SQL does)
    return a == b || (std::isnan(a) && std::isnan(b));
  }

  case SqlTypeId::Decimal:
    // Decimal<T> converts to its underlying integer; the scales are equal because
    // AbstractExpression::operator== already compared the full types
    return type.precision <= 18 ? Peek<Decimal64>() == other_cve.Peek<Decimal64>()
                                : Peek<Decimal128>() == other_cve.Peek<Decimal128>();

  case SqlTypeId::Date:
  case SqlTypeId::Timestamp: break; // only NULL possible, see Hash()

  case SqlTypeId::Varchar:
  case SqlTypeId::Varbinary: return Peek<std::string_view>() == other_cve.Peek<std::string_view>();

  case SqlTypeId::Invalid: break;
  }
  DB7_UNREACHABLE();
}

std::string ConstantValueExpression::ToString() const {
  if (IsNull()) return "NULL";

  const SqlType &type = GetReturnValueType();
  switch (type.id) {
  case SqlTypeId::Boolean: return GetBoolVal().val_ ? "true" : "false";

  // Integer stores a u64: signed types must be printed as signed, or -5
  // shows up as 18446744073709551611
  case SqlTypeId::TinyInt:
  case SqlTypeId::SmallInt:
  case SqlTypeId::Integer:
  case SqlTypeId::BigInt: return std::to_string(static_cast<i64>(GetInteger().val_));
  case SqlTypeId::UTinyInt:
  case SqlTypeId::USmallInt:
  case SqlTypeId::UInteger:
  case SqlTypeId::UBigInt: return std::to_string(GetInteger().val_);

  case SqlTypeId::Double: return std::to_string(GetReal().val_);

  case SqlTypeId::Decimal: {
    // approximate, for display only
    double scaled = static_cast<double>(static_cast<int64_t>(Peek<Decimal64>()));
    return std::to_string(scaled / std::pow(10.0, type.scale));
  }

  case SqlTypeId::Date:
  case SqlTypeId::Timestamp: break; // only NULL possible, see Hash()

  case SqlTypeId::Varchar:
  case SqlTypeId::Varbinary: return std::string(Peek<std::string_view>());

  case SqlTypeId::Invalid: break;
  }
  DB7_UNREACHABLE();
}
ConstantValueExpression ConstantValueExpression::FromString(const std::string &val, SqlType type) {
  if (val.empty()) return ConstantValueExpression(type);

  switch (type.id) {
  case SqlTypeId::Boolean: return ConstantValueExpression(type, BoolVal(std::stoi(val) != 0));

  case SqlTypeId::TinyInt:
  case SqlTypeId::SmallInt:
  case SqlTypeId::Integer:
  case SqlTypeId::BigInt:
  case SqlTypeId::UTinyInt:
  case SqlTypeId::USmallInt:
  case SqlTypeId::UInteger:
  case SqlTypeId::UBigInt: return ConstantValueExpression(type, Integer(std::stoll(val)));

  case SqlTypeId::Double: return ConstantValueExpression(type, Real(std::stod(val)));

  case SqlTypeId::Decimal: {
    // "12.34" with scale 2 -> 1234 (simple: exact up to ~15 significant digits)
    const auto scaled = std::llround(std::stod(val) * std::pow(10.0, type.scale));
    return ConstantValueExpression(type, DecimalVal(static_cast<i64>(scaled)));
  }

  case SqlTypeId::Varchar:
  case SqlTypeId::Varbinary: {
    auto string_val = ValueUtil::CreateStringVal(val);
    return ConstantValueExpression(type, string_val.first, std::move(string_val.second));
  }

  case SqlTypeId::Date:
  case SqlTypeId::Timestamp:
    throw std::runtime_error("DATE / TIMESTAMP constants are not supported yet");

  case SqlTypeId::Invalid: break;
  }
  DB7_UNREACHABLE();
}

nlohmann::json ConstantValueExpression::ToJson() const {
  nlohmann::json j = AbstractExpression::ToJson();
  if (IsNull()) return j;

  switch (return_value_type_.id) {
  case SqlTypeId::Boolean: j["value"] = Peek<bool>(); break;

  case SqlTypeId::TinyInt:
  case SqlTypeId::SmallInt:
  case SqlTypeId::Integer:
  case SqlTypeId::BigInt:
  case SqlTypeId::UTinyInt:
  case SqlTypeId::USmallInt:
  case SqlTypeId::UInteger:
  case SqlTypeId::UBigInt: j["value"] = Peek<i64>(); break;

  case SqlTypeId::Double: j["value"] = Peek<double>(); break;

  // the stored integer, exact; the scale comes back with the type
  case SqlTypeId::Decimal: j["value"] = static_cast<i64>(Peek<Decimal64>()); break;

  case SqlTypeId::Varchar:
  case SqlTypeId::Varbinary: j["value"] = std::string(Peek<std::string_view>()); break;

  case SqlTypeId::Date:
  case SqlTypeId::Timestamp: // no DateVal / TimestampVal yet: only NULL exists
  case SqlTypeId::Invalid: DB7_UNREACHABLE();
  }
  return j;
}

std::vector<std::unique_ptr<AbstractExpression>>
ConstantValueExpression::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<AbstractExpression>> exprs;
  auto e1 = AbstractExpression::FromJson(j);
  exprs.insert(exprs.end(), std::make_move_iterator(e1.begin()), std::make_move_iterator(e1.end()));

  if (j.find("value") == j.end()) {
    value_ = Val(true); // NULL
    Validate();
    return exprs;
  }

  switch (return_value_type_.id) {
  case SqlTypeId::Boolean: value_ = BoolVal(j.at("value").get<bool>()); break;

  case SqlTypeId::TinyInt:
  case SqlTypeId::SmallInt:
  case SqlTypeId::Integer:
  case SqlTypeId::BigInt:
  case SqlTypeId::UTinyInt:
  case SqlTypeId::USmallInt:
  case SqlTypeId::UInteger:
  case SqlTypeId::UBigInt: value_ = Integer(j.at("value").get<i64>()); break;

  case SqlTypeId::Double: value_ = Real(j.at("value").get<double>()); break;

  case SqlTypeId::Decimal: value_ = DecimalVal(j.at("value").get<i64>()); break;

  case SqlTypeId::Varchar:
  case SqlTypeId::Varbinary: {
    auto string_val = ValueUtil::CreateStringVal(j.at("value").get<std::string>());
    value_ = string_val.first;
    buffer_ = std::move(string_val.second);
    break;
  }

  case SqlTypeId::Date:
  case SqlTypeId::Timestamp: // see ToJson
  case SqlTypeId::Invalid: DB7_UNREACHABLE();
  }

  Validate();
  return exprs;
}

void ConstantValueExpression::Accept(ManagedPointer<binder::SqlNodeVisitor> v) {
  v->Visit(ManagedPointer(this));
}

DEFINE_JSON_BODY_DECLARATIONS(ConstantValueExpression);

template ConstantValueExpression::ConstantValueExpression(const SqlType type, const Val value);
template ConstantValueExpression::ConstantValueExpression(const SqlType type, const BoolVal value);
template ConstantValueExpression::ConstantValueExpression(const SqlType type, const Integer value);
template ConstantValueExpression::ConstantValueExpression(const SqlType type, const Real value);
template ConstantValueExpression::ConstantValueExpression(const SqlType type,
                                                          const DecimalVal value);
template ConstantValueExpression::ConstantValueExpression(const SqlType type,
                                                          const StringVal value);

template void ConstantValueExpression::SetValue(const SqlType type, const Val value);
template void ConstantValueExpression::SetValue(const SqlType type, const BoolVal value);
template void ConstantValueExpression::SetValue(const SqlType type, const Integer value);
template void ConstantValueExpression::SetValue(const SqlType type, const Real value);
template void ConstantValueExpression::SetValue(const SqlType type, const DecimalVal value);
template void ConstantValueExpression::SetValue(const SqlType type, const StringVal value);

template bool ConstantValueExpression::Peek() const;
template i8 ConstantValueExpression::Peek() const;
template i16 ConstantValueExpression::Peek() const;
template i32 ConstantValueExpression::Peek() const;
template i64 ConstantValueExpression::Peek() const;
template float ConstantValueExpression::Peek() const;
template double ConstantValueExpression::Peek() const;
template Decimal32 ConstantValueExpression::Peek() const;
template Decimal64 ConstantValueExpression::Peek() const;
template Decimal128 ConstantValueExpression::Peek() const;
template std::string_view ConstantValueExpression::Peek() const;
template std::string ConstantValueExpression::Peek() const;

} // namespace db7::parser