// PE32 loader for the recompiler (host side). No external dependencies.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace recomp {

struct Section {
    std::string name;
    uint32_t va = 0;          // absolute virtual address (imageBase + RVA)
    uint32_t vsize = 0;
    uint32_t rawOffset = 0;
    uint32_t rawSize = 0;
    uint32_t characteristics = 0;
    bool isCode() const { return characteristics & 0x20000000u; }   // IMAGE_SCN_MEM_EXECUTE
    bool isWritable() const { return characteristics & 0x80000000u; }
};

struct Import {
    std::string dll;
    std::string name;         // empty if imported by ordinal
    uint16_t ordinal = 0;
    uint32_t iatVA = 0;       // address of the IAT slot the game calls through
};

struct Export {
    std::string name;
    uint32_t va = 0;
    uint16_t ordinal = 0;
};

class PeImage {
public:
    // Returns false and fills err on failure.
    bool load(const std::string& path, std::string& err);
    // Move the image to newBase, applying its base relocations (as the Windows loader would).
    bool rebase(uint32_t newBase, std::string& err);
    uint32_t timeDateStamp() const { return timeDateStamp_; }

    uint32_t imageBase() const { return imageBase_; }
    uint32_t entryPointVA() const { return imageBase_ + entryRva_; }
    uint32_t sizeOfImage() const { return sizeOfImage_; }
    const std::vector<Section>& sections() const { return sections_; }
    const std::vector<Import>& imports() const { return imports_; }
    const std::vector<Export>& exports() const { return exports_; }
    const std::vector<uint32_t>& relocations() const { return relocs_; } // VAs of HIGHLOW fixups

    // Flat, zero-filled image of sizeOfImage() bytes (index = RVA), headers + sections copied in.
    const std::vector<uint8_t>& flat() const { return flat_; }

    const Section* sectionForVA(uint32_t va) const;
    bool isCodeVA(uint32_t va) const;
    // Pointer to bytes at a VA with at least n bytes available, or nullptr.
    const uint8_t* ptr(uint32_t va, uint32_t n = 1) const;
    uint32_t read32(uint32_t va) const;

private:
    bool parseImports(std::string& err);
    bool parseExports(std::string& err);
    bool parseRelocs(std::string& err);
    std::string cstrAtRva(uint32_t rva) const;

    uint32_t imageBase_ = 0, entryRva_ = 0, sizeOfImage_ = 0, timeDateStamp_ = 0;
    uint32_t dataDir_[16][2] = {};   // [i][0]=rva, [i][1]=size
    std::vector<Section> sections_;
    std::vector<Import> imports_;
    std::vector<Export> exports_;
    std::vector<uint32_t> relocs_;
    std::vector<uint8_t> flat_;
};

} // namespace recomp
