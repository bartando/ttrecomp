// Standalone diagnostic runner, built by tools/check_decomp_hooks.py only.
#include "generated/default/tabletennis_init.h"
#include <rex/cvar.h>
#include "decomp/compare.h"
using namespace tabletennis::decomp;
#include <array>
#include <cstdio>
#include <fstream>
#include <map>
#include <sys/mman.h>
#include <vector>

struct Entry { PPCFunc* native; PPCFunc* original; };
#define ENTRY(a) {0x##a, {sub_##a, __imp__sub_##a}}
static const std::map<uint32_t, Entry> entries = {
  ENTRY(820C3AD8), ENTRY(820D04F0), ENTRY(82118278), ENTRY(820C3F10),
  ENTRY(820C3F98), ENTRY(82175D88), ENTRY(820D05A0), ENTRY(8223F840),
  ENTRY(820D7B90), ENTRY(820D7B30), ENTRY(8214EA10), ENTRY(8223ECB0),
  ENTRY(821181C8), ENTRY(820C40A8), ENTRY(824301D8), ENTRY(824302B0),
  ENTRY(82431910), ENTRY(82434100), ENTRY(82434520), ENTRY(823FA1E0), ENTRY(823FA2A0)
};

static bool ArithmeticWord(uint32_t hook, uint32_t word, uint32_t a, uint32_t b, uint32_t c) {
  uint32_t start = a, size = 0; uint64_t mask = 0;
  switch (hook) {
    case 0x820C3AD8: case 0x821181C8: start &= ~15u; size = 64; mask = 0x7777; break;
    case 0x820D04F0: return word == a || word == b;
    case 0x820D7B90: case 0x820D7B30: size = 64; mask = 0x7777; break;
    case 0x82118278: case 0x820C3F10: case 0x820C3F98: case 0x820C40A8: size = 48; mask = 0x777; break;
    case 0x82175D88: start &= ~15u; size = 32; mask = 0xFF; break;
    case 0x820D05A0: start &= ~15u; size = 48; mask = 0xFF0; break;
    case 0x8214EA10: start = c; size = 16; mask = 0xF; break;
    case 0x8223ECB0: size = 16; mask = 0xF; break;
    case 0x823FA1E0: case 0x823FA2A0: size = 24; mask = 0x3F; break;
  }
  return word >= start && uint64_t(word) < uint64_t(start) + size &&
         bool(mask & (uint64_t(1) << ((word-start)/4)));
}

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  auto* base = static_cast<uint8_t*>(mmap(nullptr, 0x100000000ull, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANON, -1, 0));
  if (base == MAP_FAILED) return 2;
  for (auto [address, entry] : entries) {
    char name[64]; std::snprintf(name,sizeof(name),"tabletennis_decomp_%08X",address);
    rex::cvar::SetFlagByName(name,"true");
  }
  std::ifstream image(argv[1], std::ios::binary);
  image.read(reinterpret_cast<char*>(base + 0x82000000), 0x770000);
  if (image.gcount() != 0x770000) return 2;
  std::ifstream cases(argv[2], std::ios::binary);
  auto read = [&](auto& value) {
    cases.read(reinterpret_cast<char*>(&value), sizeof(value));
    return bool(cases);
  };
  uint32_t address, index, ret, arena, size, r3, r4, r5, patches;
  double f1;
  uint64_t total = 0, errors = 0, fp_cases = 0;
  std::map<uint32_t, std::pair<uint64_t,uint64_t>> counts;
  while (read(address)) {
    read(index); read(ret); read(arena); read(size); read(r3); read(r4); read(f1); read(r5);
    uint8_t* data = REX_RAW_ADDR(arena);
    std::vector<uint8_t> input(size), expected(size);
    cases.read(reinterpret_cast<char*>(input.data()), size);
    read(patches);
    for (uint32_t i = 0; i < patches; ++i) {
      uint32_t ptr, len; read(ptr); read(len);
      cases.read(reinterpret_cast<char*>(base + ptr), len);
    }
    PPCContext initial{};
    initial.r1.u64 = 0x70010000;
    initial.r3.u64 = r3; initial.r4.u64 = r4; initial.r5.u64 = r5;
    initial.f1.f64 = f1;
    initial.fpscr.InitHost();
    auto reference = initial;
    std::memcpy(data, input.data(), size);
    rex::cvar::SetFlagByName("tabletennis_decomp_native", "false");
    entries.at(address).original(reference, base);
    std::memcpy(expected.data(), data, size);
    std::memcpy(data, input.data(), size);
    auto native = initial;
    native.fpscr.setcsr(initial.fpscr.csr);
    rex::cvar::SetFlagByName("tabletennis_decomp_native", "true");
    entries.at(address).native(native, base);
    uint32_t difference = 0; bool fp_case = false;
    for (uint32_t i = 0; i < size; ++i) {
      if (expected[i] == data[i]) continue;
      auto offset = i & ~3u;
      uint32_t n, r; std::memcpy(&n,data+offset,4); std::memcpy(&r,expected.data()+offset,4);
      if (ArithmeticWord(address,arena+offset,r3,r4,r5) && CompareF32(std::byteswap(n),std::byteswap(r)) == Difference::fp) {
        fp_case = true; i = offset + 3;
      } else { difference = arena+i; break; }
    }
    auto scalar_difference = ret == 2 ? CompareF64(native.f1.u64,reference.f1.u64) : Difference::exact;
    fp_case |= scalar_difference == Difference::fp;
    fp_cases += fp_case;
    bool bad_ret = ret == 1 ? native.r3.u32 != reference.r3.u32 : scalar_difference == Difference::mismatch;
    auto& count = counts[address]; ++count.first; ++total;
    if (difference || bad_ret) {
      ++errors;
      if (count.second == 0 && difference) {
        const auto offset = (difference - arena) & ~3u;
        uint32_t n, r; std::memcpy(&n, data+offset,4); std::memcpy(&r,expected.data()+offset,4);
        std::fprintf(stderr,"DETAIL %08X trial=%u offset=%u native=%08X reference=%08X r3=%08X r4=%08X r5=%08X f1=%.17g\n",
            address,index,offset,std::byteswap(n),std::byteswap(r),r3,r4,r5,f1);
      }
      if (++count.second <= 5)
        std::fprintf(stderr,"FAIL %08X trial=%u address=%08X return=%d native=%016llX reference=%016llX\n",
            address,index,difference,bad_ret,(unsigned long long)(ret==2?native.f1.u64:native.r3.u64),
            (unsigned long long)(ret==2?reference.f1.u64:reference.r3.u64));
    }
  }
  for (auto [addr, count] : counts)
    std::printf("%08X cases=%llu mismatches=%llu\n", addr, count.first, count.second);
  std::printf("TOTAL cases=%llu mismatches=%llu fp_class=%llu\n", total, errors, fp_cases);
  return errors ? 1 : 0;
}
