#pragma once

#include "shared/managed_pointer.hpp"
#include "shared/types/sql_type_defs.hpp"

namespace db7::parser {
class ConstantValueExpression;
}

namespace db7::binder {

class ConstantConversion {
public:
  ConstantConversion() = delete;

  /** Converts the value of a constant to another type. Throws if it doesn't fit. */
  static void Convert(ManagedPointer<parser::ConstantValueExpression> value,
                      const SqlType &desired);
};

} // namespace db7::binder
