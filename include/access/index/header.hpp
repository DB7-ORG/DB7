#pragma once

#include "catalog/catalog_common.hpp"
#include "common.hpp"
#include "shared/types/type_defs.hpp"
#include "storage/storage_common.hpp"

#include <vector>

namespace db7::access {
struct BaseLyHeader {
  page_id pid;
  page_id rlink;
  u16 count;
  u16 max_val;
  u8 level;

  static u8 GetLevel(byte *data) { return reinterpret_cast<BaseLyHeader *>(data)->level; }

  static u32 GetCount(byte *data) { return reinterpret_cast<BaseLyHeader *>(data)->count; }
};

struct Key {
  u16 len;
  byte *data;

  Key() : len(0), data(nullptr) {}

  Key(u16 len, byte *data) : len(len), data(data) {}
};

struct TypeSize {
  column_t col_id;
  PhysicalType type;
  u16 size;

  TypeSize(column_t id, PhysicalType t) : col_id(id), type(t), size(SizeOf(t)) {}
};

} // namespace db7::access