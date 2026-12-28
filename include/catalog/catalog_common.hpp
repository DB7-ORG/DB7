#pragma once

#include "common.hpp"

#include <limits>
#include <string>

namespace db7 {
namespace catalog {

#define DEFAULT_SCHEMA "main"
#define INVALID_SCHEMA ""
#define INVALID_CATALOG ""
#define SYSTEM_CATALOG "system"
#define TEMP_CATALOG "temp"
#define IN_MEMORY_PATH ":memory:"

using db_oid_t = idx_t;
using rel_oid_t = idx_t;
using col_oid_t = column_t;
using proc_oid_t = idx_t;
using type_oid_t = idx_t;

constexpr idx_t INVALID_DATABASE_OID = std::numeric_limits<idx_t>::max();
constexpr idx_t INVALID_TABLE_OID = std::numeric_limits<idx_t>::max();
constexpr column_t INVALID_COLUMN_OID = std::numeric_limits<column_t>::max();

enum class CatalogType : u8 {
  INVALID = 0,
  TABLE_ENTRY = 1,
  SCHEMA_ENTRY = 2,
  VIEW_ENTRY = 3,
  INDEX_ENTRY = 4,
  PREPARED_STATEMENT = 5,
  SEQUENCE_ENTRY = 6,
  COLLATION_ENTRY = 7,
  TYPE_ENTRY = 8,
  DATABASE_ENTRY = 9,
  COORDINATE_SYSTEM_ENTRY = 10,
  TRIGGER_ENTRY = 11,

  // functions
  TABLE_FUNCTION_ENTRY = 25,
  SCALAR_FUNCTION_ENTRY = 26,
  AGGREGATE_FUNCTION_ENTRY = 27,
  PRAGMA_FUNCTION_ENTRY = 28,
  COPY_FUNCTION_ENTRY = 29,
  MACRO_ENTRY = 30,
  TABLE_MACRO_ENTRY = 31,
  WINDOW_FUNCTION_ENTRY = 32,

  // version info
  DELETED_ENTRY = 51,
  RENAMED_ENTRY = 52,

  // secrets
  SECRET_ENTRY = 71,
  SECRET_TYPE_ENTRY = 72,
  SECRET_FUNCTION_ENTRY = 73,

  // dependency info
  DEPENDENCY_ENTRY = 100

};

CatalogType CatalogTypeFromString(const std::string &type);
std::string CatalogTypeToString(CatalogType type);

enum class OnEntryNotFound : u8 { THROW_EXCEPTION = 0, RETURN_NULL = 1 };

using PhysicalIndex = column_t;

enum class IndexKind : u8 { BTREE = 0 };

enum class IndexConstraintType : uint8_t {
  NONE = 0,    // index is an index don't built to any constraint
  UNIQUE = 1,  // index is an index built to enforce a UNIQUE constraint
  PRIMARY = 2, // index is an index built to enforce a PRIMARY KEY constraint
  FOREIGN = 3  // index is an index built to enforce a FOREIGN KEY constraint
};

/**
 * Creates a temporary strong typedef'd value with the given underlying value
 * @tparam strongtype the strongtype we want to create
 * @param value the underlying value (this gets the temp oid mask applied to it underneath)
 * @return a strong type'd value representing a temporary id of the given value, IsTempOid on this
 * returned value should return true
 */
template <typename type>
type MakeTempOid(type value) {
  return value | (type(1) << (8 * sizeof(type) - 1));
}

/**
 * Checks whether a value represents the a tempoerary id
 * @tparam strongtype the strongtype whose value we are checking
 * @param value the id being checked for whether it is temporary
 * @return true if it is a temporary oid (i.e. was outputted by MakeTempOid)
 */
template <typename type>
bool IsTempOid(type value) {
  return (value & (type(1) << (8 * sizeof(type) - 1))) > 0;
}

} // namespace catalog
} // namespace db7