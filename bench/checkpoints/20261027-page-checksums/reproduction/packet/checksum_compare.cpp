#include <absl/crc/crc32c.h>
#define XXH_INLINE_ALL
#include <xxhash.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <algorithm>
volatile uint64_t sink;
__attribute__((noinline)) uint32_t xxh(const char* p) { return static_cast<uint32_t>(XXH3_64bits(p,4092)); }
__attribute__((noinline)) uint32_t crc(const char* p) { return static_cast<uint32_t>(absl::ComputeCrc32c(absl::string_view(p,4092))); }
int main() {
 char* data=nullptr; if(posix_memalign(reinterpret_cast<void**>(&data),4096,64ull<<20)) return 1;
 uint64_t state=1234; for(size_t i=0;i<(64ull<<20);++i){state^=state<<13;state^=state>>7;state^=state<<17;data[i]=state;}
 for(size_t pages: {size_t(8),size_t(16384)}) for(int round=0;round<3;++round) for(int order=0;order<2;++order){
  bool use_crc=(round+order)%2; auto fn=use_crc?crc:xxh; size_t count=1048576; uint64_t sum=0;
  auto begin=std::chrono::steady_clock::now(); for(size_t i=0;i<count;++i) sum+=fn(data+(i%pages)*4096);
  auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count();sink=sum;
  std::printf("{\"algorithm\":\"%s\",\"pages\":%zu,\"round\":%d,\"ns_per_page\":%.3f,\"GiB_per_s\":%.3f,\"digest_sum\":%llu}\n", use_crc?"absl_crc32c":"xxh3_low32",pages,round,double(ns)/count,double(count)*4092/ns*(1e9/(1ull<<30)),(unsigned long long)sum);
 }
 std::free(data);
}
