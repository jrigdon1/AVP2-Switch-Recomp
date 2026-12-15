// Test helper: linearly decode a raw code blob and print "offset length flow target" per instruction.
#include "../src/decoder.h"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>
using namespace recomp;
int main(int argc, char** argv) {
    if (argc < 2) return 1;
    std::ifstream f(argv[1], std::ios::binary);
    std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t off = 0;
    while (off < b.size()) {
        Insn in;
        if (!decode(b.data() + off, b.size() - off, (uint32_t)off, in)) { std::printf("%zx BAD\n", off); ++off; continue; }
        std::printf("%zx %u %d %x\n", off, in.len, (int)in.flow, in.target);
        off += in.len;
    }
}
