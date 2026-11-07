#include "varint.h"
#include "record_format.h"
#include <array>
#include <cstdlib>
#include <limits>

namespace {
template<class T> std::pair<T,size_t> Reference(const uint8_t* data,size_t size,size_t maximum) {
    __uint128_t value=0;
    for(size_t i=0;i<size&&i<maximum;++i){
        value=value*128+(data[i]&127);
        if(value>std::numeric_limits<T>::max())return {0,0};
        if(!(data[i]&128))return {T(value),i+1};
    }
    return {0,0};
}
void Check(bool ok){if(!ok)std::abort();}
}
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data,size_t size) {
    Check(axiom::DecodeVarint(data,size)==Reference<uint32_t>(data,size,5));
    Check(axiom::DecodeVarint64(data,size)==Reference<uint64_t>(data,size,10));
    uint64_t value=0;for(size_t i=0;i<size&&i<8;++i)value=value*256+data[i];
    std::array<uint8_t,10> bytes{};
    const auto length=axiom::EncodeVarint64(bytes.data(),bytes.size(),value);
    Check(length>0&&axiom::DecodeVarint64(bytes.data(),length)==std::make_pair(value,length));
    for(size_t i=0;i<length;++i)Check(axiom::DecodeVarint64(bytes.data(),i).second==0);
    const auto small=uint32_t(value);const auto count=axiom::EncodeVarint(bytes.data(),bytes.size(),small);
    Check(count>0&&axiom::DecodeVarint(bytes.data(),count)==std::make_pair(small,count));
    for(size_t i=0;i<count;++i)Check(axiom::DecodeVarint(bytes.data(),i).second==0);
    return 0;
}
