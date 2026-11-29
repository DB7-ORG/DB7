// runtime/raise.cpp
#include "execution/codegen/runtime/raise.hpp"
#include "shared/error/exception.hpp"

#include <string>
namespace db7::execution {
extern "C" [[noreturn]] void db7_raise(const char *message, int32_t code) {
  // copy: `message` points into the query's JIT memory, which may be freed
  // before the exception is handled
  throw EXECUTION_EXCEPTION(std::string(message), static_cast<shared::ErrorCode>(code));
}
} // namespace db7::execution