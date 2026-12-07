#include "binder/binder_util.hpp"
#include "shared/error/error_code.hpp"
#include "shared/error/exception.hpp"

namespace db7::binder {
void BinderUtil::ValidateWhereClause(const ManagedPointer<parser::AbstractExpression> value) {
  auto type = value->GetReturnValueType();
  if (type.GetTypeId() != SqlTypeId::Boolean) {
    // TODO(Matt): NULL literal (execution::sql::SqlTypeId::Invalid and cve->IsNull()) should be
    // allowed but breaks stuff downstream
    throw BINDER_EXCEPTION("argument of WHERE must be type boolean",
                           shared::ErrorCode::ERRCODE_DATATYPE_MISMATCH);
  }
}

} // namespace db7::binder