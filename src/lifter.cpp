#include "lifter.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

namespace fs = std::filesystem;

namespace recomp {
namespace {

enum { K_EFLAGS = 0, K_ADD, K_SUB, K_LOGIC, K_INC, K_DEC, K_SHL, K_SHR, K_SAR, K_ADC, K_SBB };
const char* kKindName[] = {"CC_EFLAGS", "CC_ADD", "CC_SUB", "CC_LOGIC", "CC_INC", "CC_DEC", "CC_SHL", "CC_SHR", "CC_SAR", "CC_ADC", "CC_SBB"};

std::string hx(uint32_t v) { char b[32]; std::snprintf(b, sizeof b, "0x%08xu", v); return b; }
std::string fname(uint32_t va) { char b[32]; std::snprintf(b, sizeof b, "f_%08x", va); return b; }
std::string lname(uint32_t va) { char b[32]; std::snprintf(b, sizeof b, "L_%08x", va); return b; }

struct Op {
    enum Kind { Reg, Mem, Imm } k = Reg;
    int reg = 0, size = 32;
    std::string ea;    // temp holding the effective address (Mem)
    std::string imm;   // literal (Imm)
};

// Which flags does a later instruction still read? Bit 1 = CF, bit 2 = the others.
// Flags normally die at calls and returns, but a few CRT helpers take them in or hand them back ("is it infinite?" returned in ZF):
// FlagBorders, found by going over all functions until nothing changes, says which functions do.
struct FlagBorders { std::map<uint32_t, int> in; std::set<uint32_t> out; };   // in: flags read at entry; out: its callers read flags after the call
static int ccUse(uint32_t cc) { cc &= 15u; return (cc == 2 || cc == 3) ? 1 : (cc == 6 || cc == 7) ? 3 : 2; }
static void flagEffect(const Insn& in, int& use, int& kill) {
    uint32_t op = in.opcode; use = kill = 0;
    auto all = [&]() { use = 3; kill = 0; };          // unknown or partly written: keep everything
    if (in.flow == Flow::Call || in.flow == Flow::CallInd || in.flow == Flow::Ret) { kill = 3; return; }
    if (in.flow == Flow::Jcc) { use = ccUse(op); return; }
    if (in.flow == Flow::Loop) { use = (op == 0xE0 || op == 0xE1) ? 2 : 0; return; }
    if (in.flow != Flow::Next) return;
    if (op < 0x40 && (op & 7) < 6) { uint32_t alu = (op >> 3) & 7; kill = 3; if (alu == 2 || alu == 3) use = 1; return; }
    if (op >= 0x40 && op <= 0x4F) { kill = 2; return; }
    if (op >= 0x50 && op <= 0x61) return;
    if (op >= 0x90 && op <= 0x97) return;
    if (op >= 0xB0 && op <= 0xBF) return;
    if (op >= 0xD8 && op <= 0xDF) {
        if ((op == 0xDB || op == 0xDF) && in.mod == 3 && (in.reg == 5 || in.reg == 6)) { kill = 3; return; }   // fcomi
        if ((op == 0xDA || op == 0xDB) && in.mod == 3 && in.reg <= 3) use = 3;                                   // fcmov
        return;
    }
    switch (op) {
    case 0x68: case 0x6A: case 0x86: case 0x87: case 0x88: case 0x89: case 0x8A: case 0x8B: case 0x8D: case 0x8F: case 0x9B: case 0xD7:
    case 0x98: case 0x99: case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5: case 0xAA: case 0xAB: case 0xAC: case 0xAD:
    case 0xC6: case 0xC7: case 0xC9: case 0xFC: case 0xFD: return;
    case 0x69: case 0x6B: case 0x84: case 0x85: case 0xA8: case 0xA9: case 0x0FAF: case 0x0FBC: case 0x0FBD: kill = 3; return;
    case 0x80: case 0x81: case 0x82: case 0x83: kill = 3; if (in.reg == 2 || in.reg == 3) use = 1; return;
    case 0xC0: case 0xC1: if (in.reg <= 3) { all(); return; } if ((uint32_t)in.imm & 31u) kill = 3; return;
    case 0xD0: case 0xD1: if (in.reg <= 3) { all(); return; } kill = 3; return;
    case 0xF6: case 0xF7: if (in.reg == 2 || in.reg >= 6) return; kill = 3; return;                             // not, div: untouched
    case 0xFE: case 0xFF: if (in.reg <= 1) kill = 2; return;
    default: break;
    }
    if (op >= 0x0F90 && op <= 0x0F9F) { use = ccUse(op); return; }
    if (op >= 0x0F40 && op <= 0x0F4F) { use = ccUse(op); return; }
    if (op >= 0x0FC8 && op <= 0x0FCF) return;
    if (op == 0x0F1F || op == 0x0FB6 || op == 0x0FB7 || op == 0x0FBE || op == 0x0FBF) return;
    all();
}

// after[va] = flags still wanted after the instruction at va; returns the flags wanted at the function's entry
int flagLiveness(const FuncCfg& f, const FlagBorders& fb, std::map<uint32_t, int>& after) {
    std::map<uint32_t, int> liveIn;
    const bool out = fb.out.count(f.entry) != 0;
    auto entryOf = [&](uint32_t t) { if (out) return 3; auto k = fb.in.find(t); return k == fb.in.end() ? 3 : k->second; };   // jump into another function
    for (bool changed = true; changed;) {
        changed = false;
        for (auto it = f.blocks.rbegin(); it != f.blocks.rend(); ++it) {
            const Block& b = it->second;
            std::vector<const Insn*> v;
            for (auto k = f.insns.find(b.start); k != f.insns.end() && k->first < b.end; ++k) v.push_back(&k->second);
            int l = 0;
            for (uint32_t s : b.succ) l |= liveIn[s];
            if (!v.empty()) {
                const Insn& e = *v.back();
                if ((e.flow == Flow::Jcc || e.flow == Flow::Jmp || e.flow == Flow::Loop) && !f.blocks.count(e.target)) l |= entryOf(e.target);
                if (e.flow == Flow::JmpInd && out) l = 3;
                bool falls = e.flow == Flow::Next || e.flow == Flow::Call || e.flow == Flow::CallInd || e.flow == Flow::Jcc || e.flow == Flow::Loop;
                if (falls) l |= f.blocks.count(b.end) ? liveIn[b.end] : entryOf(b.end);
                for (const auto& j : f.tables) if (j.jmpVA == e.va) { for (uint32_t t : j.targets) l |= f.blocks.count(t) ? liveIn[t] : entryOf(t); }
            }
            for (auto k = v.rbegin(); k != v.rend(); ++k) {
                const Insn& in = **k;
                int use, kill; flagEffect(in, use, kill);
                if (in.flow == Flow::Ret) { l = out ? 3 : 0; use = 0; kill = 0; }
                after[in.va] = l;
                if (in.flow == Flow::Call && l) { use = 3; kill = 0; }                   // the callee hands flags back (or leaves ours alone)
                else if (in.flow == Flow::Call) { auto e = fb.in.find(in.target); if (e != fb.in.end()) use = e->second; }
                l = (l & ~kill) | use;
            }
            if (liveIn[b.start] != l) { liveIn[b.start] = l; changed = true; }
        }
    }
    return liveIn[f.entry];
}
FlagBorders flagBorders(const DiscoveryResult& dr) {
    FlagBorders fb;
    for (const auto& kv : dr.funcs) fb.in[kv.first] = 0;
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto& kv : dr.funcs) {
            const FuncCfg& f = kv.second; std::map<uint32_t, int> after;
            int in = flagLiveness(f, fb, after);
            if ((fb.in[kv.first] | in) != fb.in[kv.first]) { fb.in[kv.first] |= in; changed = true; }
            auto handsBack = [&](uint32_t t) { if (dr.funcs.count(t) && fb.out.insert(t).second) changed = true; };
            for (const auto& i : f.insns) if (i.second.flow == Flow::Call && after[i.first]) handsBack(i.second.target);
            if (fb.out.count(kv.first)) {
                for (uint32_t t : f.tailTargets) handsBack(t);
                for (const auto& b : f.blocks) if (!f.blocks.count(b.second.end) && b.second.term != Flow::Ret) handsBack(b.second.end);
            }
        }
    }
    return fb;
}

class FuncLifter {
public:
    FuncLifter(const PeImage& pe, const DiscoveryResult& dr, const FuncCfg& f, const FlagBorders& fb, LiftStats& st, bool comments)
        : pe_(pe), dr_(dr), f_(f), bord_(fb), st_(st), comments_(comments) {}

