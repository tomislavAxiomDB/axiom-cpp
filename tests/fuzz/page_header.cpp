#include "record_page.h"
#include <algorithm>
#include <array>
#include <cstdlib>
namespace {void Check(bool ok){if(!ok)std::abort();}}
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data,size_t size) {
    std::array<uint8_t,axiom::kRecordPageBytes> page{};
    std::copy_n(data,std::min(size,page.size()),page.data());
    const uint16_t header=uint16_t(page[0])*256+page[1];
    for(const auto format:{axiom::kLegacyRecordFormat,axiom::kTypedRecordFormat}) {
        const uint16_t allowed=format==axiom::kTypedRecordFormat?0x8fff:0x0fff;
        const auto offset=header&0x0fff;
        const auto expected=(header&~allowed)||offset==1||(offset==0&&header!=0)?axiom::kRecordPageBytes:offset;
        Check(axiom::RecordPageOffset(page.data(),format)==expected);
    }
    (void)axiom::VerifyRecordPage(page.data(),axiom::kChecksummedPageFormat);
    axiom::FinalizeRecordPage(page.data());Check(axiom::VerifyRecordPage(page.data(),axiom::kChecksummedPageFormat));
    const auto at=size?data[0]:0;page[at]^=1;
    Check(!axiom::VerifyRecordPage(page.data(),axiom::kChecksummedPageFormat));
    return 0;
}
