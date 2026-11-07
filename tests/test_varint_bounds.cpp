#include "varint.h"
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace {void Check(bool ok){if(!ok)throw std::runtime_error("32-bit varint boundary mismatch");}}
int main() {
    try {
        // The discovered encoding is 2^32, not zero. A decoder must reject it.
        const std::array<uint8_t,5> overflow{0x90,0x80,0x80,0x80,0};
        Check(axiom::DecodeVarint(overflow.data(),overflow.size()).second==0);
        for(unsigned first=0x80;first<=0xff;++first)for(unsigned tail:{0u,1u,127u}) {
            const std::array<uint8_t,5> bytes{uint8_t(first),0xff,0xff,0xff,uint8_t(tail)};
            uint64_t reference=0;for(auto byte:bytes)reference=reference*128+(byte&127);
            const auto decoded=axiom::DecodeVarint(bytes.data(),bytes.size());
            if(reference>UINT32_MAX)Check(decoded.second==0);
            else Check(decoded.first==reference&&decoded.second==bytes.size());
            for(size_t length=0;length<bytes.size();++length)Check(axiom::DecodeVarint(bytes.data(),length).second==0);
        }
        for(uint32_t value:{0u,1u,127u,128u,16383u,16384u,2097151u,2097152u,268435455u,268435456u,UINT32_MAX}) {
            std::array<uint8_t,5> bytes{};const auto length=axiom::EncodeVarint(bytes.data(),bytes.size(),value);
            const auto decoded=axiom::DecodeVarint(bytes.data(),length);Check(decoded.first==value&&decoded.second==length);
        }
        // Existing acceptance of leading zero groups is unaffected.
        const std::array<uint8_t,5> zero{0x80,0x80,0x80,0x80,0};
        Check(axiom::DecodeVarint(zero.data(),zero.size())==std::make_pair(uint32_t{0},zero.size()));
        std::cout<<"PASS overflow rejection, all five-byte high groups, truncation and valid boundaries\n";return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