    std::string run() {
        if (flagLiveness(f_, bord_, after_)) ++st_.flagsAtEntry;
        if (bord_.out.count(f_.entry)) ++st_.flagsReturned;
        out_ += "void " + fname(f_.entry) + "(CPU* restrict cpu)\n{\n";
        bool fpu = false;
        for (const auto& kv : f_.insns) if (kv.second.opcode >= 0xD8 && kv.second.opcode <= 0xDF) fpu = true;
        if (fpu) out_ += "    double x0, x1, x2, x3, x4, x5, x6, x7; uint32_t xt;\n";
        if (!f_.blocks.empty() && f_.blocks.begin()->first != f_.entry) out_ += "    goto " + lname(f_.entry) + ";\n";
        if (f_.blocks.empty()) out_ += "    rt_fell_off(cpu, " + hx(f_.entry) + ");\n";
        for (auto it = f_.blocks.begin(); it != f_.blocks.end(); ++it) {
            auto nx = std::next(it);
            emitBlock(it->second, nx == f_.blocks.end() ? nullptr : &nx->second);
        }
        out_ += "}\n";
        if (unsupportedHere_) ++st_.funcsWithUnsupported;
        return out_;
    }

private:
    const PeImage& pe_;
    const DiscoveryResult& dr_;
    const FuncCfg& f_;
    const FlagBorders& bord_;
    LiftStats& st_;
    bool comments_;
    std::string out_;
    int tmp_ = 0;
    bool unsupportedHere_ = false;
    uint32_t site_ = 0;                                  // guest address of the instruction being lifted

    // symbolic flag state of the current block (sym_=false: flags live in cpu->cc_*)
    bool sym_ = false;
    int fk_ = 0, fsz_ = 32;
    std::string fa_, fb_, fr_, fcf_;

    // ---------------- which flags are still read later ----------------
    std::map<uint32_t, int> after_;
    int live_ = 3;                                       // after_ of the instruction being lifted

    // ---------------- x87 registers as C variables inside a block ----------------
    // xt = cpu->top at block start; xP = the register at (xt + P) & 7; xd_ = how far the top has moved. Written back at the end of the block and
    // before anything that looks at cpu->fp; popped registers are not written back.
    bool xtop_ = false, xhave_[8] = {}, xdirty_[8] = {}; int xd_ = 0;
    static std::string xn(int p) { return "x" + std::to_string(p); }
    static std::string xslot(int p) { return "cpu->fp[(xt + " + std::to_string(p) + "u) & 7u]"; }
    void xneed() { if (!xtop_) { L("xt = cpu->top;"); xtop_ = true; } }
    std::string st(int k) {                               // value of ST(k), loaded if needed
        xneed(); int p = (xd_ + k) & 7;
        if (!xhave_[p]) { L(xn(p) + " = " + xslot(p) + ";"); xhave_[p] = true; }
        return xn(p);
    }
    void setst(int k, const std::string& v) { xneed(); int p = (xd_ + k) & 7; L(xn(p) + " = " + v + ";"); xhave_[p] = xdirty_[p] = true; }
    void fpush(const std::string& v) { xneed(); xd_ = (xd_ + 7) & 7; setst(0, v); }
    void fpop() { xneed(); xhave_[xd_] = xdirty_[xd_] = false; xd_ = (xd_ + 1) & 7; }
    void xflush() {
        if (!xtop_) return;
        for (int p = 0; p < 8; ++p) { if (xdirty_[p]) L(xslot(p) + " = " + xn(p) + ";"); xdirty_[p] = xhave_[p] = false; }
        if (xd_) L("cpu->top = (xt + " + std::to_string(xd_) + "u) & 7u;");
        xd_ = 0; xtop_ = false;
    }
    std::string fnstsw() { if (!xtop_) return "rt_fnstsw(cpu)"; return "rt_fnstsw_t(cpu, (xt + " + std::to_string(xd_) + "u) & 7u)"; }

    // ---------------- emit helpers ----------------
    void L(const std::string& s) { out_ += "    " + s + "\n"; }
    std::string T() { return "t" + std::to_string(tmp_++); }
    static std::string mask(int sz) { return sz == 32 ? "0xffffffffu" : sz == 16 ? "0xffffu" : "0xffu"; }
    static std::string immLit(int32_t v, int sz) {
        uint32_t u = (uint32_t)v;
        if (sz == 16) u &= 0xffffu; else if (sz == 8) u &= 0xffu;
        return hx(u);
    }
    std::string newTemp(const std::string& expr) { std::string t = T(); L("uint32_t " + t + " = " + expr + ";"); return t; }
    std::string newDTemp(const std::string& expr) { std::string t = T(); L("double " + t + " = " + expr + ";"); return t; }   // x87 values are doubles

    // ---------------- flags ----------------
    void setFlags(int kind, int sz, const std::string& a, const std::string& b, const std::string& r, const std::string& cf = "0") {
        sym_ = true; fk_ = kind; fsz_ = sz; fa_ = a; fb_ = b; fr_ = r; fcf_ = cf;
    }
    std::string cond(int cc) {
        if (sym_)
            return std::string("CC_COND(") + kKindName[fk_] + "," + std::to_string(fsz_) + "," + fa_ + "," + fb_ + "," + fr_ + "," + fcf_ + "," + std::to_string(cc) + ")";
        return "CPU_COND(cpu," + std::to_string(cc) + ")";
    }
    std::string cfExpr() {
        if (sym_)
            return std::string("CC_CF(") + kKindName[fk_] + "," + std::to_string(fsz_) + "," + fa_ + "," + fb_ + "," + fr_ + "," + fcf_ + ")";
        return "CPU_CF(cpu)";
    }
    // flags only a later instruction could want: nothing to store when none of them reads them
    void spillLive() { if (!live_) sym_ = false; spill(); }
    void spill() {
        if (!sym_) return;
        L(std::string("cpu->cc_kind = ") + kKindName[fk_] + "; cpu->cc_sz = " + std::to_string(fsz_) + "; cpu->cc_a = " + fa_ +
          "; cpu->cc_b = " + fb_ + "; cpu->cc_res = " + fr_ + "; cpu->cc_cf = " + fcf_ + ";");
        sym_ = false;
    }

    // ---------------- operands ----------------
    static std::string regRead(int r, int sz) {
        std::string n = std::to_string(r);
        if (sz == 32) return "cpu->r[" + n + "]";
        if (sz == 16) return "((uint16_t)cpu->r[" + n + "])";
        if (r < 4) return "((uint8_t)cpu->r[" + n + "])";
        return "((uint8_t)(cpu->r[" + std::to_string(r - 4) + "] >> 8))";
    }
    void regWrite(int r, int sz, const std::string& v) {
        std::string n = std::to_string(r);
        if (sz == 32) L("cpu->r[" + n + "] = " + v + ";");
        else if (sz == 16) L("cpu->r[" + n + "] = (cpu->r[" + n + "] & 0xffff0000u) | (uint16_t)(" + v + ");");
        else if (r < 4) L("cpu->r[" + n + "] = (cpu->r[" + n + "] & 0xffffff00u) | (uint8_t)(" + v + ");");
        else { std::string q = std::to_string(r - 4); L("cpu->r[" + q + "] = (cpu->r[" + q + "] & 0xffff00ffu) | ((uint32_t)(uint8_t)(" + v + ") << 8);"); }
    }
    std::string eaExpr(const Insn& in) {
        std::string seg = in.seg == 0x64 ? "cpu->fs_base + " : "";
        if (in.mod == 0 && in.rm == 5) return "(uint32_t)(" + seg + hx((uint32_t)in.disp) + ")";
        int base = -1, idx = -1;
        if (!in.hasSib) base = in.rm;
        else { if (!(in.mod == 0 && in.base == 5)) base = in.base; if (in.index != 4) idx = in.index; }
        std::string e;
        if (base >= 0) e = "cpu->r[" + std::to_string(base) + "]";
        if (idx >= 0) e += (e.empty() ? "" : " + ") + std::string("(cpu->r[") + std::to_string(idx) + "] << " + std::to_string(in.scale) + ")";
        if (in.disp != 0 || e.empty()) e += (e.empty() ? "" : " + ") + hx((uint32_t)in.disp);
        return "(uint32_t)(" + seg + e + ")";
    }
    Op rmOp(const Insn& in, int sz) {
        Op o; o.size = sz;
        if (in.mod == 3) { o.k = Op::Reg; o.reg = in.rm; }
        else { o.k = Op::Mem; o.ea = newTemp(eaExpr(in)); }
        return o;
    }
    static Op regOp(int r, int sz) { Op o; o.k = Op::Reg; o.reg = r; o.size = sz; return o; }
    static Op immOp(int32_t v, int sz) { Op o; o.k = Op::Imm; o.size = sz; o.imm = immLit(v, sz); return o; }
    std::string rd(const Op& o) {
        if (o.k == Op::Imm) return o.imm;
        if (o.k == Op::Reg) return regRead(o.reg, o.size);
        return std::string(o.size == 32 ? "LD32(" : o.size == 16 ? "LD16(" : "LD8(") + o.ea + ")";
    }
    void wr(const Op& o, const std::string& v) {
        if (o.k == Op::Reg) regWrite(o.reg, o.size, v);
        else if (o.k == Op::Mem) L(std::string(o.size == 32 ? "ST32(" : o.size == 16 ? "ST16(" : "ST8(") + o.ea + ", " + v + ");");
    }

