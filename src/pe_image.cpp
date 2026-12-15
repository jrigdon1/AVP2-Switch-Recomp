#include "pe_image.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace recomp {

namespace {
template <class T> bool rd(const std::vector<uint8_t>& b, size_t off, T& out) {
    if (off + sizeof(T) > b.size()) return false;
    std::memcpy(&out, b.data() + off, sizeof(T));   // little-endian host assumed (x86/ARM64)
    return true;
}
} // namespace

bool PeImage::load(const std::string& path, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "cannot open " + path; return false; }
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    uint16_t mz = 0; uint32_t peOff = 0;
    if (!rd(raw, 0, mz) || mz != 0x5A4D) { err = "not an MZ executable"; return false; }
    if (!rd(raw, 0x3C, peOff)) { err = "truncated DOS header"; return false; }
    uint32_t sig = 0;
    if (!rd(raw, peOff, sig) || sig != 0x00004550) { err = "missing PE signature"; return false; }

    uint16_t machine = 0, nSections = 0, optSize = 0;
    rd(raw, peOff + 4, machine);
    rd(raw, peOff + 6, nSections);
    rd(raw, peOff + 20, optSize);
    rd(raw, peOff + 8, timeDateStamp_);
    if (machine != 0x014C) { err = "not an x86 (i386) image"; return false; }

    size_t opt = peOff + 24;
    uint16_t magic = 0;
    if (!rd(raw, opt, magic) || magic != 0x10B) { err = "not a PE32 image"; return false; }
    uint32_t sizeOfHeaders = 0, nDirs = 0;
    rd(raw, opt + 16, entryRva_);
    rd(raw, opt + 28, imageBase_);
    rd(raw, opt + 56, sizeOfImage_);
    rd(raw, opt + 60, sizeOfHeaders);
    rd(raw, opt + 92, nDirs);
    for (uint32_t i = 0; i < std::min<uint32_t>(nDirs, 16); ++i) {
        rd(raw, opt + 96 + i * 8, dataDir_[i][0]);
        rd(raw, opt + 100 + i * 8, dataDir_[i][1]);
    }
    if (sizeOfImage_ == 0 || sizeOfImage_ > 0x10000000u) { err = "implausible SizeOfImage"; return false; }

    flat_.assign(sizeOfImage_, 0);
    std::memcpy(flat_.data(), raw.data(), std::min<size_t>({sizeOfHeaders, raw.size(), flat_.size()}));

    size_t sh = opt + optSize;
    for (uint16_t i = 0; i < nSections; ++i, sh += 40) {
        char nm[9] = {};
        if (sh + 40 > raw.size()) { err = "truncated section table"; return false; }
        std::memcpy(nm, raw.data() + sh, 8);
        Section s; s.name = nm;
        uint32_t rva = 0;
        rd(raw, sh + 8, s.vsize);
        rd(raw, sh + 12, rva);
        rd(raw, sh + 16, s.rawSize);
        rd(raw, sh + 20, s.rawOffset);
        rd(raw, sh + 36, s.characteristics);
        s.va = imageBase_ + rva;
        uint32_t span = s.vsize ? s.vsize : s.rawSize;
        uint32_t copy = std::min(s.rawSize, span);
        if (rva + copy > flat_.size() || (size_t)s.rawOffset + copy > raw.size()) {
            err = "section " + s.name + " out of bounds"; return false;
        }
        std::memcpy(flat_.data() + rva, raw.data() + s.rawOffset, copy);
        sections_.push_back(s);
    }

    return parseImports(err) && parseExports(err) && parseRelocs(err);
}

std::string PeImage::cstrAtRva(uint32_t rva) const {
    std::string s;
    while (rva < flat_.size() && flat_[rva]) s.push_back((char)flat_[rva++]);
    return s;
}

static uint32_t rd32(const std::vector<uint8_t>& b, uint32_t off) {
    uint32_t v = 0;
    if (off + 4 <= b.size()) std::memcpy(&v, b.data() + off, 4);
    return v;
}

