// rezget: take single files out of a LithTech .rez archive.
//   rezget <archive.rez> list
//   rezget <archive.rez> get <NAME.EXT> <output file>       (the name without folders; upper or lower case)
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
struct Entry { std::string path; uint32_t pos, size; };
static std::vector<Entry> g_files;
static uint32_t u32(const std::vector<uint8_t>& b, size_t o) { uint32_t v = 0; if (o + 4 <= b.size()) std::memcpy(&v, &b[o], 4); return v; }
static bool readAt(FILE* f, uint32_t pos, uint32_t size, std::vector<uint8_t>& b)
{
    std::fseek(f, 0, SEEK_END); long end = std::ftell(f);
    if (end < 0 || (uint64_t)pos + size > (uint64_t)end) return false;
    b.resize(size); std::fseek(f, (long)pos, SEEK_SET);
    return !size || std::fread(b.data(), 1, size, f) == size;
}
static std::string zstr(const std::vector<uint8_t>& b, size_t& o) { std::string s; while (o < b.size() && b[o]) s += (char)b[o++]; ++o; return s; }
static bool dir(FILE* f, uint32_t pos, uint32_t size, const std::string& pre, int depth)
{
    std::vector<uint8_t> b; if (depth > 32 || !readAt(f, pos, size, b)) return false;
    for (size_t o = 0; o + 16 <= b.size();) {
        uint32_t kind = u32(b, o), p = u32(b, o + 4), s = u32(b, o + 8); o += 16;
        if (kind == 1) { std::string n = zstr(b, o); if (s && !dir(f, p, s, pre + n + "/", depth + 1)) return false; }
        else {
            uint32_t type = u32(b, o + 4), keys = u32(b, o + 8); o += 12;          // id, type (extension, reversed), number of keys
            std::string n = zstr(b, o); zstr(b, o); o += 4ull * keys;
            std::string e; for (int i = 3; i >= 0; --i) if (char c = (char)(type >> (8 * i))) e += c;
            g_files.push_back({ pre + n + "." + e, p, s });
        }
    }
    return true;
}
static std::string up(std::string s) { for (char& c : s) c = (char)std::toupper((unsigned char)c); return s; }
int main(int argc, char** argv)
{
    if (argc < 3) { std::fprintf(stderr, "usage: rezget <archive.rez> list | get <NAME.EXT> <output file>\n"); return 2; }
    FILE* f = std::fopen(argv[1], "rb"); std::vector<uint8_t> h;
    if (!f) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    if (!readAt(f, 0, 0x8b, h) || !dir(f, u32(h, 0x83), u32(h, 0x87), "", 0)) { std::fprintf(stderr, "%s is not a readable .rez archive\n", argv[1]); return 1; }
    if (!std::strcmp(argv[2], "list")) { for (auto& e : g_files) std::printf("%u %s\n", e.size, e.path.c_str()); return 0; }
    if (std::strcmp(argv[2], "get") || argc < 5) return 2;
    std::string want = up(argv[3]);
    for (auto& e : g_files) {
        std::string n = up(e.path.substr(e.path.rfind('/') == std::string::npos ? 0 : e.path.rfind('/') + 1));
        if (n != want) continue;
        std::vector<uint8_t> b; FILE* o = readAt(f, e.pos, e.size, b) ? std::fopen(argv[4], "wb") : nullptr;
        if (!o || std::fwrite(b.data(), 1, b.size(), o) != b.size() || std::fclose(o)) { std::fprintf(stderr, "cannot copy %s\n", argv[3]); return 1; }
        return 0;
    }
    std::fprintf(stderr, "%s has no %s\n", argv[1], argv[3]); return 3;
}