    // ---------------- stack ----------------
    void push(const std::string& v) { std::string t = newTemp(v); L("cpu->r[4] -= 4; ST32(cpu->r[4], " + t + ");"); }
    std::string pop() { std::string t = newTemp("LD32(cpu->r[4])"); L("cpu->r[4] += 4;"); return t; }

    // ---------------- control-flow targets ----------------
    std::string callStmt(uint32_t t) { return dr_.funcs.count(t) ? fname(t) + "(cpu);" : "rt_call_from(cpu, " + hx(t) + ", " + hx(site_) + ");"; }
    std::string jumpTo(uint32_t t) { return f_.blocks.count(t) ? "goto " + lname(t) + ";" : "{ " + callStmt(t) + " return; }"; }

    // ---------------- unsupported ----------------
    void unsupported(const Insn& in) {
        char key[64];
        uint32_t op = in.opcode;
        if (op >= 0xD8 && op <= 0xDF) std::snprintf(key, sizeof key, "x87 %02x /%u%s", op, in.reg, in.mod == 3 ? " (reg)" : " (mem)");
        else if (op > 0xFF) std::snprintf(key, sizeof key, "0f %02x", op & 0xFF);
        else if (op == 0xF6 || op == 0xF7 || op == 0xFE || op == 0xFF || op == 0xC0 || op == 0xC1 || (op >= 0xD0 && op <= 0xD3) || (op >= 0x80 && op <= 0x83))
            std::snprintf(key, sizeof key, "%02x /%u", op, in.reg);
        else std::snprintf(key, sizeof key, "%02x", op);
        ++st_.unsupported[key];
        ++st_.unsupportedInsns;
        unsupportedHere_ = true;
        L("RT_UNSUPPORTED(cpu, " + hx(in.va) + ");");
    }

    // ---------------- ALU ----------------
    void doAlu(int alu, const Op& d, const std::string& srcv, int sz) {
        std::string m = mask(sz), a = newTemp(rd(d)), b = newTemp(srcv), r = T();
        switch (alu) {
        case 0: L("uint32_t " + r + " = (" + a + " + " + b + ") & " + m + ";"); wr(d, r); setFlags(K_ADD, sz, a, b, r); break;
        case 1: L("uint32_t " + r + " = " + a + " | " + b + ";"); wr(d, r); setFlags(K_LOGIC, sz, "0", "0", r); break;
        case 2: { std::string c = newTemp(cfExpr());
                  L("uint32_t " + r + " = (" + a + " + " + b + " + " + c + ") & " + m + ";");
                  std::string co = newTemp("(" + c + " ? " + r + " <= " + a + " : " + r + " < " + a + ")");
                  wr(d, r); setFlags(K_ADC, sz, a, b, r, co); break; }
        case 3: { std::string c = newTemp(cfExpr());
                  L("uint32_t " + r + " = (" + a + " - " + b + " - " + c + ") & " + m + ";");
                  std::string co = newTemp("(" + c + " ? " + a + " <= " + b + " : " + a + " < " + b + ")");
                  wr(d, r); setFlags(K_SBB, sz, a, b, r, co); break; }
        case 4: L("uint32_t " + r + " = " + a + " & " + b + ";"); wr(d, r); setFlags(K_LOGIC, sz, "0", "0", r); break;
        case 5: L("uint32_t " + r + " = (" + a + " - " + b + ") & " + m + ";"); wr(d, r); setFlags(K_SUB, sz, a, b, r); break;
        case 6: L("uint32_t " + r + " = " + a + " ^ " + b + ";"); wr(d, r); setFlags(K_LOGIC, sz, "0", "0", r); break;
        default: L("uint32_t " + r + " = (" + a + " - " + b + ") & " + m + ";"); setFlags(K_SUB, sz, a, b, r); break;   // cmp
        }
    }
    void doTest(const std::string& av, const std::string& bv, int sz) {
        std::string a = newTemp(av), b = newTemp(bv), r = newTemp("(" + a + " & " + b + ") & " + mask(sz));
        setFlags(K_LOGIC, sz, "0", "0", r);
    }
    void incdec(const Op& d, int sz, bool dec) {
        std::string cfo = (live_ & 1) ? newTemp(cfExpr()) : std::string("0"), a = newTemp(rd(d));
        std::string r = newTemp("(" + a + (dec ? " - 1" : " + 1") + ") & " + mask(sz));
        wr(d, r);
        setFlags(dec ? K_DEC : K_INC, sz, a, "1", r, cfo);
    }
    void neg(const Op& d, int sz) {
        std::string b = newTemp(rd(d)), r = newTemp("(0u - " + b + ") & " + mask(sz));
        wr(d, r);
        setFlags(K_SUB, sz, "0", b, r);
    }

    // ---------------- shifts ----------------
    void shiftOp(const Insn& in, int sz, int mode /*0 imm,1 one,2 cl*/) {
        Op d = rmOp(in, sz);
        int reg = in.reg;
        const char* nm = (reg == 0) ? "rol" : (reg == 1) ? "ror" : (reg == 2) ? "rcl" : (reg == 3) ? "rcr" : (reg == 5) ? "shr" : (reg == 7) ? "sar" : "shl";
        int kind = (reg == 5) ? K_SHR : (reg == 7) ? K_SAR : K_SHL;
        bool rot = reg <= 3;
        if (mode != 2) {
            uint32_t c = (mode == 1) ? 1u : ((uint32_t)in.imm & 31u);
            if (c == 0) return;
            if (!rot) {
                std::string a = newTemp(rd(d)), cs = std::to_string(c), n = std::to_string(sz);
                std::string r = newTemp(std::string("rt_") + nm + "_res(" + a + "," + cs + "," + n + ")");
                std::string cf = newTemp(std::string("rt_") + nm + "_cf(" + a + "," + cs + "," + n + ")");
                wr(d, r);
                setFlags(kind, sz, a, "0", r, cf);
                return;
            }
            spill();
            std::string r = newTemp(std::string("rt_") + nm + "(cpu, " + rd(d) + ", " + std::to_string(c) + ", " + std::to_string(sz) + ")");
            wr(d, r);
            sym_ = false;
            return;
        }
        spill();
        std::string cnt = newTemp("cpu->r[1] & 31u");
        std::string r = newTemp(std::string("rt_") + nm + "(cpu, " + rd(d) + ", " + cnt + ", " + std::to_string(sz) + ")");
        L("if (" + cnt + ") {");
        wr(d, r);
        L("}");
        sym_ = false;
    }

    // ---------------- string ops ----------------
    void stringOp(const Insn& in, const char* name, int sz, bool flagsOut) {
        uint32_t rep = in.rep ? 1u : in.repne ? 2u : 0u;
        std::string s = std::string("rt_") + name + "(cpu, " + std::to_string(sz) + ", " + std::to_string(rep) + ");";
        if (flagsOut) { spill(); L(s); sym_ = false; }
        else L(s);
    }


    std::string eflagsExpr() {
        if (sym_) return std::string("cc_eflags_v(") + kKindName[fk_] + "," + std::to_string(fsz_) + "," + fa_ + "," + fb_ + "," + fr_ + "," + fcf_ + ")";
        return "CPU_EFLAGS(cpu)";
    }

    // bt / bts / btr / btc  (kind 0..3), register or imm8 bit offset, 32-bit operands
    void bitOp(const Insn& in, int kind, bool imm) {
        if (in.opsize16) { unsupported(in); return; }
        spill();
        std::string bo = imm ? hx((uint32_t)in.imm & 0xffu) : newTemp(rd(regOp(in.reg, 32)));
        Op d;
        if (in.mod == 3) d = regOp(in.rm, 32);
        else {
            std::string ea = newTemp(eaExpr(in));
            if (!imm) ea = newTemp(ea + " + (uint32_t)(((int32_t)" + bo + " >> 5) * 4)");   // bit-string addressing
            d.k = Op::Mem; d.size = 32; d.ea = ea;
        }
        std::string v = newTemp(rd(d)), bit = newTemp("(" + bo + ") & 31u"), cf = newTemp("(" + v + " >> " + bit + ") & 1u");
        if (kind == 1) wr(d, "(" + v + " | (1u << " + bit + "))");
        else if (kind == 2) wr(d, "(" + v + " & ~(1u << " + bit + "))");
        else if (kind == 3) wr(d, "(" + v + " ^ (1u << " + bit + "))");
        L("rt_set_cf(cpu, " + cf + ");");
        sym_ = false;
    }

