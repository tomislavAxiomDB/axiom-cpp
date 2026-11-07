#include "record_format.h"
#include <cstdlib>
namespace {void Check(bool ok){if(!ok)std::abort();}}
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data,size_t size) {
    uint64_t tag=0,base=0;
    for(size_t i=0;i<size&&i<8;++i)tag=tag*256+data[i];
    for(size_t i=8;i<size&&i<16;++i)base=base*256+data[i];
    uint64_t sequence=0;axiom::RecordType type{};
    const bool valid=axiom::DecodeRecordTag(tag,base,sequence,type);
    const auto kind=tag%8,delta=tag/8;
    const bool expected=kind>=1&&kind<=4&&base<=axiom::kMaxRecordSequence&&delta<=axiom::kMaxRecordSequence-base;
    Check(valid==expected);
    if(valid)Check(sequence==base+delta&&static_cast<uint64_t>(type)==kind-1);
    const uint32_t key_bytes=uint32_t(tag),value_bytes=uint32_t(base);
    axiom::EncodedRecordHeader header;
    const auto record_type=static_cast<axiom::RecordType>(size?data[0]:0);
    const uint64_t record_sequence=tag&axiom::kMaxRecordSequence;
    const uint64_t record_base=base&axiom::kMaxRecordSequence;
    if(header.Encode(axiom::kTypedRecordFormat,record_base,key_bytes,value_bytes,record_sequence,record_type)) {
        const auto key=axiom::DecodeVarint64(header.key_length.data(),header.key_length_bytes);
        Check(key.first==uint64_t(key_bytes)+1&&key.second==header.key_length_bytes);
        const auto encoded=axiom::DecodeVarint64(header.metadata.data(),header.metadata_bytes);
        Check(encoded.second>0&&axiom::DecodeRecordTag(encoded.first,record_base,sequence,type));
        Check(sequence==record_sequence&&type==record_type);
        const auto value=axiom::DecodeVarint(header.metadata.data()+encoded.second,header.metadata_bytes-encoded.second);
        Check(value.first==value_bytes&&value.second+encoded.second==header.metadata_bytes);
    }
    return 0;
}
