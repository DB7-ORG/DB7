#pragma once

#include "shared/error/exception.hpp"
#include "shared/identifier.hpp"
#include "shared/pointers/optional_ptr.hpp"
#include "shared/types/sql_type_defs.hpp"
#include "storage/layouts/storage_column_desc.hpp"
#include <optional>

namespace db7::catalog {

class CatalogColumnDefinition {
private:
  //! The name of the entry
  Identifier name;
  //! The type of the column
  SqlType type;
  //! Default value for column
  storage::DefaultValue default_val; // TODO emptry for now
  //! Column oid
  column_t col_oid_;

public:
  CatalogColumnDefinition(Identifier name_p, SqlType type_p);

  CatalogColumnDefinition Copy() const;

  Identifier GetName() const { return name; };

  SqlType GetType() const { return type; };

  column_t GetColumnId() const { return col_oid_; }

  void SetColumnId(column_t oid) { col_oid_ = oid; }
};

class ColumnList {
private:
  std::vector<CatalogColumnDefinition> columns;
  //! A map of column name to column index
  std::unordered_map<Identifier, idx_t> name_map;

  column_t gen_id_ = 0;

private:
  void AddToNameMap(CatalogColumnDefinition &col, idx_t idx);

public:
  ColumnList() {}

  void AddColumn(CatalogColumnDefinition column);
  ColumnList Copy() const;

  column_t GetColumnId(const Identifier &name) const { return GetColumn(name).GetColumnId(); }

  bool ExistsColumn(Identifier name) const {
    auto it = name_map.find(name);
    return it != name_map.end();
  }

  const CatalogColumnDefinition &GetColumn(Identifier name) const {
    auto it = name_map.find(name);
    if (it == name_map.end()) { throw CATALOG_EXCEPTION("Column not found"); }
    return columns[it->second];
  }

  optional_ptr<const CatalogColumnDefinition> TryGetColumn(const Identifier &name) const {
    auto it = name_map.find(name);
    if (it == name_map.end()) { return nullptr; }
    return &columns[it->second];
  }

  std::optional<column_t> TryGetColumnIndex(const Identifier &name) const {
    auto it = name_map.find(name);
    if (it == name_map.end()) { return std::nullopt; }
    return it->second;
  }

public:
  using const_iterator = std::vector<CatalogColumnDefinition>::const_iterator;

  const_iterator begin() const { return columns.begin(); }
  const_iterator end() const { return columns.end(); }

  size_t size() const { return columns.size(); }
  const CatalogColumnDefinition &operator[](idx_t i) const { return columns[i]; }
};
} // namespace db7::catalog