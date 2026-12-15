// Per-function control-flow recovery (recursive descent) and whole-image function discovery.
#pragma once
#include "decoder.h"
#include "func_list.h"
#include "pe_image.h"
#include <map>
#include <set>
#include <string>
#include <vector>

namespace recomp {

struct Block {
    uint32_t start = 0, end = 0;          // [start, end)
    Flow term = Flow::Next;               // how the block ends (Next = falls into a leader)
    std::vector<uint32_t> succ;           // successor block starts inside this function
};

struct JumpTable {
    uint32_t jmpVA = 0, tableVA = 0, count = 0;
    uint32_t indexTableVA = 0;            // nonzero for two-level (byte index table) switches
    bool bounded = true;                  // false = size guessed from the table contents (review these)
    std::vector<uint32_t> targets;
};

struct FuncCfg {
    uint32_t entry = 0;
    std::map<uint32_t, Insn> insns;
    std::map<uint32_t, Block> blocks;
    std::set<uint32_t> callTargets;       // direct calls into code
    std::set<uint32_t> tailTargets;       // jumps/fallthrough into another function (tail calls)
    std::set<uint32_t> importRefs;        // IAT slots called/jumped through
    std::vector<JumpTable> tables;
    std::vector<uint32_t> unresolvedJmps; // indirect jmps we could not resolve
    std::map<uint32_t, std::pair<std::string, std::string>> jmpNotes;  // jmp VA -> (operand shape, context bytes)
    std::vector<std::pair<uint32_t, uint32_t>> dataRanges;  // (va, bytes) of in-code data we consumed
    uint32_t indirectCalls = 0;
    std::vector<std::string> errors;
    bool ok() const { return errors.empty(); }
    uint32_t byteCount() const;
};

class Analyzer {
public:
    // `known` = every function entry we currently believe in. It's held by reference: the caller may
    // grow it between analyze() calls.
    Analyzer(const PeImage& pe, const std::set<uint32_t>& known);
    FuncCfg analyze(uint32_t entry) const;
private:
    const PeImage& pe_;
    const std::set<uint32_t>& known_;
    std::set<uint32_t> iat_;
};

struct Gap { uint32_t va = 0, size = 0; bool padding = false; };

struct DiscoveryOptions {
    bool scanDataPtrs = false;     // code pointers in .rdata/.data (vtables, unwind tables) and in push/mov immediates (EH stubs, callbacks)
    bool scanPrologues = false;    // `push ebp; mov ebp,esp` in still-uncovered code
};

struct DiscoveryResult {
    std::map<uint32_t, FuncCfg> funcs;
    std::map<uint32_t, std::string> origin;   // entry -> "seed" | "call" | "tail" | "dataptr" | "immptr" | "prologue"
    std::set<uint32_t> importRefs;
    std::map<uint32_t, std::string> rejected;  // speculative entry candidates (data/immediate pointers, prologues) we declined
    std::vector<uint8_t> cover;               // per image byte (index = RVA): 0 none, 1 insn, 2 data
    std::vector<Gap> gaps;                    // uncovered runs inside code sections
    uint64_t codeBytes = 0, insnBytes = 0, dataBytes = 0;
};

DiscoveryResult discover(const PeImage& pe, const FuncList& seeds, const DiscoveryOptions& opt);

} // namespace recomp
