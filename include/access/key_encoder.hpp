#pragma once

#include "access/index/header.hpp"
#include "shared/byte_utils.hpp"
#include "shared/macro_helper.hpp"
#include "shared/types/type_defs.hpp"
#include "storage/data_chunk.hpp"
#include "storage/varlen_entry.hpp"

#include <cmath>
#include <cstring>
#include <span>
#include <utf8proc.h>

namespace db7::access {
struct KeySpecs {
  bool is_nullable;
  bool is_case_sensitive;
};

/**
 * understand these
 * UTF8PROC_STABLE
 * UTF8PROC_COMPAT
 * UTF8PROC_IGNORE
 * UTF8PROC_REJECTNA
 * UTF8PROC_NLF2LS
 */

/** Return a result with decomposed characters. */
// UTF8PROC_COMPOSE   = (1<<3),
/** Return a result with decomposed characters. */
// UTF8PROC_DECOMPOSE = (1<<4),

struct KeyNormEncoder {
private:
  static u32 EncodeStringNormalized(byte *buf, std::span<const byte> data, bool is_case_sensitive) {
    auto opts = static_cast<utf8proc_option_t>(UTF8PROC_DECOMPOSE | UTF8PROC_STABLE |
                                               (is_case_sensitive ? 0 : UTF8PROC_CASEFOLD));

    auto *cp = reinterpret_cast<utf8proc_int32_t *>(buf);

    utf8proc_ssize_t n = utf8proc_decompose(reinterpret_cast<const utf8proc_uint8_t *>(data.data()),
                                            static_cast<utf8proc_ssize_t>(data.size()), cp,
                                            std::numeric_limits<utf8proc_ssize_t>::max(), opts);
    if (n < 0) throw std::runtime_error(std::string("decompose: ") + utf8proc_errmsg(n));

    n = utf8proc_reencode(cp, n, opts);
    if (n < 0) throw std::runtime_error(std::string("reencode: ") + utf8proc_errmsg(n));

    return static_cast<u32>(n + 1);
  }

public:
  template <typename T>
  static u32 EncodeUnsigned(byte *buf, T data) {
    T swapped = shared::ByteUtil::ByteSwapIfLittleEndian(data);
    std::memcpy(buf, &swapped, sizeof(T));
    return sizeof(T);
  }

  template <typename T>
  static u32 Encode(byte *buf, T data, bool is_data_null, KeySpecs specs) {
    u32 size = 0;

    if (specs.is_nullable) {
      buf[0] = (is_data_null) ? 0x00 : 0x01;
      size++;
      if (is_data_null) return size;
      buf++;
    }
    // TODO add after adding specs feature
    //  DB7_ASSERT(specs.is_nullable == is_data_null, "Passed null value on not null index column");

    if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) { // i32, i64...
      using UTyp = std::make_unsigned_t<T>;
      UTyp u;
      std::memcpy(&u, &data, sizeof(T));
      u ^= (UTyp(1) << (sizeof(UTyp) * 8 - 1));
      UTyp swapped = shared::ByteUtil::ByteSwapIfLittleEndian(u);
      std::memcpy(buf, &swapped, sizeof(UTyp));
      size += sizeof(T);
    } else if constexpr (std::is_unsigned_v<T>) { // u32, u64...
      size += EncodeUnsigned(buf, data);
    } else if constexpr (std::is_same_v<T, double>) { // double
      double d = data;
      if (d == 0.0)
        d = 0.0;
      else if (std::isnan(d))
        d = std::numeric_limits<double>::quiet_NaN();
      uint64_t u;
      std::memcpy(&u, &d, sizeof(u));
      uint64_t mask = (u >> 63) ? ~u64(0) : (u64(1) << 63);
      u ^= mask;
      u = shared::ByteUtil::ByteSwapIfLittleEndian(u);
      std::memcpy(buf, &u, sizeof(u));
      size += sizeof(T);
    } else if constexpr (std::is_same_v<T, std::span<const byte>> ||
                         std::is_same_v<T, std::span<byte>>) { // strings, bytes
                                                               // ...
      // TODO can be optimized heavily for ascii
      size += EncodeStringNormalized(buf, data, specs.is_case_sensitive);
    } else {
      DB7_UNREACHABLE();
    }

    return size;
  }

  static u16 MaxEncodedSize(const TypeSize &t, KeySpecs specs) {
    const u16 null_byte = specs.is_nullable ? 1 : 0;

    switch (t.type) {
    case PhysicalType::BOOL:
    case PhysicalType::I8:
    case PhysicalType::U8: return null_byte + 1;
    case PhysicalType::I16:
    case PhysicalType::U16: return null_byte + 2;
    case PhysicalType::I32:
    case PhysicalType::U32: return null_byte + 4;
    case PhysicalType::I64:
    case PhysicalType::U64:
    case PhysicalType::F64: return null_byte + 8;
    case PhysicalType::I128: return null_byte + 16;

    case PhysicalType::STRING:
      // NFD ≤ 3x codepoints, full casefold ≤ 3x; 8x input bytes is a safe
      // ceiling with margin. +1 for the 0x00 terminator.
      return null_byte + 4 * (12 + 1);

    case PhysicalType::INVALID: break;
    }
    DB7_UNREACHABLE();
  }

  static u16 MaxKeyLen(std::span<const TypeSize> types) {
    u16 n = 0;
    for (const auto &t : types) { n += MaxEncodedSize(t, {false, false}); }
    return n + sizeof(u64); // the tid suffix
  }

  static u32 SwitchType(byte *buf, void *ptr, const DataChunk *chunk, bool is_data_null,
                        PhysicalType type, KeySpecs specs) {
    switch (type) {
    case PhysicalType::BOOL:
    case PhysicalType::U8: return Encode(buf, *(u8 *)ptr, is_data_null, specs);
    case PhysicalType::I8: return Encode(buf, *(i8 *)ptr, is_data_null, specs);
    case PhysicalType::U16: return Encode(buf, *(u16 *)ptr, is_data_null, specs);
    case PhysicalType::I16: return Encode(buf, *(i16 *)ptr, is_data_null, specs);
    case PhysicalType::U32: return Encode(buf, *(u32 *)ptr, is_data_null, specs);
    case PhysicalType::I32: return Encode(buf, *(i32 *)ptr, is_data_null, specs);
    case PhysicalType::U64: return Encode(buf, *(u64 *)ptr, is_data_null, specs);
    case PhysicalType::I64: return Encode(buf, *(i64 *)ptr, is_data_null, specs);
    case PhysicalType::I128: return Encode(buf, *(__int128 *)ptr, is_data_null, specs);
    case PhysicalType::F64: return Encode(buf, *(double *)ptr, is_data_null, specs);
    case PhysicalType::STRING: {
      auto *entry = storage::VarlenEntry::Cast(reinterpret_cast<byte *>(ptr));
      std::span<const byte> data = entry->Data(chunk->Bytes());
      return Encode(buf, data, is_data_null, specs);
    }

    case PhysicalType::INVALID: break;
    }
    DB7_UNREACHABLE();
  }

  static Key BuildKey(byte *out, DataChunk *chunk, u64 key_value, std::vector<TypeSize> &types) {
    byte *cur = out;

    for (size_t i = 0; i < types.size(); i++) {
      void *ptr = chunk->GetByOidNullCheck(types[i].col_id);
      cur += SwitchType(cur, ptr, chunk, ptr == nullptr, types[i].type, {false, false});
    }

    cur += EncodeUnsigned(cur, key_value);

    u16 len = u16(cur - out);

    return Key{len, out};
  }
};
} // namespace db7::access
