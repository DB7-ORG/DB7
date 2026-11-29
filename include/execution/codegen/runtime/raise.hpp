#pragma once
#include <cstdint>
namespace db7::execution {
extern "C" [[noreturn]] void db7_raise(const char *message, int32_t code);
}