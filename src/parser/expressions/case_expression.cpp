#include "parser/expressions/case_expression.hpp"
#include "shared/hash_util.hpp"

namespace db7::parser {
nlohmann::json CaseExpression::WhenClause::ToJson() const {
  nlohmann::json j;
  j["condition"] = condition_->ToJson();
  j["then"] = then_->ToJson();
  return j;
}

std::vector<std::unique_ptr<AbstractExpression>>
CaseExpression::WhenClause::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<AbstractExpression>> exprs;
  auto deserialized_cond = DeserializeExpression(j.at("condition"));
  condition_ = std::move(deserialized_cond.result_);
  exprs.insert(exprs.end(), std::make_move_iterator(deserialized_cond.non_owned_exprs_.begin()),
               std::make_move_iterator(deserialized_cond.non_owned_exprs_.end()));
  auto deserialized_then = DeserializeExpression(j.at("then"));
  then_ = std::move(deserialized_then.result_);
  exprs.insert(exprs.end(), std::make_move_iterator(deserialized_then.non_owned_exprs_.begin()),
               std::make_move_iterator(deserialized_then.non_owned_exprs_.end()));
  return exprs;
}

hash_t CaseExpression::WhenClause::Hash() const {
  hash_t hash = condition_->Hash();
  hash = HashUtil::CombineHashes(hash, condition_->Hash());
  hash = HashUtil::CombineHashes(hash, then_->Hash());
  return hash;
}

hash_t CaseExpression::Hash() const {
  hash_t hash = AbstractExpression::Hash();
  for (auto &clause : when_clauses_) { hash = HashUtil::CombineHashes(hash, clause.Hash()); }
  if (default_expr_ != nullptr) { hash = HashUtil::CombineHashes(hash, default_expr_->Hash()); }
  return hash;
}

bool CaseExpression::operator==(const AbstractExpression &rhs) const {
  if (!AbstractExpression::operator==(rhs)) return false;
  auto const &other = dynamic_cast<const CaseExpression &>(rhs);
  auto clause_size = GetWhenClauseSize();
  if (clause_size != other.GetWhenClauseSize()) return false;

  for (size_t i = 0; i < clause_size; i++)
    if (when_clauses_[i] != other.when_clauses_[i]) return false;

  auto default_exp = GetDefaultClause();
  auto other_default_exp = other.GetDefaultClause();
  if (default_exp == nullptr && other_default_exp == nullptr) return true;
  if (default_exp == nullptr || other_default_exp == nullptr) return false;
  return (*default_exp == *other_default_exp);
}

std::unique_ptr<AbstractExpression> CaseExpression::Copy() const {
  std::vector<WhenClause> clauses;
  for (const auto &clause : when_clauses_) {
    clauses.emplace_back(WhenClause{clause.condition_->Copy(), clause.then_->Copy()});
  }
  auto expr =
      std::make_unique<CaseExpression>(GetReturnValueType(), std::move(clauses),
                                       default_expr_ == nullptr ? nullptr : default_expr_->Copy());
  expr->SetMutableStateForCopy(*this);
  return expr;
}

int CaseExpression::DeriveDepth() {
  const auto add = [&](AbstractExpression &part) {
    const int depth = part.DeriveDepth();
    if (depth >= 0 && (depth_ == -1 || depth < depth_)) depth_ = depth;
  };
  for (const auto &clause : when_clauses_) {
    add(*clause.condition_);
    add(*clause.then_);
  }
  if (default_expr_ != nullptr) add(*default_expr_);
  return depth_;
}

bool CaseExpression::DeriveSubqueryFlag() {
  has_subquery_ = false;
  const auto add = [&](AbstractExpression &part) {
    if (part.DeriveSubqueryFlag()) has_subquery_ = true;
  };
  for (const auto &clause : when_clauses_) {
    add(*clause.condition_);
    add(*clause.then_);
  }
  if (default_expr_ != nullptr) add(*default_expr_);
  return has_subquery_;
}

nlohmann::json CaseExpression::ToJson() const {
  nlohmann::json j = AbstractExpression::ToJson();
  std::vector<nlohmann::json> when_clauses_json;
  for (const auto &when_clause : when_clauses_) {
    when_clauses_json.push_back(when_clause.ToJson());
  }
  j["when_clauses"] = when_clauses_json;
  j["default_expr"] = default_expr_ == nullptr ? nlohmann::json(nullptr) : default_expr_->ToJson();
  return j;
}

std::vector<std::unique_ptr<AbstractExpression>> CaseExpression::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<AbstractExpression>> exprs;
  auto e1 = AbstractExpression::FromJson(j);
  exprs.insert(exprs.end(), std::make_move_iterator(e1.begin()), std::make_move_iterator(e1.end()));
  when_clauses_ = j.at("when_clauses").get<std::vector<WhenClause>>();
  if (!j.at("default_expr").is_null()) {
    auto e2 = DeserializeExpression(j.at("default_expr"));
    default_expr_ = std::move(e2.result_);
    exprs.insert(exprs.end(), std::make_move_iterator(e2.non_owned_exprs_.begin()),
                 std::make_move_iterator(e2.non_owned_exprs_.end()));
  }
  return exprs;
}

DEFINE_JSON_BODY_DECLARATIONS(CaseExpression::WhenClause);
DEFINE_JSON_BODY_DECLARATIONS(CaseExpression);

void CaseExpression::Accept(ManagedPointer<binder::SqlNodeVisitor> v) {
  v->Visit(ManagedPointer(this));
}

} // namespace db7::parser