    // ---------------- x87 ----------------
    // D8 semantics: 0 add, 1 mul, 4 d-s, 5 s-d, 6 d/s, 7 s/d
    static std::string arith(int k, const std::string& d, const std::string& s) {
        switch (k) { case 0: return d + " + " + s; case 1: return d + " * " + s; case 4: return d + " - " + s;
                     case 5: return s + " - " + d; case 6: return d + " / " + s; default: return s + " / " + d; }
    }
    void x87(const Insn& in) {
        uint32_t op = in.opcode; int r = in.reg, i = in.rm; bool reg = in.mod == 3;
        std::string ea;
        if (!reg) ea = newTemp(eaExpr(in));
        auto bad = [&]() { unsupported(in); };
        auto lowArith = [&](const std::string& src) {            // ST(0) = ST(0) op src  (D8 / DC mem / DA mem / DE mem)
            if (r == 2 || r == 3) { L("rt_fcom(cpu, " + st(0) + ", " + src + ");"); if (r == 3) fpop(); return; }
            setst(0, "rt_fround(cpu, " + arith(r, st(0), "(" + src + ")") + ")");
        };
        switch (op) {
        case 0xD8: lowArith(reg ? st(i) : "rt_ldf(" + ea + ")"); return;
        case 0xDC:
            if (!reg) { lowArith("rt_ldd(" + ea + ")"); return; }
            if (r == 2 || r == 3) { bad(); return; }
            { static const int map[8] = {0, 1, 0, 0, 5, 4, 7, 6};
              std::string a = st(i), b = st(0); setst(i, "rt_fround(cpu, " + arith(map[r], a, b) + ")"); }
            return;
        case 0xDA:
            if (!reg) { lowArith("(double)(int32_t)LD32(" + ea + ")"); return; }
            if (r <= 3) { static const int cc[4] = {2, 4, 6, 10}; std::string a = st(0), b = st(i); setst(0, cond(cc[r]) + " ? " + b + " : " + a); return; }
            if (r == 5 && i == 1) { { std::string a = st(0), b = st(1); L("rt_fcom(cpu, " + a + ", " + b + ");"); } fpop(); fpop(); return; }   // fucompp
            bad(); return;
        case 0xDE:
            if (!reg) { lowArith("(double)(int16_t)LD16(" + ea + ")"); return; }
            if (r == 3 && i == 1) { { std::string a = st(0), b = st(1); L("rt_fcom(cpu, " + a + ", " + b + ");"); } fpop(); fpop(); return; }     // fcompp
            if (r == 2 || r == 3) { bad(); return; }
            { static const int map[8] = {0, 1, 0, 0, 5, 4, 7, 6};
              std::string a = st(i), b = st(0); setst(i, "rt_fround(cpu, " + arith(map[r], a, b) + ")"); fpop(); }
            return;
        case 0xD9:
            if (!reg) {
                switch (r) {
                case 0: fpush("rt_ldf(" + ea + ")"); return;
                case 2: L("rt_stf(" + ea + ", " + st(0) + ");"); return;
                case 3: L("rt_stf(" + ea + ", " + st(0) + ");"); fpop(); return;
                case 4: xflush(); L("rt_fldenv(cpu, " + ea + ");"); return;
                case 5: L("rt_fldcw(cpu, LD16(" + ea + "));"); return;
                case 6: xflush(); L("rt_fnstenv(cpu, " + ea + ");"); return;
                case 7: L("ST16(" + ea + ", cpu->fcw);"); return;
                default: bad(); return;
                }
            }
            switch (r) {
            case 0: { std::string v = st(i); fpush(v); return; }
            case 1: { std::string a = newDTemp(st(0)), b = newDTemp(st(i)); setst(0, b); setst(i, a); return; }
            case 2: if (i == 0) return; bad(); return;                                    // fnop
            case 4: switch (i) { case 0: setst(0, "-" + st(0)); return; case 1: setst(0, "fabs(" + st(0) + ")"); return;
                                 case 4: L("rt_fcom(cpu, " + st(0) + ", 0.0);"); return; case 5: L("rt_fxam(cpu, " + st(0) + ");"); return;
                                 default: bad(); return; }
            case 5: { static const char* c[8] = {"1.0", "3.3219280948873623", "1.4426950408889634", "3.14159265358979323846", "0.30102999566398120", "0.6931471805599453", "0.0", nullptr};
                      if (!c[i]) { bad(); return; } fpush(c[i]); return; }
            case 6: { static const char* f[8] = {"rt_f2xm1(cpu);", "rt_fyl2x(cpu);", "rt_fptan(cpu);", "rt_fpatan(cpu);", "rt_fxtract(cpu);", "rt_fprem1(cpu);",
                                                 "cpu->top = (cpu->top - 1u) & 7u;", "cpu->top = (cpu->top + 1u) & 7u;"}; xflush(); L(f[i]); return; }
            default: { if (i == 2) { setst(0, "rt_fround(cpu, sqrt(" + st(0) + "))"); return; }
                       static const char* f[8] = {"rt_fprem(cpu);", "rt_fyl2xp1(cpu);", nullptr, "rt_fsincos(cpu);", "rt_frndint(cpu);", "rt_fscale(cpu);",
                                                  "rt_fsin(cpu);", "rt_fcos(cpu);"}; xflush(); L(f[i]); return; }
            }
        case 0xDB:
            if (!reg) {
                switch (r) {
                case 0: fpush("(double)(int32_t)LD32(" + ea + ")"); return;
                case 2: L("ST32(" + ea + ", rt_fist32(cpu, " + st(0) + "));"); return;
                case 3: L("ST32(" + ea + ", rt_fist32(cpu, " + st(0) + "));"); fpop(); return;
                case 5: fpush("rt_ldt(" + ea + ")"); return;
                case 7: L("rt_stt(" + ea + ", " + st(0) + ");"); fpop(); return;
                default: bad(); return;
                }
            }
            if (r <= 3) { static const int cc[4] = {3, 5, 7, 11}; std::string a = st(0), b = st(i); setst(0, cond(cc[r]) + " ? " + b + " : " + a); return; }
            if (r == 4 && i == 2) return;                                                       // fnclex
            if (r == 4 && i == 3) { xflush(); L("rt_fninit(cpu);"); return; }
            if (r == 5 || r == 6) { { std::string a = st(0), b = st(i); L("rt_fcomi(cpu, " + a + ", " + b + ");"); } sym_ = false; return; }
            bad(); return;
        case 0xDD:
            if (!reg) {
                switch (r) {
                case 0: fpush("rt_ldd(" + ea + ")"); return;
                case 2: L("rt_std(" + ea + ", " + st(0) + ");"); return;
                case 3: L("rt_std(" + ea + ", " + st(0) + ");"); fpop(); return;
                case 4: xflush(); L("rt_frstor(cpu, " + ea + ");"); return;
                case 6: xflush(); L("rt_fnsave(cpu, " + ea + ");"); return;
                case 7: L("ST16(" + ea + ", " + fnstsw() + ");"); return;
                default: bad(); return;
                }
            }
            switch (r) {
            case 0: return;                                                                      // ffree
            case 2: setst(i, st(0)); return;
            case 3: setst(i, st(0)); fpop(); return;
            case 4: { std::string a = st(0), b = st(i); L("rt_fcom(cpu, " + a + ", " + b + ");"); } return;
            case 5: { std::string a = st(0), b = st(i); L("rt_fcom(cpu, " + a + ", " + b + ");"); } fpop(); return;
            default: bad(); return;
            }
        case 0xDF:
            if (!reg) {
                switch (r) {
                case 0: fpush("(double)(int16_t)LD16(" + ea + ")"); return;
                case 2: L("ST16(" + ea + ", rt_fist16(cpu, " + st(0) + "));"); return;
                case 3: L("ST16(" + ea + ", rt_fist16(cpu, " + st(0) + "));"); fpop(); return;
                case 5: fpush("(double)(int64_t)(((uint64_t)LD32(" + ea + " + 4u) << 32) | LD32(" + ea + "))"); return;
                case 7: L("{ uint64_t q = rt_fist64(cpu, " + st(0) + "); ST32(" + ea + ", (uint32_t)q); ST32(" + ea + " + 4u, (uint32_t)(q >> 32)); }"); fpop(); return;
                default: bad(); return;
                }
            }
            if (r == 4 && i == 0) { regWrite(0, 16, fnstsw()); return; }                // fnstsw ax
            if (r == 5 || r == 6) { { std::string a = st(0), b = st(i); L("rt_fcomi(cpu, " + a + ", " + b + ");"); } fpop(); sym_ = false; return; }
            bad(); return;
        }
    }