bool PeImage::parseImports(std::string&) {
    uint32_t dir = dataDir_[1][0];
    if (!dir) return true;
    for (uint32_t d = dir; d + 20 <= flat_.size(); d += 20) {
        uint32_t oft = rd32(flat_, d), nameRva = rd32(flat_, d + 12), ft = rd32(flat_, d + 16);
        if (!nameRva && !ft) break;
        std::string dll = cstrAtRva(nameRva);
        uint32_t lookup = oft ? oft : ft;
        for (uint32_t i = 0;; ++i) {
            uint32_t ent = rd32(flat_, lookup + i * 4);
            if (!ent) break;
            Import im; im.dll = dll; im.iatVA = imageBase_ + ft + i * 4;
            if (ent & 0x80000000u) im.ordinal = (uint16_t)(ent & 0xFFFF);
            else im.name = cstrAtRva((ent & 0x7FFFFFFF) + 2);
            imports_.push_back(std::move(im));
        }
    }
    return true;
}

bool PeImage::parseExports(std::string&) {
    uint32_t dir = dataDir_[0][0];
    if (!dir || dir + 40 > flat_.size()) return true;
    uint32_t base = rd32(flat_, dir + 16), nFuncs = rd32(flat_, dir + 20), nNames = rd32(flat_, dir + 24);
    uint32_t aFuncs = rd32(flat_, dir + 28), aNames = rd32(flat_, dir + 32), aOrds = rd32(flat_, dir + 36);
    for (uint32_t i = 0; i < nNames && i < 65536; ++i) {
        uint16_t idx = 0;
        if (aOrds + i * 2 + 2 <= flat_.size()) std::memcpy(&idx, flat_.data() + aOrds + i * 2, 2);
        if (idx >= nFuncs) continue;
        Export e;
        e.name = cstrAtRva(rd32(flat_, aNames + i * 4));
        e.va = imageBase_ + rd32(flat_, aFuncs + idx * 4);
        e.ordinal = (uint16_t)(base + idx);
        exports_.push_back(std::move(e));
    }
    return true;
}

bool PeImage::parseRelocs(std::string&) {
    uint32_t dir = dataDir_[5][0], size = dataDir_[5][1];
    if (!dir) return true;
    uint32_t p = dir, end = dir + size;
    while (p + 8 <= end && p + 8 <= flat_.size()) {
        uint32_t page = rd32(flat_, p), blk = rd32(flat_, p + 4);
        if (blk < 8) break;
        for (uint32_t o = 8; o + 2 <= blk; o += 2) {
            uint16_t e = 0; std::memcpy(&e, flat_.data() + p + o, 2);
            if ((e >> 12) == 3) relocs_.push_back(imageBase_ + page + (e & 0xFFF));
        }
        p += blk;
    }
    return true;
}

bool PeImage::rebase(uint32_t newBase, std::string& err) {
    if (newBase == imageBase_) return true;
    if (newBase & 0xFFFu) { err = "rebase address must be 4 KB aligned"; return false; }
    if (relocs_.empty()) { err = "image has no relocations and cannot be rebased"; return false; }
    uint32_t delta = newBase - imageBase_;
    for (uint32_t& r : relocs_) {
        uint32_t rva = r - imageBase_;
        if (rva + 4 <= flat_.size()) { uint32_t v; std::memcpy(&v, flat_.data() + rva, 4); v += delta; std::memcpy(flat_.data() + rva, &v, 4); }
        r += delta;
    }
    for (auto& s : sections_) s.va += delta;
    for (auto& im : imports_) im.iatVA += delta;
    for (auto& e : exports_) e.va += delta;
    imageBase_ = newBase;
    return true;
}

const Section* PeImage::sectionForVA(uint32_t va) const {
    for (const auto& s : sections_) {
        uint32_t span = s.vsize ? s.vsize : s.rawSize;
        if (va >= s.va && va - s.va < span) return &s;
    }
    return nullptr;
}

bool PeImage::isCodeVA(uint32_t va) const {
    const Section* s = sectionForVA(va);
    return s && s->isCode();
}

const uint8_t* PeImage::ptr(uint32_t va, uint32_t n) const {
    if (va < imageBase_) return nullptr;
    uint32_t rva = va - imageBase_;
    if ((uint64_t)rva + n > flat_.size()) return nullptr;
    return flat_.data() + rva;
}

uint32_t PeImage::read32(uint32_t va) const {
    const uint8_t* p = ptr(va, 4);
    uint32_t v = 0;
    if (p) std::memcpy(&v, p, 4);
    return v;
}

} // namespace recomp
