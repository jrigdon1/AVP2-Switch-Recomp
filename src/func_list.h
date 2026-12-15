// Function boundary ingest: decomp annotations and Ghidra-style CSV exports.
#pragma once
#include <cstdint>
#include <map>
#include <string>

namespace recomp {

struct FuncInfo {
    uint32_t va = 0;
    std::string name;       // best-effort; may be empty
    uint32_t size = 0;      // 0 = unknown (derive later from next function / CFG)
    std::string source;     // where we learned about it
    bool stub = false;      // decomp marks it "STUB" (doesn't byte-match)
};

class FuncList {
public:
    // Scan *.cpp/*.h under dir for "// FUNCTION|STUB: <MODULE> 0x<addr>" markers.
    // module filters e.g. "LITHTECH"; empty = accept all. Returns count added.
    size_t addFromAnnotations(const std::string& dir, const std::string& module);
    size_t filesScanned() const { return filesScanned_; }
    size_t markersSeen() const { return markersSeen_; }   // matching module, incl. duplicates

    // CSV/TSV/whitespace lines containing a hex address and a name, any column order,
    // optional size column. Header lines are skipped. Returns count added.
    size_t addFromCsv(const std::string& path);

    void add(FuncInfo f);   // first writer wins for names; sizes fill in if unknown
    const std::map<uint32_t, FuncInfo>& all() const { return funcs_; }

    // Fills size for entries with size==0 as distance to next function start,
    // clamped to maxGap (conservative; real sizes come from CFG analysis).
    void inferSizes(uint32_t maxGap);

private:
    std::map<uint32_t, FuncInfo> funcs_;
    size_t filesScanned_ = 0, markersSeen_ = 0;
};

} // namespace recomp