    // ---------------- main per-instruction lift ----------------
    void liftInsn(const Insn& in) {
        uint32_t op = in.opcode, next = in.va + in.len;
        int osz = in.opsize16 ? 16 : 32;
        site_ = in.va; live_ = after_.count(in.va) ? after_[in.va] : 3;
        if (in.flow != Flow::Next) xflush();
        if (comments_) L("/* " + hx(in.va) + " */");

        if (op < 0x40 && (op & 7) < 6) {                       // 00-3F ALU forms
            int alu = (int)((op >> 3) & 7), form = (int)(op & 7);
            int sz = (form & 1) ? osz : 8;
            if (form == 4 || form == 5) doAlu(alu, regOp(0, sz), immLit(in.imm, sz), sz);
            else if (form < 2) { Op d = rmOp(in, sz); doAlu(alu, d, rd(regOp(in.reg, sz)), sz); }
            else { Op s = rmOp(in, sz); std::string sv = rd(s); doAlu(alu, regOp(in.reg, sz), sv, sz); }
            return;
        }
        if (op >= 0x40 && op <= 0x4F) { incdec(regOp((int)(op & 7), osz), osz, op >= 0x48); return; }
        if (op >= 0x50 && op <= 0x57) { if (in.opsize16) { unsupported(in); return; } push(regRead((int)(op & 7), 32)); return; }
        if (op >= 0x58 && op <= 0x5F) { if (in.opsize16) { unsupported(in); return; } std::string v = pop(); regWrite((int)(op & 7), 32, v); return; }
        if (op >= 0x70 && op <= 0x7F) { branchCC(in, (int)(op & 0xF)); return; }
        if (op >= 0x91 && op <= 0x97) {
            std::string a = newTemp(regRead(0, osz)), b = newTemp(regRead((int)(op & 7), osz));
            regWrite(0, osz, b); regWrite((int)(op & 7), osz, a); return;
        }
        if (op >= 0xB0 && op <= 0xB7) { regWrite((int)(op & 7), 8, immLit(in.imm, 8)); return; }
        if (op >= 0xB8 && op <= 0xBF) { regWrite((int)(op & 7), osz, immLit(in.imm, osz)); return; }
        if (op >= 0xD8 && op <= 0xDF) { x87(in); return; }

        switch (op) {
        case 0x68: push(immLit(in.imm, 32)); return;
        case 0x6A: push(immLit(in.imm, 32)); return;
        case 0x69: case 0x6B: {
            Op s = rmOp(in, osz);
            std::string a = newTemp(rd(s)), b = immLit(in.imm, osz);
            imul2(in.reg, osz, a, b); return; }
        case 0x80: case 0x81: case 0x82: case 0x83: {
            int sz = (op == 0x80 || op == 0x82) ? 8 : osz;
            Op d = rmOp(in, sz);
            doAlu(in.reg, d, immLit(in.imm, sz), sz); return; }
        case 0x84: case 0x85: { int sz = op == 0x84 ? 8 : osz; Op d = rmOp(in, sz); doTest(rd(d), rd(regOp(in.reg, sz)), sz); return; }
        case 0x86: case 0x87: {
            int sz = op == 0x86 ? 8 : osz; Op d = rmOp(in, sz); Op r = regOp(in.reg, sz);
            std::string a = newTemp(rd(d)), b = newTemp(rd(r)); wr(d, b); wr(r, a); return; }
        case 0x88: case 0x89: { int sz = op == 0x88 ? 8 : osz; Op d = rmOp(in, sz); wr(d, rd(regOp(in.reg, sz))); return; }
        case 0x8A: case 0x8B: { int sz = op == 0x8A ? 8 : osz; Op s = rmOp(in, sz); wr(regOp(in.reg, sz), rd(s)); return; }
        case 0x8D: { if (in.mod == 3) { unsupported(in); return; } regWrite(in.reg, osz, eaExpr(in)); return; }
        case 0x8F: { std::string v = pop(); Op d = rmOp(in, 32); wr(d, v); return; }
        case 0x90: return;
        case 0x9B: return;                                                  // fwait
        case 0x9E: spill(); L("rt_sahf(cpu);"); sym_ = false; return;
        case 0x9F: regWrite(4, 8, "((" + eflagsExpr() + " & 0xd5u) | 2u)"); return;
        case 0xD7: regWrite(0, 8, "LD8(cpu->r[3] + (uint8_t)cpu->r[0])"); return;
        case 0x98: if (osz == 32) L("cpu->r[0] = (uint32_t)(int32_t)(int16_t)cpu->r[0];"); else regWrite(0, 16, "(uint32_t)(int32_t)(int8_t)cpu->r[0]"); return;
        case 0x99: if (osz == 32) L("cpu->r[2] = (uint32_t)((int32_t)cpu->r[0] >> 31);"); else regWrite(2, 16, "(uint32_t)((int32_t)(int16_t)cpu->r[0] >> 15)"); return;
        case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
            int sz = (op & 1) ? osz : 8;
            std::string ea = (in.seg == 0x64 ? "cpu->fs_base + " : "") + hx((uint32_t)in.imm);
            Op m; m.k = Op::Mem; m.size = sz; m.ea = newTemp("(uint32_t)(" + ea + ")");
            if (op < 0xA2) wr(regOp(0, sz), rd(m)); else wr(m, rd(regOp(0, sz)));
            return; }
        case 0xA4: stringOp(in, "movs", 8, false); return;
        case 0xA5: stringOp(in, "movs", osz, false); return;
        case 0xA6: stringOp(in, "cmps", 8, true); return;
        case 0xA7: stringOp(in, "cmps", osz, true); return;
        case 0xA8: doTest(rd(regOp(0, 8)), immLit(in.imm, 8), 8); return;
        case 0xA9: doTest(rd(regOp(0, osz)), immLit(in.imm, osz), osz); return;
        case 0xAA: stringOp(in, "stos", 8, false); return;
        case 0xAB: stringOp(in, "stos", osz, false); return;
        case 0xAC: stringOp(in, "lods", 8, false); return;
        case 0xAD: stringOp(in, "lods", osz, false); return;
        case 0xAE: stringOp(in, "scas", 8, true); return;
        case 0xAF: stringOp(in, "scas", osz, true); return;
        case 0xC0: shiftOp(in, 8, 0); return;
        case 0xC1: shiftOp(in, osz, 0); return;
        case 0xD0: shiftOp(in, 8, 1); return;
        case 0xD1: shiftOp(in, osz, 1); return;
        case 0xD2: shiftOp(in, 8, 2); return;
        case 0xD3: shiftOp(in, osz, 2); return;
        case 0xC2: case 0xC3: spillLive(); L("cpu->r[4] += 4u + " + std::to_string(op == 0xC2 ? (uint32_t)in.imm : 0u) + "u; return;"); return;
        case 0xC6: case 0xC7: { int sz = op == 0xC6 ? 8 : osz; Op d = rmOp(in, sz); wr(d, immLit(in.imm, sz)); return; }
        case 0x60: case 0x61: {      // pushad / popad: eax ecx edx ebx esp ebp esi edi from high to low; popad skips esp
            if (in.opsize16) { unsupported(in); return; }
            for (int r = 0; r < 8; ++r) {
                std::string at = "cpu->r[4] " + std::string(op == 0x60 ? "- " + std::to_string(4 * (r + 1)) : "+ " + std::to_string(4 * (7 - r)));
                std::string reg = "cpu->r[" + std::to_string(r) + "]";
                if (op == 0x60) L("ST32(" + at + ", " + reg + ");"); else if (r != 4) L(reg + " = LD32(" + at + ");");
            }
            L(op == 0x60 ? "cpu->r[4] -= 32;" : "cpu->r[4] += 32;"); return;
        }
        case 0xC9: L("cpu->r[4] = cpu->r[5]; cpu->r[5] = LD32(cpu->r[4]); cpu->r[4] += 4;"); return;
        case 0xCC: case 0xF4: case 0x0F0B: L("rt_trap(cpu, " + hx(in.va) + ");"); return;
        case 0xE0: case 0xE1: case 0xE2: case 0xE3: loopOp(in); return;
        case 0xE8: { auto e = bord_.in.find(in.target); if (live_ || (e != bord_.in.end() && e->second)) spill();
                     push(hx(next)); L(callStmt(in.target)); sym_ = false; return; }
        case 0xE9: case 0xEB: { spillLive(); L(jumpTo(in.target)); return; }
        case 0xF5: spill(); L("rt_set_cf(cpu, !CPU_CF(cpu));"); return;
        case 0xF8: spill(); L("rt_set_cf(cpu, 0);"); return;
        case 0xF9: spill(); L("rt_set_cf(cpu, 1);"); return;
        case 0xFC: L("cpu->df = 0;"); return;
        case 0xFD: L("cpu->df = 1;"); return;
        case 0xF6: case 0xF7: group3(in, op == 0xF6 ? 8 : osz); return;
        case 0xFE: case 0xFF: group45(in, op == 0xFE ? 8 : osz, next); return;
        default: break;
        }

