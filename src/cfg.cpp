#include "cfg.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_set>

namespace recomp {

uint32_t FuncCfg::byteCount() const {
    uint32_t n = 0;
    for (const auto& kv : insns) n += kv.second.len;
    return n;
}

Analyzer::Analyzer(const PeImage& pe, const std::set<uint32_t>& known) : pe_(pe), known_(known) {
    for (const auto& im : pe.imports()) iat_.insert(im.iatVA);
}

namespace {
char hexbuf[32];
std::string hex(uint32_t v) { std::snprintf(hexbuf, sizeof hexbuf, "0x%08x", v); return hexbuf; }

// cmp <reg>, imm  (the guard in front of a switch's jump table) -> imm, else -1
int cmpImmOf(const Insn& c) {
    if ((c.opcode == 0x83 || c.opcode == 0x81) && c.hasModrm && c.mod == 3 && c.reg == 7) return c.imm;
    if (c.opcode == 0x3D || c.opcode == 0x3C) return c.imm;
    return -1;
}
} // namespace

FuncCfg Analyzer::analyze(uint32_t entry) const {
    FuncCfg f;
    f.entry = entry;
    std::set<uint32_t> leaders{entry};
    std::vector<uint32_t> work{entry};
    auto err = [&](const std::string& s) { if (f.errors.size() < 32) f.errors.push_back(s); };

    auto branchTo = [&](uint32_t t, uint32_t from) {
        if (!pe_.isCodeVA(t)) { err("branch at " + hex(from) + " leaves code: " + hex(t)); return; }
        if (t != entry && (known_.count(t) || t < entry)) { f.tailTargets.insert(t); return; }
        if (leaders.insert(t).second || !f.insns.count(t)) work.push_back(t);
    };

    while (!work.empty()) {
        uint32_t va = work.back();
        work.pop_back();
        std::vector<Insn> hist;
        for (;;) {
            if (f.insns.count(va)) break;
            if (!pe_.isCodeVA(va)) { err("fell out of code at " + hex(va)); break; }
            if (va != entry && known_.count(va)) { f.tailTargets.insert(va); break; }
            const uint8_t* p = pe_.ptr(va, 1);
            size_t avail = pe_.sizeOfImage() - (va - pe_.imageBase());
            Insn in;
            if (!p || !decode(p, avail, va, in)) { err("undecodable bytes at " + hex(va)); break; }
            f.insns.emplace(va, in);
            if (in.isAbsMem() && iat_.count((uint32_t)in.disp)) f.importRefs.insert((uint32_t)in.disp);   // mov r,[iat] / call [iat] / ...
            if (in.opcode >= 0xA0 && in.opcode <= 0xA3 && iat_.count((uint32_t)in.imm)) f.importRefs.insert((uint32_t)in.imm);  // mov eax,[moffs]
            hist.push_back(in);
            if (hist.size() > 16) hist.erase(hist.begin());
            uint32_t next = va + in.len;

            // Records why an indirect jmp is unresolved: operand shape + the bytes of the last few instructions.
            auto unres = [&](const std::string& extra) {
                f.unresolvedJmps.push_back(va);
                std::string shape;
                if (in.hasModrm && in.mod == 3) shape = "jmp reg";
                else if (in.isAbsMem()) shape = "jmp [abs]";
                else if (in.hasSib) shape = (in.index == 4 ? "jmp [base+disp] (sib)" : (in.base == 5 && in.mod == 0 ? "jmp [idx*" : "jmp [base+idx*") + std::to_string(1 << in.scale) + "+disp]");
                else shape = "jmp [reg+disp]";
                std::string ctx;
                for (size_t k = hist.size() > 5 ? hist.size() - 5 : 0; k < hist.size(); ++k) {
                    if (!ctx.empty()) ctx += " | ";
                    for (uint32_t b = 0; b < hist[k].len; ++b) { char t[4]; std::snprintf(t, sizeof t, "%02x ", *pe_.ptr(hist[k].va + b, 1)); ctx += t; }
                }
                std::string tinfo;
                if (in.isSibTable()) {            // always show what the would-be table contains
                    uint32_t tv = (uint32_t)in.disp;
                    char t[48]; std::snprintf(t, sizeof t, " [table@0x%08x dwords:", tv); tinfo = t;
                    for (int i = 0; i < 6; ++i) { if (!pe_.ptr(tv + 4u * i, 4)) break; std::snprintf(t, sizeof t, " %08x", pe_.read32(tv + 4u * i)); tinfo += t; }
                    tinfo += "]";
                }
                f.jmpNotes[va] = {shape, ctx + extra + tinfo};
            };

            bool cont = false;
            switch (in.flow) {
                case Flow::Next: cont = true; break;
                case Flow::Call:
                    if (pe_.isCodeVA(in.target)) f.callTargets.insert(in.target);
                    else err("call at " + hex(va) + " leaves code: " + hex(in.target));
                    cont = true; break;
                case Flow::CallInd:
                    ++f.indirectCalls;
                    if (in.isAbsMem() && iat_.count((uint32_t)in.disp)) f.importRefs.insert((uint32_t)in.disp);
                    cont = true; break;
                case Flow::Jmp: branchTo(in.target, va); break;
                case Flow::Jcc: case Flow::Loop:
                    branchTo(in.target, va);
                    leaders.insert(next);
                    cont = true; break;
                case Flow::JmpInd: {
                    if (in.isAbsMem() && iat_.count((uint32_t)in.disp)) { f.importRefs.insert((uint32_t)in.disp); break; }  // import thunk
                    // VC6 emits `jmp dword ptr [idx*4 + table]` directly.
                    const Insn* tab = (in.isSibTable() && in.scale == 2) ? &in : nullptr;
                    if (!tab) { unres(""); break; }

                    JumpTable jt; jt.jmpVA = va; jt.tableVA = (uint32_t)tab->disp;
                    // 1) switch bound from the guarding `cmp reg, N ; ja/jae default`
                    int count = -1;
                    for (int k = (int)hist.size() - 2; k >= 1 && count < 0; --k) {
                        const Insn& j = hist[k];
                        bool ja = j.opcode == 0x77 || j.opcode == 0x0F87, jae = j.opcode == 0x73 || j.opcode == 0x0F83;
                        if (!ja && !jae) continue;
                        int n = cmpImmOf(hist[k - 1]);
                        if (n >= 0 && n < 4096) count = ja ? n + 1 : n;
                        break;
                    }
                    // 2) two-level switch: index register loaded by `movzx r, byte [reg + indexTable]`
                    uint32_t idxTable = 0;
                    for (int k = (int)hist.size() - 2; k >= 0; --k) {
                        const Insn& m = hist[k];
                        bool loadsByte = m.opcode == 0x0FB6 || (m.opcode == 0x8A && m.reg < 4);   // movzx r32,byte / mov r8,byte (cl,dl.. alias ecx,edx..)
                        if (loadsByte && m.isMem() && m.reg == tab->index && !m.hasSib && m.mod == 2) { idxTable = (uint32_t)m.disp; break; }
                    }
                    if (idxTable && count > 0) {
                        const uint8_t* bp = pe_.ptr(idxTable, (uint32_t)count);
                        if (bp) {
                            uint32_t mx = 0;
                            for (int i = 0; i < count; ++i) mx = std::max<uint32_t>(mx, bp[i]);
                            jt.indexTableVA = idxTable;
                            f.dataRanges.emplace_back(idxTable, (uint32_t)count);
                            count = (int)mx + 1;
                        } else count = -1;
                    }
                    if (count < 0) {   // no guard found: guess from the table's contents, flagged for review
                        jt.bounded = false;
                        auto guess = [&](uint32_t base) {
                            int n = 0;
                            while (n < 512) {
                                uint32_t at = base + 4u * (uint32_t)n;
                                if (!pe_.ptr(at, 4)) break;
                                uint32_t t = pe_.read32(at);
                                if (!pe_.isCodeVA(t) || t < entry || t > entry + 0x10000) break;
                                ++n;
                            }
                            return n;
                        };
                        count = guess(jt.tableVA);
                        // memcpy-style `jmp [eax*4 + T-4]` (index starts at 1): the real table begins one dword later.
                        if (count < 2) { int c2 = guess(jt.tableVA + 4); if (c2 >= 2) { jt.tableVA += 4; count = c2; } }
                        // memmove-style `neg ecx ; jmp [ecx*4 + T]`: indices are <= 0, so the entries END at `disp`
                        // (or at disp-4 when index 0 is unused). Walk backwards over valid code pointers.
                        if (count < 2) {
                            auto okEntry = [&](uint32_t at) {
                                if (!pe_.ptr(at, 4)) return false;
                                {   // never claim bytes that are part of an instruction we already decoded (e.g. the jmp's own disp32)
                                    auto nx = f.insns.upper_bound(at + 3);
                                    if (nx != f.insns.begin()) { --nx; if (nx->first + nx->second.len > at) return false; }
                                }
                                uint32_t t = pe_.read32(at);
                                return pe_.isCodeVA(t) && t >= entry && t <= entry + 0x10000;
                            };
                            uint32_t top = okEntry(jt.tableVA) ? jt.tableVA : jt.tableVA - 4;
                            if (okEntry(top)) {
                                int n = 0;
                                while (n < 512 && okEntry(top - 4u * (uint32_t)n)) ++n;
                                if (n >= 2) { count = n; jt.tableVA = top - 4u * (uint32_t)(n - 1); }
                            }
                        }
                        if (count < 2) { unres(" [no cmp/ja guard found, table guess failed]"); break; }
                    }
                    bool good = pe_.ptr(jt.tableVA, 4u * (uint32_t)count) != nullptr;
                    for (int i = 0; good && i < count; ++i) good = pe_.isCodeVA(pe_.read32(jt.tableVA + 4u * i));
                    if (!good) {
                        std::string ex = " [table " + hex(jt.tableVA) + " count " + std::to_string(count) + (jt.indexTableVA ? " two-level" : "") + (jt.bounded ? "" : " guessed") + "; entries:";
                        for (int i = 0; i < count && i < 6; ++i) ex += " " + hex(pe_.read32(jt.tableVA + 4u * i));
                        unres(ex + "]");
                        err("jump table at " + hex(va) + " has non-code entries");
                        break;
                    }
                    jt.count = (uint32_t)count;
                    f.dataRanges.emplace_back(jt.tableVA, 4u * (uint32_t)count);
                    std::set<uint32_t> uniq;
                    for (int i = 0; i < count; ++i) uniq.insert(pe_.read32(jt.tableVA + 4u * i));
                    jt.targets.assign(uniq.begin(), uniq.end());
                    for (uint32_t t : jt.targets) branchTo(t, va);
                    f.tables.push_back(std::move(jt));
                    break;
                }
                case Flow::Ret: case Flow::Stop: case Flow::Invalid: break;
            }
            if (!cont) break;
            va = next;
        }
    }

    // Build basic blocks from leaders.
    for (uint32_t L : leaders) {
        auto it = f.insns.find(L);
        if (it == f.insns.end()) continue;
        Block b; b.start = L;
        uint32_t cur = L;
        for (;;) {
            const Insn& in = f.insns.at(cur);
            uint32_t next = cur + in.len;
            b.end = next;
            bool term = !(in.flow == Flow::Next || in.flow == Flow::Call || in.flow == Flow::CallInd);
            if (term) {
                b.term = in.flow;
                auto addSucc = [&](uint32_t t) { if (f.insns.count(t)) b.succ.push_back(t); };
                if (in.flow == Flow::Jmp) addSucc(in.target);
                else if (in.flow == Flow::Jcc || in.flow == Flow::Loop) { addSucc(in.target); addSucc(next); }
                else if (in.flow == Flow::JmpInd)
                    for (const auto& jt : f.tables) if (jt.jmpVA == cur) for (uint32_t t : jt.targets) addSucc(t);
                break;
            }
            if (leaders.count(next) || !f.insns.count(next)) {
                b.term = Flow::Next;
                if (f.insns.count(next)) b.succ.push_back(next);
                break;
            }
            cur = next;
        }
        f.blocks.emplace(L, std::move(b));
    }
    return f;
}

// ---------------------------------------------------------------------------------------------

namespace {
// True if [va, va+n) consists only of alignment filler: int3, zero bytes, and the multi-byte nops that
// compilers/assemblers emit (nop, 66 90, 0F 1F /0, lea r,[r+0], mov r,r).
bool isPadding(const PeImage& pe, uint32_t va, uint32_t n) {
    uint32_t off = 0;
    while (off < n) {
        uint8_t b = *pe.ptr(va + off, 1);
        if (b == 0xCC || b == 0x00) { ++off; continue; }
        Insn in;
        if (!decode(pe.ptr(va + off, 1), n - off, va + off, in)) return false;
        bool nop = in.opcode == 0x90 || in.opcode == 0x0F1F ||
                   (in.opcode == 0x8D && in.isMem() && (in.hasSib ? (in.base == in.reg && in.index == 4) : in.rm == in.reg)) ||
                   (in.opcode == 0x8B && in.hasModrm && in.mod == 3 && in.reg == in.rm);
        if (!nop) return false;
        off += in.len;
    }
    return true;
}
} // namespace

namespace {
struct Ctx {
    const PeImage& pe;
    std::set<uint32_t> known;
    std::unordered_set<uint32_t> starts;       // every instruction start in every recovered function
    std::map<uint32_t, std::string> rejected;  // speculative entries we declined, with the reason
    DiscoveryResult res;
    std::vector<uint32_t> queue;

