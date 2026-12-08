#pragma once

#include "shared/error/error_code.hpp"
#include "shared/error/exception.hpp"
#include "shared/number_util.hpp"
#include "shared/types/sql_type_defs.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <string_view>

namespace db7::parser {
/**
 * The string values to use for reading 'true' boolean values
 */
constexpr std::array<std::string_view, 6> POSTGRES_BOOLEAN_STR_TRUES = {"t", "true", "yes",
                                                                        "y", "on",   "1"};

/**
 * The string values to use for reading 'false' boolean values
 */
constexpr std::array<std::string_view, 6> POSTGRES_BOOLEAN_STR_FALSES = {"f", "false", "no",
                                                                         "n", "off",   "0"};

class ParseUtil {
private:
  // Postgres ignores leading and trailing whitespace in numeric and boolean input.
  static std::string_view Trim(std::string_view s) {
    constexpr std::string_view ws = " \t\n\r\f\v";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string_view::npos) return {};
    return s.substr(b, s.find_last_not_of(ws) - b + 1);
  }

  [[noreturn]] static void ThrowSyntax(std::string_view str, const SqlType &type) {
    throw BINDER_EXCEPTION(
        fmt::format("invalid input syntax for type {}: \"{}\"", SqlTypeName(type), str),
        shared::ErrorCode::ERRCODE_INVALID_TEXT_REPRESENTATION);
  }

  [[noreturn]] static void ThrowRange(std::string_view str, const SqlType &type) {
    throw BINDER_EXCEPTION(
        fmt::format("value \"{}\" is out of range for type {}", str, SqlTypeName(type)),
        shared::ErrorCode::ERRCODE_NUMERIC_VALUE_OUT_OF_RANGE);
  }

public:
  template <typename T>
  static T ParseInteger(std::string_view str, const SqlType &type) {
    std::string_view s = Trim(str);
    if (!s.empty() && s.front() == '+') {
      s.remove_prefix(1);
      if (!s.empty() && s.front() == '-') ThrowSyntax(str, type); // "+-5"
    }
    T result{};
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), result);
    if (ec == std::errc::result_out_of_range) ThrowRange(str, type);
    if (ec != std::errc() || ptr != s.data() + s.size()) ThrowSyntax(str, type);
    return result;
  }

  static double ParseDouble(std::string_view str, const SqlType &type) {
    std::string_view s = Trim(str);
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    double result = 0;
    // Also accepts "inf", "infinity" and "nan" in any case, as Postgres does.
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), result);
    if (ec == std::errc::result_out_of_range) ThrowRange(str, type);
    if (ec != std::errc() || ptr != s.data() + s.size() || s.empty()) ThrowSyntax(str, type);
    return result;
  }

  // "-12.345" as DECIMAL(p, s) -> scaled integer (-1235 for s = 2). Extra fractional digits are
  // rounded half away from zero, like Postgres. Scientific notation is not handled.
  static i128 ParseDecimal(std::string_view str, const SqlType &type) {
    std::string_view s = Trim(str);
    bool negative = false;
    if (!s.empty() && (s.front() == '+' || s.front() == '-')) {
      negative = s.front() == '-';
      s.remove_prefix(1);
    }

    i128 value = 0;
    int int_digits = 0;  // significant digits before the point
    int frac_digits = 0; // digits kept after the point (at most scale)
    bool any_digit = false, seen_point = false, round_up = false, round_decided = false;

    for (const char c : s) {
      if (c == '.' && !seen_point) {
        seen_point = true;
        continue;
      }
      if (c < '0' || c > '9') ThrowSyntax(str, type);
      any_digit = true;
      const int d = c - '0';
      if (!seen_point) {
        if (value == 0 && d == 0) continue; // leading zeros don't count toward precision
        if (++int_digits > type.precision - type.scale) ThrowRange(str, type);
        value = value * 10 + d;
      } else if (frac_digits < type.scale) {
        value = value * 10 + d;
        ++frac_digits;
      } else if (!round_decided) {
        round_up = d >= 5;
        round_decided = true;
      }
    }
    if (!any_digit) ThrowSyntax(str, type);

    value *= NumberUtil::Pow10(type.scale - frac_digits); // "1.5" as scale 2 -> 150
    if (round_up) ++value;
    if (value >= NumberUtil::Pow10(type.precision))
      ThrowRange(str, type); // 9.995 -> 10.00 for (3,2)
    return negative ? -value : value;
  }

  static bool ParseBool(std::string_view str, const SqlType &type) {
    const std::string_view s = Trim(str);
    const auto contains = [s](const auto &list) {
      return std::find(list.cbegin(), list.cend(), s) != list.cend();
    };
    if (contains(POSTGRES_BOOLEAN_STR_TRUES)) return true;
    if (contains(POSTGRES_BOOLEAN_STR_FALSES)) return false;
    ThrowSyntax(str, type);
  }

  template <typename Parse>
  static auto ParseDatetime(std::string_view str, Parse &&parse) {
    try {
      return parse(str);
    } catch (ConversionException &exception) {
      // For now, treat all conversion errors as 22007 (see PR #1462 for 22007 vs 22008).
      throw BINDER_EXCEPTION(exception.what(), shared::ErrorCode::ERRCODE_INVALID_DATETIME_FORMAT);
    }
  }
};
} // namespace db7::parser