        // ---- two-byte opcodes ----
        if (op >= 0x0F80 && op <= 0x0F8F) { branchCC(in, (int)(op & 0xF)); return; }
        if (op >= 0x0F90 && op <= 0x0F9F) { Op d = rmOp(in, 8); wr(d, "(" + cond((int)(op & 0xF)) + " ? 1u : 0u)"); return; }
        if (op >= 0x0F40 && op <= 0x0F4F) {
            Op s = rmOp(in, osz); std::string v = newTemp(rd(s));
            L("if (" + cond((int)(op & 0xF)) + ") {"); wr(regOp(in.reg, osz), v); L("}"); return;
        }
        if (op >= 0x0FC8 && op <= 0x0FCF) { regWrite((int)(op & 7), 32, "__builtin_bswap32(" + regRead((int)(op & 7), 32) + ")"); return; }
        switch (op) {
        case 0x0F1F: return;                                            // multi-byte nop
        case 0x0FA3: bitOp(in, 0, false); return;
        case 0x0FAB: bitOp(in, 1, false); return;
        case 0x0FB3: bitOp(in, 2, false); return;
        case 0x0FBB: bitOp(in, 3, false); return;
        case 0x0FBA: if (in.reg < 4) { unsupported(in); return; } bitOp(in, in.reg - 4, true); return;
        case 0x0FB6: case 0x0FB7: { int ssz = op == 0x0FB6 ? 8 : 16; Op s = rmOp(in, ssz); wr(regOp(in.reg, osz), rd(s)); return; }
        case 0x0FBE: case 0x0FBF: {
            int ssz = op == 0x0FBE ? 8 : 16; Op s = rmOp(in, ssz);
            std::string v = newTemp("rt_sext(" + rd(s) + ", " + std::to_string(ssz) + ")");
            wr(regOp(in.reg, osz), osz == 32 ? v : "(" + v + ") & 0xffffu"); return; }
        case 0x0FAF: { Op s = rmOp(in, osz); std::string b = newTemp(rd(s)), a = newTemp(rd(regOp(in.reg, osz))); imul2(in.reg, osz, a, b); return; }
        case 0x0FA4: case 0x0FA5: case 0x0FAC: case 0x0FAD: {
            if (osz != 32) { unsupported(in); return; }
            bool left = op == 0x0FA4 || op == 0x0FA5;
            Op d = rmOp(in, 32);
            std::string cnt = (op == 0x0FA4 || op == 0x0FAC) ? hx((uint32_t)in.imm & 31u) : "cpu->r[1]";
            spill();
            std::string r = newTemp(std::string(left ? "rt_shld32" : "rt_shrd32") + "(cpu, " + rd(d) + ", " + rd(regOp(in.reg, 32)) + ", " + cnt + ")");
            wr(d, r); sym_ = false; return; }
        case 0x0FBC: case 0x0FBD: {
            Op s = rmOp(in, osz); std::string v = newTemp(rd(s));
            L("if (" + v + ") {");
            wr(regOp(in.reg, osz), op == 0x0FBC ? "(uint32_t)__builtin_ctz(" + v + ")" : "(uint32_t)(31 - __builtin_clz(" + v + "))");
            L("}");
            setFlags(K_LOGIC, osz, "0", "0", v);   // ZF = (src == 0)
            return; }
        default: unsupported(in); return;
        }
    }

    void imul2(int dreg, int sz, const std::string& a, const std::string& b) {
        std::string s = std::to_string(sz);
        std::string full = newTemp("(uint64_t)((int64_t)(int32_t)rt_sext(" + a + "," + s + ") * (int64_t)(int32_t)rt_sext(" + b + "," + s + "))");
        std::string r = newTemp("(uint32_t)" + full + " & " + mask(sz));
        std::string cf = newTemp("(" + full + " != (uint64_t)(int64_t)(int32_t)rt_sext(" + r + "," + s + "))");
        wr(regOp(dreg, sz), r);
        if (live_) L("rt_set_cfof(cpu, " + cf + ", " + r + ", " + s + ");");
        sym_ = false;
    }

    void group3(const Insn& in, int sz) {
        Op d = rmOp(in, sz);
        switch (in.reg) {
        case 0: case 1: doTest(rd(d), immLit(in.imm, sz), sz); return;
        case 2: wr(d, "(~" + rd(d) + ") & " + mask(sz)); return;
        case 3: neg(d, sz); return;
        case 4: case 5: case 6: case 7: {
            static const char* nm[] = {"mul", "imul", "div", "idiv"};
            std::string s = newTemp(rd(d));
            L(std::string("rt_") + nm[in.reg - 4] + std::to_string(sz) + "(cpu, " + s + ");");
            if (in.reg <= 5) sym_ = false;
            return; }
        }
    }

    void group45(const Insn& in, int sz, uint32_t next) {
        switch (in.reg) {
        case 0: { Op d = rmOp(in, sz); incdec(d, sz, false); return; }
        case 1: { Op d = rmOp(in, sz); incdec(d, sz, true); return; }
        case 2: {
            if (sz != 32) { unsupported(in); return; }
            Op s = rmOp(in, 32); std::string t = newTemp(rd(s));
            push(hx(next)); L("rt_call_from(cpu, " + t + ", " + hx(site_) + ");"); sym_ = false; return; }
        case 4: indirectJmp(in); return;
        case 6: { if (sz != 32) { unsupported(in); return; } Op s = rmOp(in, 32); push(rd(s)); return; }
        default: unsupported(in); return;
        }
    }

    void indirectJmp(const Insn& in) {
        Op s = rmOp(in, 32);
        std::string t = newTemp(rd(s));
        const JumpTable* jt = nullptr;
        for (const auto& j : f_.tables) if (j.jmpVA == in.va) jt = &j;
        if (!jt) { L("rt_call_from(cpu, " + t + ", " + hx(site_) + "); return;"); return; }          // import thunk / indirect tail call
        spillLive();
        L("switch (" + t + ") {");
        for (uint32_t tg : jt->targets) L("case " + hx(tg) + ": " + jumpTo(tg));
        L("default: rt_bad_jump(cpu, " + hx(in.va) + ", " + t + ");");
        L("}");
    }

    void branchCC(const Insn& in, int cc) {
        std::string c = cond(cc);
        spillLive();
        L("if (" + c + ") " + jumpTo(in.target));
    }

    void loopOp(const Insn& in) {
        uint32_t op = in.opcode;
        if (op == 0xE3) { spillLive(); L("if (!cpu->r[1]) " + jumpTo(in.target)); return; }
        if (op == 0xE2) { spillLive(); L("cpu->r[1]--; if (cpu->r[1]) " + jumpTo(in.target)); return; }
        std::string z = newTemp(cond(4));
        spillLive();
        L("cpu->r[1]--;");
        L(std::string("if (cpu->r[1] && ") + (op == 0xE1 ? "" : "!") + z + ") " + jumpTo(in.target));
    }

    void emitBlock(const Block& b, const Block* nextBlock) {
        sym_ = false; xtop_ = false; xd_ = 0; for (int p = 0; p < 8; ++p) xhave_[p] = xdirty_[p] = false;
        out_ += lname(b.start) + ": {\n";
        Flow lastFlow = Flow::Next;
        for (auto it = f_.insns.find(b.start); it != f_.insns.end() && it->first < b.end; ++it) {
            ++st_.insns;
            lastFlow = it->second.flow;
            liftInsn(it->second);
        }
        bool falls = lastFlow == Flow::Next || lastFlow == Flow::Call || lastFlow == Flow::CallInd || lastFlow == Flow::Jcc || lastFlow == Flow::Loop;
        xflush();
        if (falls) {
            spillLive();
            if (!(nextBlock && nextBlock->start == b.end)) {
                if (f_.blocks.count(b.end)) L("goto " + lname(b.end) + ";");
                // runs straight into another function's entry (e.g. CRT strchr into __from_strstr_to_strchr): continue there
                else if (dr_.funcs.count(b.end)) L(fname(b.end) + "(cpu); return;");
                else L("rt_fell_off(cpu, " + hx(b.end) + ");");
            }
        }
        out_ += "}\n";
    }
};

