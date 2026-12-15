#include "decoder.h"
#include <cstring>

namespace recomp {
namespace {

enum : uint16_t {
    F_MODRM = 1, F_IB = 2, F_IZ = 4, F_IW = 8, F_MOFFS = 16, F_REL8 = 32,
    F_REL32 = 64, F_FAR = 128, F_ENTER = 256, F_BAD = 512
};

uint16_t flags1(uint8_t op) {
    if (op < 0x40) {
        switch (op & 7) {
            case 0: case 1: case 2: case 3: return F_MODRM;
            case 4: return F_IB;
            case 5: return F_IZ;
            default: return 0;   // push/pop seg, daa/das/aaa/aas (0x0F, prefixes are handled before this)
        }
    }
    if (op <= 0x5F) return 0;
    if (op >= 0x70 && op <= 0x7F) return F_REL8;
    switch (op) {
        case 0x60: case 0x61: return 0;
        case 0x62: case 0x63: return F_MODRM;
        case 0x68: return F_IZ;
        case 0x69: return F_MODRM | F_IZ;
        case 0x6A: return F_IB;
        case 0x6B: return F_MODRM | F_IB;
        case 0x6C: case 0x6D: case 0x6E: case 0x6F: return 0;
        case 0x80: case 0x82: case 0x83: return F_MODRM | F_IB;
        case 0x81: return F_MODRM | F_IZ;
        case 0x9A: case 0xEA: return F_FAR;
        case 0xA0: case 0xA1: case 0xA2: case 0xA3: return F_MOFFS;
        case 0xA8: return F_IB;
        case 0xA9: return F_IZ;
        case 0xC0: case 0xC1: return F_MODRM | F_IB;
        case 0xC2: case 0xCA: return F_IW;
        case 0xC4: case 0xC5: return F_MODRM;
        case 0xC6: return F_MODRM | F_IB;
        case 0xC7: return F_MODRM | F_IZ;
        case 0xC8: return F_ENTER;
        case 0xCD: return F_IB;
        case 0xD4: case 0xD5: return F_IB;
        case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xEB: return F_REL8;
        case 0xE4: case 0xE5: case 0xE6: case 0xE7: return F_IB;
        case 0xE8: case 0xE9: return F_REL32;
        case 0xF6: case 0xF7: return F_MODRM;   // + immediate when reg field is 0/1 (handled in decode)
        case 0xFE: case 0xFF: return F_MODRM;
        default: break;
    }
    if (op >= 0x84 && op <= 0x8F) return F_MODRM;
    if (op >= 0xB0 && op <= 0xB7) return F_IB;
    if (op >= 0xB8 && op <= 0xBF) return F_IZ;
    if (op >= 0xD0 && op <= 0xD3) return F_MODRM;
    if (op >= 0xD8 && op <= 0xDF) return F_MODRM;   // x87
    return 0;   // everything else is a bare opcode byte (nop, xchg, cdq, movs, stos, hlt, cld, ...)
}

uint16_t flags2(uint8_t op) {
    if (op <= 0x03) return F_MODRM;
    switch (op) {
        case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0B: case 0x0E: return 0;
        case 0x0D: return F_MODRM;
        case 0x0F: return F_MODRM | F_IB;       // 3DNow!: opcode suffix byte follows ModRM
        case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x37: return 0;
        case 0x70: case 0x71: case 0x72: case 0x73: return F_MODRM | F_IB;
        case 0x77: return 0;                    // emms
        case 0xA0: case 0xA1: case 0xA2: case 0xA8: case 0xA9: case 0xAA: return 0;
        case 0xA4: case 0xAC: case 0xBA: case 0xC2: case 0xC4: case 0xC5: case 0xC6: return F_MODRM | F_IB;
        case 0xA6: case 0xA7: return F_BAD;
        default: break;
    }
    if (op >= 0x80 && op <= 0x8F) return F_REL32;
    if (op >= 0xC8 && op <= 0xCF) return 0;     // bswap
    if ((op >= 0x04 && op <= 0x0C) || op == 0x24 || op == 0x25 || op == 0x26 || op == 0x27 ||
        op == 0x36 || op == 0x39 || (op >= 0x3B && op <= 0x3F)) return F_BAD;
    return F_MODRM;   // 0x10-0x7F, 0x90-0x9F, 0xA3.., 0xB0-0xBF, 0xC0.., 0xD0-0xFF
}

} // namespace

bool decode(const uint8_t* p, size_t avail, uint32_t va, Insn& in) {
    in = Insn();
    in.va = va;
    if (avail > 15) avail = 15;
    size_t i = 0;

    // prefixes
    for (bool more = true; more;) {
        if (i >= avail) return false;
        switch (p[i]) {
            case 0x66: in.opsize16 = true; ++i; break;
            case 0x67: in.addr16 = true; ++i; break;
            case 0xF0: in.lock = true; ++i; break;
            case 0xF2: in.repne = true; ++i; break;
            case 0xF3: in.rep = true; ++i; break;
            case 0x26: case 0x2E: case 0x36: case 0x3E: case 0x64: case 0x65: in.seg = p[i]; ++i; break;
            default: more = false; break;
        }
    }

    uint16_t fl;
    if (i >= avail) return false;
    uint8_t b = p[i++];
    if (b == 0x0F) {
        if (i >= avail) return false;
        uint8_t b2 = p[i++];
        if (b2 == 0x38 || b2 == 0x3A) {
            if (i >= avail) return false;
            in.opcode = (0x0F00u | b2) << 8 | p[i++];
            fl = F_MODRM | (b2 == 0x3A ? F_IB : 0);
        } else {
            in.opcode = 0x0F00u | b2;
            fl = flags2(b2);
        }
    } else {
        in.opcode = b;
        fl = flags1(b);
    }
    if (fl & F_BAD) return false;
    if (in.addr16 && (fl & (F_MODRM | F_MOFFS))) return false;           // 16-bit addressing: not emitted by VC6
    if (in.opsize16 && (fl & (F_REL32))) return false;                    // rel16 branches: unsupported

    if (fl & F_MODRM) {
        if (i >= avail) return false;
        uint8_t m = p[i++];
        in.hasModrm = true; in.mod = m >> 6; in.reg = (m >> 3) & 7; in.rm = m & 7;
        if (in.mod != 3 && in.rm == 4) {
            if (i >= avail) return false;
            uint8_t s = p[i++];
            in.hasSib = true; in.scale = s >> 6; in.index = (s >> 3) & 7; in.base = s & 7;
        }
        if (in.mod == 1) in.dispSize = 1;
        else if (in.mod == 2) in.dispSize = 4;
        else if (in.mod == 0 && (in.rm == 5 || (in.hasSib && in.base == 5))) in.dispSize = 4;
        if (in.dispSize) {
            if (i + in.dispSize > avail) return false;
            if (in.dispSize == 1) in.disp = (int8_t)p[i];
            else std::memcpy(&in.disp, p + i, 4);
            i += in.dispSize;
        }
        if (b == 0xF6 && in.reg < 2) fl |= F_IB;
        if (b == 0xF7 && in.reg < 2) fl |= F_IZ;
    }

    auto readImm = [&](unsigned n, bool sign, int32_t& dst) -> bool {
        if (i + n > avail) return false;
        if (n == 1) dst = sign ? (int32_t)(int8_t)p[i] : (int32_t)p[i];
        else if (n == 2) { uint16_t v; std::memcpy(&v, p + i, 2); dst = sign ? (int32_t)(int16_t)v : (int32_t)v; }
        else std::memcpy(&dst, p + i, 4);
        i += n;
        return true;
    };

    int32_t rel = 0;
    if (fl & F_IB)    { in.immSize = 1; if (!readImm(1, true, in.imm)) return false; }
    if (fl & F_IZ)    { in.immSize = in.opsize16 ? 2 : 4; if (!readImm(in.immSize, true, in.imm)) return false; }
    if (fl & F_IW)    { in.immSize = 2; if (!readImm(2, false, in.imm)) return false; }
    if (fl & F_MOFFS) { in.immSize = 4; if (!readImm(4, false, in.imm)) return false; }
    if (fl & F_FAR)   { size_t n = in.opsize16 ? 4 : 6; if (i + n > avail) return false; i += n; }
    if (fl & F_ENTER) { in.immSize = 2; if (!readImm(2, false, in.imm) || !readImm(1, false, in.imm2)) return false; }
    if (fl & F_REL8)  { in.immSize = 1; if (!readImm(1, true, rel)) return false; }
    if (fl & F_REL32) { in.immSize = 4; if (!readImm(4, true, rel)) return false; }
    if (i > 15) return false;
    in.len = (uint8_t)i;

    // control-flow classification
    uint32_t op = in.opcode;
    in.flow = Flow::Next;
    auto setTarget = [&](Flow f) { in.flow = f; in.target = va + in.len + (uint32_t)rel; };
    if (op == 0xE8) setTarget(Flow::Call);
    else if (op == 0xE9 || op == 0xEB) setTarget(Flow::Jmp);
    else if ((op >= 0x70 && op <= 0x7F) || (op >= 0x0F80 && op <= 0x0F8F)) setTarget(Flow::Jcc);
    else if (op >= 0xE0 && op <= 0xE3) setTarget(Flow::Loop);
    else if (op == 0xC3 || op == 0xC2 || op == 0xCB || op == 0xCA) in.flow = Flow::Ret;
    else if (op == 0xCC || op == 0xCF || op == 0xF4 || op == 0xF1 || op == 0x0F0B) in.flow = Flow::Stop;
    else if (op == 0x9A) in.flow = Flow::CallInd;
    else if (op == 0xEA) in.flow = Flow::JmpInd;
    else if (op == 0xFF) {
        switch (in.reg) {
            case 2: in.flow = Flow::CallInd; break;
            case 4: in.flow = Flow::JmpInd; break;
            case 3: case 5:                                   // far call/jmp: memory operand only
                if (in.mod == 3) { in.flow = Flow::Invalid; return false; }
                in.flow = (in.reg == 3) ? Flow::CallInd : Flow::JmpInd;
                break;
            case 7: in.flow = Flow::Invalid; return false;
            default: break;
        }
    } else if (op == 0xFE && in.reg > 1) { in.flow = Flow::Invalid; return false; }
    return true;
}

} // namespace recomp