    explicit Ctx(const PeImage& p) : pe(p) { res.cover.assign(p.sizeOfImage(), 0); }

    void mark(const FuncCfg& f) {
        for (const auto& kv : f.insns) {
            starts.insert(kv.first);
            uint32_t r = kv.first - pe.imageBase();
            for (uint32_t i = 0; i < kv.second.len && r + i < res.cover.size(); ++i) res.cover[r + i] = 1;
        }
        for (const auto& d : f.dataRanges) {
            uint32_t r = d.first - pe.imageBase();
            for (uint32_t i = 0; i < d.second && r + i < res.cover.size(); ++i)
                if (!res.cover[r + i]) res.cover[r + i] = 2;
        }
    }
    bool covered(uint32_t va) const { return res.cover[va - pe.imageBase()] != 0; }
    // A code pointer in data (or an immediate) is a real entry point unless it lands in the middle of an instruction or on data.
    // Landing exactly on an instruction boundary of an already-recovered function is fine: that function absorbed the code
    // (e.g. a chain of forward jumps), but the pointer proves it is also entered from outside, so it gets its own function.
    bool entryCandidate(uint32_t va) const { return !known.count(va) && (!covered(va) || starts.count(va)); }

    void add(uint32_t va, const char* why) {
        if (known.insert(va).second) { res.origin[va] = why; queue.push_back(va); }
    }
    void drain() {
        while (!queue.empty()) {
            uint32_t e = queue.back(); queue.pop_back();
            if (res.funcs.count(e)) continue;
            Analyzer an(pe, known);
            FuncCfg f = an.analyze(e);
            mark(f);
            for (uint32_t t : f.callTargets) add(t, "call");
            for (uint32_t t : f.tailTargets) add(t, "tail");
            res.importRefs.insert(f.importRefs.begin(), f.importRefs.end());
            res.funcs.emplace(e, std::move(f));
        }
    }
    // Try a speculative entry; keep it only if it decodes cleanly to its end.
    bool tryCandidate(uint32_t va, const char* why) {
        Analyzer an(pe, known);
        FuncCfg f = an.analyze(va);
        // A pointer that lands on an instruction boundary of already-recovered code is almost certainly real code, so
        // tolerate recovery errors on some of its paths (the lifter turns missing edges into traps). Elsewhere stay strict.
        bool lenient = starts.count(va) != 0;
        if (f.insns.empty() || !f.insns.count(va)) { rejected[va] = "no instruction could be decoded at the address"; return false; }
        if (!f.ok() && !lenient) { rejected[va] = f.errors.front(); return false; }
        known.insert(va);
        res.origin[va] = why;
        mark(f);
        for (uint32_t t : f.callTargets) add(t, "call");
        for (uint32_t t : f.tailTargets) add(t, "tail");
        res.importRefs.insert(f.importRefs.begin(), f.importRefs.end());
        res.funcs.emplace(va, std::move(f));
        drain();
        return true;
    }
};
} // namespace

DiscoveryResult discover(const PeImage& pe, const FuncList& seeds, const DiscoveryOptions& opt) {
    Ctx c(pe);
    for (const auto& kv : seeds.all()) if (pe.isCodeVA(kv.first)) c.add(kv.first, "seed");
    c.drain();

    if (opt.scanDataPtrs) {
        for (int pass = 0; pass < 3; ++pass) {
            bool any = false;
            for (const auto& s : pe.sections()) {
                if (s.isCode()) continue;
                uint32_t span = s.vsize ? s.vsize : s.rawSize;
                for (uint32_t off = 0; off + 4 <= span; off += 4) {
                    uint32_t v = pe.read32(s.va + off);
                    if (!pe.isCodeVA(v) || !c.entryCandidate(v)) continue;
                    if (c.tryCandidate(v, "dataptr")) any = true;
                }
            }
            if (!any) break;
        }
    }
    if (opt.scanDataPtrs) {
        // Code addresses used as immediates: `push offset stub`, `mov r32, offset fn`, `mov [mem], offset fn`.
        // VC6 registers its exception-unwind stubs this way, so they never appear as call targets.
        const std::set<uint32_t> relocs(pe.relocations().begin(), pe.relocations().end());
        for (int pass = 0; pass < 4; ++pass) {
            std::set<uint32_t> cand;
            for (const auto& fk : c.res.funcs)
                for (const auto& ik : fk.second.insns) {
                    const Insn& in = ik.second;
                    bool isOff = in.immSize == 4 && !in.opsize16 &&
                                 (in.opcode == 0x68 || (in.opcode >= 0xB8 && in.opcode <= 0xBF) || (in.opcode == 0xC7 && in.hasModrm && in.reg == 0));
                    uint32_t v = (uint32_t)in.imm;
                    if (isOff && pe.isCodeVA(v) && c.entryCandidate(v)) cand.insert(v);
                    // VC6 without branches: `cond ? fn : 0` = neg/sbb eax,eax / and eax, offset fn;  `cond ? f1 : f2` = ... and eax, f1 - f2 / add eax, offset f2.
                    // In an image with relocations the operand must be a relocated one; without them (the exe) the sbb in front has to be there.
                    auto arith = [](const Insn& i, uint8_t sub, uint32_t eaxForm) {
                        return i.immSize && !i.opsize16 && (i.opcode == eaxForm || ((i.opcode == 0x81 || i.opcode == 0x83) && i.hasModrm && i.mod == 3 && i.reg == sub));
                    };
                    bool isAnd = arith(in, 4, 0x25), isAdd = arith(in, 0, 0x05);
                    if (in.immSize == 4 && !isOff && pe.isCodeVA(v)) {
                        bool ok;
                        if (!pe.relocations().empty()) ok = relocs.count(in.va + in.len - 4) != 0;
                        else {
                            ok = false;
                            auto p = ik.first == fk.second.insns.begin()->first ? fk.second.insns.end() : std::prev(fk.second.insns.find(ik.first));
                            if (isAnd && p != fk.second.insns.end()) ok = p->second.opcode == 0x1B && p->second.hasModrm && p->second.mod == 3 && p->second.reg == p->second.rm;
                            if (isAdd && p != fk.second.insns.end()) ok = arith(p->second, 4, 0x25);
                        }
                        if (ok && c.entryCandidate(v)) cand.insert(v);
                        if (ok && isAdd && ik.first != fk.second.insns.begin()->first) {
                            const Insn& a = std::prev(fk.second.insns.find(ik.first))->second;
                            uint32_t w = v + (uint32_t)a.imm;
                            if (arith(a, 4, 0x25) && pe.isCodeVA(w) && c.entryCandidate(w)) cand.insert(w);
                        }
                    }
                }
            bool any = false;
            for (uint32_t v : cand) if (c.entryCandidate(v) && c.tryCandidate(v, "immptr")) any = true;
            if (!any) break;
        }
    }
    if (opt.scanPrologues) {
        for (const auto& s : pe.sections()) {
            if (!s.isCode()) continue;
            uint32_t span = s.vsize ? s.vsize : s.rawSize;
            for (uint32_t off = 0; off + 3 <= span; ++off) {
                uint32_t va = s.va + off;
                if (c.covered(va) || c.known.count(va)) continue;
                const uint8_t* p = pe.ptr(va, 3);
                if (!p || p[0] != 0x55 || !((p[1] == 0x8B && p[2] == 0xEC) || (p[1] == 0x89 && p[2] == 0xE5))) continue;  // push ebp; mov ebp,esp (MSVC / gcc encodings)
                if (off > 0) {                       // start of a gap or after padding
                    uint8_t pv = *pe.ptr(va - 1, 1);
                    if (!c.covered(va - 1) && pv != 0xCC && pv != 0x90 && pv != 0x00 && pv != 0xC3) continue;   // padding or a preceding ret
                }
                c.tryCandidate(va, "prologue");
            }
        }
    }

    c.res.rejected = c.rejected;

    // Gap report over code sections.
    for (const auto& s : pe.sections()) {
        if (!s.isCode()) continue;
        uint32_t span = s.vsize ? s.vsize : s.rawSize;
        c.res.codeBytes += span;
        uint32_t off = 0;
        while (off < span) {
            uint32_t va = s.va + off, rva = va - pe.imageBase();
            if (c.res.cover[rva]) { (c.res.cover[rva] == 1 ? c.res.insnBytes : c.res.dataBytes)++; ++off; continue; }
            uint32_t start = off;
            while (off < span && !c.res.cover[s.va + off - pe.imageBase()]) ++off;
            c.res.gaps.push_back({s.va + start, off - start, isPadding(pe, s.va + start, off - start)});
        }
    }
    return std::move(c.res);
}

} // namespace recomp