// ---------------- guest registers as C variables ----------------
// Works on the finished text of one function: cpu->r[N] becomes the variable rN. cpu->r is brought up to date (only registers that may have changed)
// before anything that can look at it: calls, returns, string instructions and the mul/div helpers; afterwards the registers that are still
// needed are loaded again. Without this the compiler has to reload registers from *cpu after every store to guest memory.
struct RegPass {
    struct Line { std::string s; int sync = 0; int rd = 0, wr = 0; };     // sync: 0 none, 1 call and go on, 2 leaves the function (at the end or under a condition), 3 helper (rd / wr)
    struct Blk { std::string label; std::vector<Line> ln; std::vector<int> succ; int dirtyIn = 0, liveIn = 0, liveOut = 0; };

    static bool has(const std::string& s, const char* t) { return s.find(t) != std::string::npos; }
    static int helper(const std::string& s, int& wr) {                // registers read / written by helpers that get cpu
        auto h = [&](const char* n) { return has(s, n); };
        if (h("rt_movs(") || h("rt_cmps(")) { wr = 0xC2; return 0xC2; }
        if (h("rt_stos(") || h("rt_scas(")) { wr = 0x82; return 0x83; }
        if (h("rt_lods(")) { wr = 0x43; return 0x43; }
        if (h("rt_mul") || h("rt_imul") || h("rt_div") || h("rt_idiv")) { wr = 5; return 5; }
        if (h("rt_sahf(")) { wr = 0; return 1; }
        return -1;
    }
    static bool callAt(const std::string& s, size_t& pos) {            // first call of guest code in the line
        pos = std::string::npos;
        for (size_t i = 0; i + 12 < s.size(); ++i)
            if (s[i] == 'f' && s[i + 1] == '_' && (i == 0 || (!std::isalnum((unsigned char)s[i - 1]) && s[i - 1] != '_')) && s.compare(i + 10, 5, "(cpu)") == 0) { pos = i; break; }
        size_t p = s.find("rt_call_from(cpu"); if (p < pos) pos = p;
        return pos != std::string::npos;
    }
    // registers mentioned / assigned in order; assignments under a condition count as "maybe"
    static void scan(const std::string& s, size_t from, size_t to, bool maybe, int& use, int& kill, int& mod) {
        size_t p = from;
        while (p < to) {
            size_t e = s.find(';', p); if (e == std::string::npos || e > to) e = to;
            size_t a = p; while (a < e && s[a] == ' ') ++a;
            int target = -1, reads = 0; size_t body = a;
            if (s.compare(a, 7, "cpu->r[") == 0 && a + 9 <= e && s[a + 8] == ']') {
                int r = s[a + 7] - '0'; size_t q = a + 9;
                if (s.compare(q, 3, " = ") == 0) { target = r; body = q + 3; }
                else if (s.compare(q, 4, " += ") == 0 || s.compare(q, 4, " -= ") == 0 || s.compare(q, 2, "--") == 0) { target = r; reads |= 1 << r; body = q; }
            }
            for (size_t k = s.find("cpu->r[", body); k != std::string::npos && k < e; k = s.find("cpu->r[", k + 1)) {
                reads |= 1 << (s[k + 7] - '0');
                size_t q = k + 9;                                      // an assignment further inside (under "if"): maybe written
                if (s.compare(q, 3, " = ") == 0 || s.compare(q, 4, " += ") == 0 || s.compare(q, 4, " -= ") == 0 || s.compare(q, 2, "--") == 0) mod |= 1 << (s[k + 7] - '0');
            }
            use |= reads & ~kill;
            if (target >= 0) { mod |= 1 << target; if (!maybe) kill |= 1 << target; else use |= (1 << target) & ~kill; }
            p = e + 1;
        }
    }
    static std::string wb(int m) { std::string o; for (int r = 0; r < 8; ++r) if (m >> r & 1) o += "cpu->r[" + std::to_string(r) + "] = r" + std::to_string(r) + "; "; return o; }
    static std::string ld(int m) { std::string o; for (int r = 0; r < 8; ++r) if (m >> r & 1) o += " r" + std::to_string(r) + " = cpu->r[" + std::to_string(r) + "];"; return o; }
    static std::string names(std::string s) { for (size_t k = s.find("cpu->r["); k != std::string::npos; k = s.find("cpu->r[", k)) s = s.substr(0, k) + "r" + s[k + 7] + s.substr(k + 9); return s; }

    // one line: forward (dirty) or backward (live) step; with `out` the rewritten text is produced
    static int dirtyStep(const Line& l, int d, bool maybe) {
        int use = 0, kill = 0, mod = 0;
        if (l.sync == 2) return d;
        if (l.sync == 1) return 0;
        if (l.sync == 3) return d & ~(l.rd | l.wr);
        scan(l.s, 0, l.s.size(), maybe, use, kill, mod); return d | mod;
    }
    static int liveStep(const Line& l, int live, int dirty, bool maybe) {
        int use = 0, kill = 0, mod = 0;
        if (l.sync == 3) { scan(l.s, 0, l.s.size(), true, use, kill, mod); return (live & ~(maybe ? 0 : l.wr)) | use | (l.rd & dirty); }
        if (l.sync) {
            size_t p = split(l); scan(l.s, 0, p, l.s.compare(4, 3, "if ") == 0, use, kill, mod);
            int d = dirty | mod;
            for (size_t q = p; q < l.s.size() && (q = l.s.find("cpu->r[", q)) != std::string::npos; ++q) use |= (1 << (l.s[q + 7] - '0')) & ~kill;   // arguments of the call
            return (l.sync == 1 ? 0 : (live & ~kill)) | use | (d & ~kill);
        }
        scan(l.s, 0, l.s.size(), maybe, use, kill, mod); return (live & ~kill) | use;
    }
    static size_t split(const Line& l) { size_t p; if (callAt(l.s, p)) return p; p = l.s.find("return;"); return p == std::string::npos ? l.s.size() : p; }

