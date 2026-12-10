#include "parser/expressions/function_expression.hpp"

#include "shared/hash_util.hpp"

namespace db7::parser {

std::unique_ptr<AbstractExpression> FunctionExpression::Copy() const {
  std::vector<std::unique_ptr<AbstractExpression>> children;
  for (const auto &child : GetChildren()) { children.emplace_back(child->Copy()); }
  return CopyWithChildren(std::move(children));
}

std::unique_ptr<AbstractExpression> FunctionExpression::CopyWithChildren(
    std::vector<std::unique_ptr<AbstractExpression>> &&children) const {
  auto expr = std::make_unique<FunctionExpression>(func_name_, GetReturnValueType(),
                                                   std::move(children), namespace_name_);
  expr->SetMutableStateForCopy(*this);
  expr->SetProcOid(GetProcOid());
  return expr;
}

nlohmann::json FunctionExpression::ToJson() const {
  nlohmann::json j = AbstractExpression::ToJson();
  j["func_name"] = func_name_.GetIdentifierName();
  j["namespace_name"] = namespace_name_.GetIdentifierName();
  return j;
}

std::vector<std::unique_ptr<AbstractExpression>>
FunctionExpression::FromJson(const nlohmann::json &j) {
  std::vector<std::unique_ptr<AbstractExpression>> exprs;
  auto e1 = AbstractExpression::FromJson(j);
  exprs.insert(exprs.end(), std::make_move_iterator(e1.begin()), std::make_move_iterator(e1.end()));
  func_name_ = Identifier(j.at("func_name").get<std::string>());
  namespace_name_ = Identifier(j.at("namespace_name").get<std::string>());
  return exprs;
}

void FunctionExpression::Accept(ManagedPointer<binder::SqlNodeVisitor> v) {
  v->Visit(ManagedPointer(this));
}

hash_t FunctionExpression::Hash() const {
  hash_t hash = AbstractExpression::Hash();
  hash = HashUtil::CombineHashes(hash, func_name_.Hash());
  hash = HashUtil::CombineHashes(hash, namespace_name_.Hash());
  return hash;
}

DEFINE_JSON_BODY_DECLARATIONS(FunctionExpression);

} // namespace db7::parser
