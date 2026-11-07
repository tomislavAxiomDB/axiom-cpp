#include "axiom/write_batch.h"
#include <cstdlib>
#include <string>
namespace {
void Check(bool ok){if(!ok)std::abort();}
class Rebuild final:public axiom::WriteBatch::Handler {
public:
    axiom::WriteBatch batch;
    axiom::Status Record(axiom::WriteBatch::Type type,uint32_t family,axiom::Slice key,axiom::Slice value)override {
        switch(type){
        case axiom::WriteBatch::Type::kPut:return batch.Put(key,value,family);
        case axiom::WriteBatch::Type::kDelete:return batch.Delete(key,family);
        case axiom::WriteBatch::Type::kDeleteRange:return batch.DeleteRange(key,value,family);
        case axiom::WriteBatch::Type::kMerge:return batch.Merge(key,value,family);
        }
        std::abort();
    }
};
}
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data,size_t size) {
    axiom::WriteBatch batch;Check(batch.Put("retained","before invalid decode").ok());
    const auto original=batch.Data().ToString();const auto count=batch.Count();
    const auto status=batch.SetContents({data,size});
    if(!status.ok()){Check(batch.Data().ToString()==original&&batch.Count()==count);return 0;}
    Rebuild rebuilt;Check(batch.Iterate(rebuilt).ok());
    Check(rebuilt.batch.Count()==batch.Count()&&rebuilt.batch.Data().ToString()==batch.Data().ToString());
    axiom::WriteBatch copy;Check(copy.SetContents(batch.Data()).ok());
    Check(copy.Count()==batch.Count()&&copy.Data().ToString()==batch.Data().ToString());
    return 0;
}