    static std::string run(const std::string& in) {
        std::istringstream is(in); std::string s, head; std::vector<Blk> b; std::map<std::string, int> idx; bool first = true;
        std::string entryGoto;
        while (std::getline(is, s)) {
            if (s.size() > 13 && s.compare(0, 2, "L_") == 0 && s.compare(10, 3, ": {") == 0) { idx[s.substr(0, 10)] = (int)b.size(); Blk k; k.label = s.substr(0, 10); b.push_back(k); continue; }
            if (b.empty() && s.size() > 12 && s.compare(0, 13, "L_" + s.substr(2, 8) + ": {") == 0) { idx[s.substr(0, 10)] = (int)b.size(); Blk k; k.label = s.substr(0, 10); b.push_back(k); continue; }
            if (s.size() == 13 && s.compare(0, 2, "L_") == 0) { idx[s.substr(0, 10)] = (int)b.size(); Blk k; k.label = s.substr(0, 10); b.push_back(k); continue; }
            if (b.empty()) { if (s.compare(0, 9, "    goto ") == 0) entryGoto = s; else head += s + "\n"; (void)first; continue; }
            if (s == "}") continue;
            Line l; l.s = s; size_t p; int wr = 0;
            if (callAt(s, p)) l.sync = has(s, "return;") ? 2 : 1;
            else if (has(s, "return;")) l.sync = 2;
            else { int r = helper(s, wr); if (r >= 0) { l.sync = 3; l.rd = r; l.wr = wr; } }
            b.back().ln.push_back(l);
        }
        if (b.empty()) return in;
        for (size_t i = 0; i < b.size(); ++i) {
            bool falls = true;
            for (const Line& l : b[i].ln) {
                for (size_t k = l.s.find("goto L_"); k != std::string::npos; k = l.s.find("goto L_", k + 1)) { auto t = idx.find(l.s.substr(k + 5, 10)); if (t != idx.end()) b[i].succ.push_back(t->second); }
                falls = !(l.s.compare(0, 9, "    goto ") == 0 || (l.sync == 2 && l.s.compare(4, 3, "if ") != 0 && l.s.compare(4, 4, "case") != 0) || has(l.s, "rt_fell_off(") || has(l.s, "rt_trap("));
            }
            if (falls && i + 1 < b.size()) b[i].succ.push_back((int)i + 1);
        }
        auto depth = [](const Line& l, int& d) { bool m = d > 0 || l.s.compare(4, 3, "if ") == 0; for (char c : l.s) { if (c == '{') ++d; if (c == '}') --d; } return m; };
        for (bool ch = true; ch;) {                                            // which registers may be newer than cpu->r
            ch = false;
            for (auto& k : b) { int d = k.dirtyIn, dp = 0; for (const Line& l : k.ln) { bool m = depth(l, dp); d = dirtyStep(l, d, m); } for (int t : k.succ) if ((b[t].dirtyIn | d) != b[t].dirtyIn) { b[t].dirtyIn |= d; ch = true; } }
        }
        for (bool ch = true; ch;) {                                            // which variables are still needed
            ch = false;
            for (size_t i = b.size(); i-- > 0;) {
                Blk& k = b[i]; int live = 0; for (int t : k.succ) live |= b[t].liveIn; k.liveOut = live;
                std::vector<int> dirt; std::vector<bool> may; int d = k.dirtyIn, dp = 0;
                for (const Line& l : k.ln) { bool m = depth(l, dp); dirt.push_back(d); may.push_back(m); d = dirtyStep(l, d, m); }
                for (size_t n = k.ln.size(); n-- > 0;) live = liveStep(k.ln[n], live, dirt[n], may[n]);
                if (live != k.liveIn) { k.liveIn = live; ch = true; }
            }
        }
        int entry = entryGoto.empty() ? 0 : idx[entryGoto.substr(9, 10)];
        std::string o = head + "    uint32_t r0, r1, r2, r3, r4, r5, r6, r7;\n";
        if (b[entry].liveIn) o += "   " + ld(b[entry].liveIn) + "\n";
        if (!entryGoto.empty()) o += entryGoto + "\n";
        for (auto& k : b) {
            std::vector<int> dirt, after; std::vector<bool> may; int d = k.dirtyIn, dp = 0, live = k.liveOut; after.resize(k.ln.size());
            for (const Line& l : k.ln) { bool m = depth(l, dp); dirt.push_back(d); may.push_back(m); d = dirtyStep(l, d, m); }
            for (size_t n = k.ln.size(); n-- > 0;) { after[n] = live; live = liveStep(k.ln[n], live, dirt[n], may[n]); }
            o += k.label + ": {\n";
            for (size_t n = 0; n < k.ln.size(); ++n) {
                const Line& l = k.ln[n]; int use = 0, kill = 0, mod = 0;
                if (l.sync == 3) { o += "    " + wb(l.rd & dirt[n]) + names(l.s).substr(4) + ld(l.wr & after[n]) + "\n"; continue; }
                if (!l.sync) { o += names(l.s) + "\n"; continue; }
                size_t p = split(l); scan(l.s, 0, p, true, use, kill, mod); int dd = dirt[n] | mod;
                std::string pre = names(l.s.substr(0, p)), post = names(l.s.substr(p));
                if (l.sync == 2) {                                              // also "return rt_x(...)" style lines: only "...; return;"
                    size_t br = pre.rfind('{'); (void)br; o += pre + wb(dd) + post + "\n";
                } else o += pre + wb(dd) + post + ld(after[n]) + "\n";
            }
            o += "}\n";
        }
        return o + "}\n";
    }
};

} // namespace

static bool writeIfChanged(const fs::path& p, const std::string& text) {
    {   // keep timestamps (and so make's object files) when the generated text is identical
        std::ifstream in(p, std::ios::binary);
        if (in) { std::string old((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()); if (old == text) return true; }
    }
    std::ofstream o(p, std::ios::binary);
    o << text;
    return (bool)o;
}

static std::string cEscape(const std::string& s) {
    std::string r;
    for (char c : s) { if (c == '\\' || c == '"') r += '\\'; if ((unsigned char)c >= 0x20 && (unsigned char)c < 0x7f) r += c; }
    return r;
}

bool liftProgram(const PeImage& pe, const DiscoveryResult& dr, const LiftOptions& opt, LiftStats& st, std::string& err) {
    std::error_code ec;
    fs::create_directories(opt.outDir, ec);
    if (ec) { err = "cannot create " + opt.outDir; return false; }
    const fs::path dir = opt.outDir;
    auto put = [&](const char* name, const std::string& text) { if (!writeIfChanged(dir / name, text)) { err = std::string("cannot write ") + name; return false; } return true; };

    std::vector<uint32_t> order;
    for (const auto& kv : dr.funcs) order.push_back(kv.first);   // map: already sorted by address

    {   // declarations
        std::string h = "#pragma once\n#define RT_LIFTED 1\n#include \"rt.h\"\n";
        for (uint32_t a : order) h += "void " + fname(a) + "(CPU* cpu);\n";
        if (!put("recomp_decl.h", h)) return false;
    }
    const FlagBorders borders = flagBorders(dr);
    size_t nfiles = (order.size() + opt.funcsPerFile - 1) / std::max<size_t>(1, opt.funcsPerFile);
    for (size_t fi = 0; fi < nfiles; ++fi) {
        char nm[64]; std::snprintf(nm, sizeof nm, "recomp_%03zu.c", fi);
        std::string c = "// generated by avp2recomp - do not edit, do not redistribute\n#include \"recomp_decl.h\"\n\n";
        for (size_t i = fi * opt.funcsPerFile; i < order.size() && i < (fi + 1) * opt.funcsPerFile; ++i) {
            FuncLifter fl(pe, dr, dr.funcs.at(order[i]), borders, st, opt.comments);
            c += RegPass::run(fl.run()) + "\n";
            ++st.funcs;
        }
        if (!put(nm, c)) return false;
    }
    // Table symbol prefix: "rt_" for the exe, "<module>_" (C identifier) for a DLL.
    std::string px = "rt_";
    if (!opt.module.empty()) {
        px.clear();
        for (char ch : opt.module) { if (ch == '.') break; px += (std::isalnum((unsigned char)ch) ? (char)std::tolower((unsigned char)ch) : '_'); }
        px = "mod_" + px + "_";
    }
    {   // import table (IAT slot address, dll, name) used by the runtime to bind host implementations
        std::string t = "#include \"rt.h\"\n\nconst RtImport " + px + "imports[] = {\n";
        for (const auto& im : pe.imports())
            t += "    { " + hx(im.iatVA) + ", \"" + im.dll + "\", \"" + (im.name.empty() ? "#" + std::to_string(im.ordinal) : im.name) + "\" },\n";
        t += "    { 0, 0, 0 }\n};\nconst uint32_t " + px + "nimports = " + std::to_string(pe.imports().size()) + ";\n";
        if (!put("recomp_imports.c", t)) return false;
    }
    {   // dispatch table
        std::string t = "#include \"recomp_decl.h\"\n\nconst RtFunc " + px + "funcs[] = {\n";
        for (uint32_t a : order) t += "    { " + hx(a) + ", " + fname(a) + " },\n";
        t += "    { 0, 0 }\n};\nconst uint32_t " + px + "nfuncs = " + std::to_string(order.size()) + ";\n";
        if (!put("recomp_funcs.c", t)) return false;
    }
    size_t nnames = 0;
    {   // names for diagnostics (decomp symbol names), kept apart so the dispatch table never changes shape
        std::string t = "#include \"rt.h\"\n\nconst RtFuncName " + px + "func_names[] = {\n";
        for (const auto& kv : opt.names) if (dr.funcs.count(kv.first)) { t += "    { " + hx(kv.first) + ", \"" + cEscape(kv.second) + "\" },\n"; ++nnames; }
        t += "    { 0, 0 }\n};\nconst uint32_t " + px + "nfunc_names = " + std::to_string(nnames) + ";\n";
        if (!put("recomp_names.c", t)) return false;
    }
    if (!opt.module.empty()) {   // module record: registered at host startup, used by LoadLibraryA
        std::string t = "#include \"rt.h\"\n\nextern const RtFunc " + px + "funcs[]; extern const uint32_t " + px + "nfuncs;\n"
                        "extern const RtImport " + px + "imports[]; extern const uint32_t " + px + "nimports;\n"
                        "extern const RtFuncName " + px + "func_names[]; extern const uint32_t " + px + "nfunc_names;\n\n"
                        "static const RtLiftedModule " + px + "record = { \"" + cEscape(opt.module) + "\", " + hx(pe.imageBase()) + ", " +
                        hx(pe.sizeOfImage()) + ", " + hx(pe.timeDateStamp()) + ",\n    " + px + "funcs, " + std::to_string(order.size()) + ", " +
                        px + "imports, " + std::to_string(pe.imports().size()) + ", " + px + "func_names, " + std::to_string(nnames) + " };\n\n"
                        "__attribute__((constructor)) static void " + px + "register(void) { rt_register_lifted(&" + px + "record); }\n";
        if (!put("recomp_module.c", t)) return false;
    }
    return true;
}

} // namespace recomp
