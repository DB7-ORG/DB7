#include "binder/sql_node_visitor.hpp"
#include "parser/expressions/aggregate_expression.hpp"
#include "parser/expressions/case_expression.hpp"
#include "parser/expressions/column_value_expression.hpp"
#include "parser/expressions/comparison_expression.hpp"
#include "parser/expressions/conjunction_expression.hpp"
#include "parser/expressions/constant_value_expression.hpp"
#include "parser/expressions/default_value_expression.hpp"
#include "parser/expressions/derived_value_expression.hpp"
#include "parser/expressions/function_expression.hpp"
#include "parser/expressions/operator_expression.hpp"
#include "parser/expressions/parameter_value_expression.hpp"
#include "parser/expressions/star_expression.hpp"
#include "parser/expressions/subquery_expression.hpp"
#include "parser/expressions/table_star_expression.hpp"
#include "parser/expressions/type_cast_expression.hpp"

namespace db7::binder {
void SqlNodeVisitor::Visit(ManagedPointer<parser::AggregateExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::CaseExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::ColumnValueExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::ComparisonExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::ConjunctionExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::ConstantValueExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::DefaultValueExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::DerivedValueExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::FunctionExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::OperatorExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::ParameterValueExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::StarExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::TableStarExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::SubqueryExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
void SqlNodeVisitor::Visit(ManagedPointer<parser::TypeCastExpression> expr) {
  expr->AcceptChildren(ManagedPointer(this));
}
} // namespace db7::binder