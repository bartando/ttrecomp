#pragma once
#include "decomp/compare.h"
#include "generated/default/tabletennis_init.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <cstdio>

namespace tabletennis::decomp {
inline uint8_t* GuestBytes(uint8_t* base, uint32_t address) {
  return REX_RAW_ADDR(address);
}
struct Range { uint32_t address, size; };

// The reviewed lifts use at most three small float/word ranges. Coalesce
// overlaps before swapping: local pointer aliasing then matches guest aliasing,
// including sequential stores followed by loads through another argument.
class Words {
 public:
  Words(uint8_t* base, std::initializer_list<Range> ranges) : base_(base) {
    for (auto range : ranges) {
      if ((range.address & 3) || uint64_t(range.address) + range.size > 0x100000000ull) {
        valid_ = false;
        return;
      }
      ranges_[count_++] = range;
    }
    std::sort(ranges_.begin(), ranges_.begin() + count_,
              [](Range a, Range b) { return a.address < b.address; });
    size_t merged = 0;
    for (size_t i = 0; i < count_; ++i) {
      auto r = ranges_[i];
      if (merged && uint64_t(r.address) <= uint64_t(ranges_[merged - 1].address) + ranges_[merged - 1].size) {
        auto& previous = ranges_[merged - 1];
        previous.size = std::max(uint64_t(previous.size), uint64_t(r.address) + r.size - previous.address);
      } else {
        ranges_[merged++] = r;
      }
    }
    count_ = merged;
    for (size_t i = 0; i < count_; ++i) {
      if (ranges_[i].size > sizeof(storage_[i])) { valid_ = false; return; }
      for (uint32_t offset = 0; offset < ranges_[i].size; offset += 4) {
        uint32_t bits;
        std::memcpy(&bits, GuestBytes(base_, ranges_[i].address + offset), 4);
        if constexpr (std::endian::native == std::endian::little) bits = std::byteswap(bits);
        std::memcpy(storage_[i].data() + offset / 4, &bits, 4);
      }
    }
  }
  bool valid() const { return valid_; }
  float* at(uint32_t address) {
    for (size_t i = 0; i < count_; ++i)
      if (address >= ranges_[i].address && uint64_t(address) < uint64_t(ranges_[i].address) + ranges_[i].size)
        return storage_[i].data() + (address - ranges_[i].address) / 4;
    return nullptr;
  }
  std::string describe() const {
    std::string result;
    char word[32];
    for (size_t i = 0; i < count_; ++i) {
      std::snprintf(word, sizeof(word), " %08X:", ranges_[i].address);
      result += word;
      for (uint32_t offset = 0; offset < ranges_[i].size; offset += 4) {
        uint32_t bits; std::memcpy(&bits, storage_[i].data()+offset/4,4);
        std::snprintf(word, sizeof(word), "%08X", bits);
        result += word;
      }
    }
    return result;
  }
  // Report the first out-of-bound difference and any tolerated FP difference.
  Comparison compare(std::initializer_list<Range> outputs, uint64_t float_mask, uint32_t ulps) const {
    Comparison result;
    for (size_t i = 0; i < count_; ++i)
      for (uint32_t offset = 0; offset < ranges_[i].size; offset += 4) {
        uint32_t actual, expected;
        std::memcpy(&actual, GuestBytes(base_, ranges_[i].address + offset), 4);
        if constexpr (std::endian::native == std::endian::little) actual = std::byteswap(actual);
        std::memcpy(&expected, storage_[i].data() + offset / 4, 4);
        if (actual == expected) continue;
        const auto address = ranges_[i].address + offset;
        bool floating = false;
        for (auto output : outputs)
          if (address >= output.address && address < uint64_t(output.address) + output.size)
            floating |= bool(float_mask & (uint64_t(1) << ((address - output.address) / 4)));
        const auto difference = floating ? CompareF32(actual, expected, ulps) : Difference::mismatch;
        if (difference == Difference::fp && !result.fp_address) result.fp_address = address;
        if (difference == Difference::mismatch && !result.mismatch) {
          result.mismatch = address;
          result.native_bits = expected;
          result.reference_bits = actual;
        }
      }
    return result;
  }
  void commit(std::initializer_list<Range> outputs) {
    for (auto range : outputs)
      for (uint32_t offset = 0; offset < range.size; offset += 4) {
        uint32_t bits;
        std::memcpy(&bits, at(range.address + offset), 4);
        if constexpr (std::endian::native == std::endian::little) bits = std::byteswap(bits);
        std::memcpy(GuestBytes(base_, range.address + offset), &bits, 4);
      }
  }

 private:
  uint8_t* base_;
  std::array<Range, 3> ranges_{};
  alignas(16) std::array<std::array<float, 48>, 3> storage_{};
  size_t count_ = 0;
  bool valid_ = true;
};
}
