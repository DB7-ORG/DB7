#include "optimizer/logical_operators.hpp"

namespace db7::optimizer {
template <>
const char *OperatorNodeContents<LogicalCreateTable>::name_ = "LogicalCreateTable";
template <>
const OperatorType OperatorNodeContents<LogicalCreateTable>::type_ =
    OperatorType::LOGICALCREATETABLE;
} // namespace db7::optimizer