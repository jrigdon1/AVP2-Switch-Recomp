// Minimal x86-32 instruction decoder for the recompiler.
// Scope: everything VC6 (and its CRT / Miles-era third-party code) emits: integer, x87, MMX/3DNow!/SSE
// length + operand-field decoding. It does NOT produce mnemonics; the lifter switches on `opcode` and
// reads the decoded ModRM/SIB/disp/imm fields directly. Control-flow classification is complete.
#pragma once
#include <cstddef>
#include <cstdint>

namespace recomp {

enum class Flow : uint8_t {
    Next,      // falls through
    Call,      // direct call, `target` valid
    CallInd,   // call r/m (incl. through IAT)
    Jmp,       // direct unconditional jump, `target` valid
    JmpInd,    // jmp r/m (switch tables, import thunks)
    Jcc,       // conditional jump, `target` valid, also falls through
    Loop,      // loop/loope/loopne/jecxz, `target` valid, also falls through
    Ret,       // ret / retf (imm = bytes popped)
    Stop,      // hlt, int3, ud2, iret: no fallthrough
    Invalid
};

// Opcode encoding: 0x00XX one-byte, 0x0FXX two-byte, 0x0F38XX / 0x0F3AXX three-byte.
struct Insn {
    uint32_t va = 0;
    uint8_t len = 0;
    Flow flow = Flow::Invalid;
    uint32_t target = 0;

    uint32_t opcode = 0;
    bool opsize16 = false, addr16 = false, lock = false, rep = false, repne = false;
    uint8_t seg = 0;               // segment-override prefix byte (0x64 = fs, ...) or 0

    bool hasModrm = false, hasSib = false;
    uint8_t mod = 0, reg = 0, rm = 0;
    uint8_t scale = 0, index = 0, base = 0;   // scale is the 2-bit field (0..3 => x1,x2,x4,x8); index==4 means none
    int32_t disp = 0; uint8_t dispSize = 0;
    int32_t imm = 0;  uint8_t immSize = 0;     // imm8/imm16(if opsize16) sign-extended; Iw (ret/enter) zero-extended
    int32_t imm2 = 0;                          // enter's second operand

    bool isMem() const { return hasModrm && mod != 3; }
    bool isAbsMem() const { return hasModrm && mod == 0 && rm == 5; }                  // [disp32]
    bool isSibTable() const { return hasSib && mod == 0 && base == 5 && index != 4; }  // [index*scale + disp32]
};

// Decode one instruction at `p` (avail bytes readable). Returns false if undecodable/unsupported
// (in that case in.flow == Flow::Invalid).
bool decode(const uint8_t* p, size_t avail, uint32_t va, Insn& in);

} // namespace recomp
