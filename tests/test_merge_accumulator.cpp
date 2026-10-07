#include "merge_accumulator.h"
#include "version_retention.h"
#include <iostream>
#include <stdexcept>

namespace {
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Ok(const axiom::Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
class Append final : public axiom::MergeOperator {
public:
    const char* Name() const override { return "test.append.v1"; }
    axiom::Status PartialMerge(axiom::Slice, axiom::Slice older, axiom::Slice newer,
                               std::vector<uint8_t>* output) const override {
        if (older.ToString() == "reject") return axiom::Status::Corruption("invalid operand");
        if (older.ToString() == "throw") throw std::runtime_error("operator failure");
        if (!older.empty()) output->insert(output->end(), older.data(), older.data() + older.size());
        if (!newer.empty()) output->insert(output->end(), newer.data(), newer.data() + newer.size());
        return {};
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* base, axiom::Slice operand,
                            std::vector<uint8_t>* output) const override {
        return PartialMerge(key, base ? *base : axiom::Slice{}, operand, output);
    }
};
void Composition() {
    Append append;
    axiom::MergeAccumulator values(append, "key");
    Ok(values.AddOlder("third")); Ok(values.AddOlder("second"));
    const axiom::Slice first("first"); std::vector<uint8_t> result;
    Ok(values.Resolve(&first, &result));
    Require(std::string(result.begin(), result.end()) == "firstsecondthird", "noncommutative merge order changed");
    Require(values.AddOlder("reject").IsCorruption() && values.AddOlder("throw").IsIOError(), "operator error escaped");
    Ok(values.Resolve(nullptr, &result));
    Require(std::string(result.begin(), result.end()) == "secondthird", "failed composition damaged prior operands");
    axiom::MergeAccumulator empty(append, "key"); Ok(empty.AddOlder({})); Ok(empty.Resolve(nullptr, &result));
    Require(!empty.empty() && result.empty(), "empty operand became absence/deletion");
    axiom::MergeAccumulator bounded(append, "key", 3); Ok(bounded.AddOlder("ab"));
    Require(bounded.AddOlder("cd").IsInvalidArgument(), "composed operand exceeded limit");
    result = {99}; Require(bounded.Resolve(&first, &result).IsInvalidArgument() && result == std::vector<uint8_t>{99},
                          "failed resolution replaced caller output");
}
void Retention() {
    using T = axiom::RecordType;
    axiom::VersionRetention plan({8, 3}); axiom::VersionRetention::Cursor cursor(plan);
    Require(cursor.Keep(10, T::kMerge) && cursor.Keep(9, T::kMerge) && cursor.Keep(8, T::kPut) &&
            cursor.Keep(7, T::kMerge) && cursor.Keep(6, T::kDelete) && !cursor.Keep(5, T::kPut) &&
            cursor.Keep(2, T::kMerge) && cursor.Keep(1, T::kPut), "snapshot merge chain lost its base");
    cursor.ResetKey();
    Require(cursor.Keep(10, T::kPut) && !cursor.Keep(9, T::kMerge) &&
            !cursor.Keep(8, T::kPut) && cursor.Keep(7, T::kPut), "new Put retained an unnecessary newer chain");
    axiom::VersionRetention latest; axiom::VersionRetention::Cursor only(latest);
    Require(only.Keep(9, T::kMerge) && only.Keep(8, T::kMerge) && only.Keep(7, T::kPut) &&
            !only.Keep(6, T::kMerge), "latest merge chain was truncated or resurrected old operands");
}
}
int main() {
    try { Composition(); Retention(); std::cout << "PASS associative merge ordering, limits, failures and snapshot chains\n"; }
    catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
