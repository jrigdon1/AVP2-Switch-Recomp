#include "func_list.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;

namespace recomp {

void FuncList::add(FuncInfo f) {
    auto it = funcs_.find(f.va);
    if (it == funcs_.end()) { funcs_.emplace(f.va, std::move(f)); return; }
    FuncInfo& e = it->second;
    if (e.name.empty()) e.name = f.name;
    if (!e.size) e.size = f.size;
    e.stub = e.stub || f.stub;
}

static bool parseHex(const std::string& s, uint32_t& out) {
    std::string t = s;
    if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) t = t.substr(2);
    if (t.empty() || t.size() > 8) return false;
    for (char c : t) if (!std::isxdigit((unsigned char)c)) return false;
    out = (uint32_t)std::stoul(t, nullptr, 16);
    return true;
}

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n\""), b = s.find_last_not_of(" \t\r\n\"");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

size_t FuncList::addFromAnnotations(const std::string& dir, const std::string& module) {
    size_t added = 0;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        auto ext = it->path().extension().string();
        if (ext != ".cpp" && ext != ".h" && ext != ".c") continue;
        ++filesScanned_;
        std::ifstream f(it->path());
        std::string line, pending; bool pendStub = false; uint32_t pendVa = 0;
        while (std::getline(f, line)) {
            std::string t = trim(line);
            if (t.rfind("//", 0) == 0) {
                std::istringstream ss(t.substr(2));
                std::string kind, mod, addr;
                ss >> kind >> mod >> addr;
                if (!kind.empty() && kind.back() == ':') kind.pop_back();
                uint32_t va;
                if ((kind == "FUNCTION" || kind == "STUB") && (module.empty() || mod == module) && parseHex(addr, va)) {
                    pending = "pending"; ++markersSeen_; pendVa = va; pendStub = (kind == "STUB");
                }
                continue;
            }
            if (!pending.empty() && !t.empty()) {
                // The line after the marker is the signature; grab the identifier before '('.
                std::string name;
                size_t p = t.find('(');
                if (p != std::string::npos) {
                    size_t e = p;
                    while (e > 0 && std::isspace((unsigned char)t[e - 1])) --e;
                    size_t b = e;
                    while (b > 0 && (std::isalnum((unsigned char)t[b - 1]) || t[b - 1] == '_' || t[b - 1] == ':' || t[b - 1] == '~')) --b;
                    name = t.substr(b, e - b);
                }
                FuncInfo fi; fi.va = pendVa; fi.name = name; fi.stub = pendStub;
                fi.source = it->path().filename().string();
                size_t before = funcs_.size();
                add(std::move(fi));
                added += funcs_.size() - before;
                pending.clear();
            }
        }
    }
    return added;
}

size_t FuncList::addFromCsv(const std::string& path) {
    std::ifstream f(path);
    std::string line;
    size_t added = 0;
    while (std::getline(f, line)) {
        for (char& c : line) if (c == ',' || c == '\t' || c == ';') c = ' ';
        std::istringstream ss(line);
        std::vector<std::string> tok; std::string w;
        while (ss >> w) tok.push_back(trim(w));
        if (tok.empty() || tok[0][0] == '#') continue;                  // an address alone is enough; # = comment
        // Address = first token that parses as hex AND looks like an address (>= 0x1000, 6-8 digits or 0x prefix).
        int ai = -1; uint32_t va = 0;
        for (size_t i = 0; i < tok.size(); ++i) {
            const std::string& t = tok[i];
            bool prefixed = t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X');
            if ((prefixed || t.size() >= 6) && parseHex(t, va) && va >= 0x1000) { ai = (int)i; break; }
        }
        if (ai < 0) continue;
        FuncInfo fi; fi.va = va; fi.source = path;
        for (size_t i = 0; i < tok.size(); ++i) {
            if ((int)i == ai) continue;
            uint32_t sz;
            if (fi.name.empty() && !std::isdigit((unsigned char)tok[i][0])) fi.name = tok[i];
            else if (!fi.size && parseHex(tok[i], sz) && sz < 0x100000) fi.size = sz;
        }
        size_t before = funcs_.size();
        add(std::move(fi));
        added += funcs_.size() - before;
    }
    return added;
}

void FuncList::inferSizes(uint32_t maxGap) {
    for (auto it = funcs_.begin(); it != funcs_.end(); ++it) {
        if (it->second.size) continue;
        auto nx = std::next(it);
        uint32_t gap = (nx == funcs_.end()) ? maxGap : nx->first - it->first;
        it->second.size = std::min(gap, maxGap);
    }
}

} // namespace recomp
