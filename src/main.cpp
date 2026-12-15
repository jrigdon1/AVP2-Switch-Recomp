// avp2recomp: host-side static recompiler front end (milestone 1: load + inventory).
#include "cfg.h"
#include "func_list.h"
#include "lifter.h"
#include "pe_image.h"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <algorithm>
#include <map>
#include <vector>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace recomp;

static void usage() {
    std::puts(
        "usage: avp2recomp <image.exe|dll> [options]\n"
        "  --annotations <dir>   scan decomp source for '// FUNCTION: LITHTECH 0x...' markers\n"
        "  --module <NAME>       annotation module filter (default LITHTECH)\n"
        "  --csv <file>          add functions from a Ghidra-style CSV export\n"
        "  --imports             list imports\n"
        "  --exports             list exports\n"
        "  --dump-funcs          list every known function\n"
        "  --out <file>          write the report to a UTF-8 file instead of the console\n"
        "  --cfg                 recover control flow for every function seed (and what they call)\n"
        "  --scan-data-ptrs      with --cfg: also treat code pointers in data sections and push/mov immediates as entries\n"
        "  --scan-prologues      with --cfg: also treat 'push ebp; mov ebp,esp' in uncovered code as entries\n"
        "  --gaps <N>            with --cfg: list the N largest unexplained uncovered regions (default 15)\n"
        "  --unresolved <N>      with --cfg: show operand shape + context bytes for N unresolved indirect jmps (default 25)\n"
        "  --tables              with --cfg: list every resolved jump table\n"
        "  --disasm <hexaddr>    dump the recovered blocks/instructions of one function\n"
        "  --where <hexaddr>     explain one address: what covers it, whether it is a function entry, who references it\n"
        "  --lift <outdir>       lift every recovered function to C in <outdir> (implies --cfg)\n"
        "  --lift-comments       annotate lifted instructions with guest addresses\n"
        "  --lift-report <N>     list the N most frequent unsupported opcodes (default 40)\n"
        "  --rebase <hexaddr>    load a DLL at this address (applies its relocations) before analysis/lifting\n"
        "  --lift-module <name>  lift a DLL as module <name> (e.g. cshell.dll): prefixed tables + recomp_module.c\n");
}

int main(int argc, char** argv) {
    if (argc < 2) { usage(); return 1; }
    std::string image = argv[1], annDir, csv, module = "LITHTECH";
    std::string outFile, disasmAt; bool doCfg = false, scanData = false, scanProl = false; int gapsN = 15, unresN = 25, liftRep = 40; std::string liftDir, whereAt; bool liftComments = false; bool showTables = false;
    bool showImports = false, showExports = false, dumpFuncs = false;
    std::string rebaseAt, liftModule;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--annotations") annDir = next();
        else if (a == "--module") module = next();
        else if (a == "--csv") csv = next();
        else if (a == "--imports") showImports = true;
        else if (a == "--exports") showExports = true;
        else if (a == "--dump-funcs") dumpFuncs = true;
        else if (a == "--out") outFile = next();
        else if (a == "--cfg") doCfg = true;
        else if (a == "--scan-data-ptrs") scanData = true;
        else if (a == "--scan-prologues") scanProl = true;
        else if (a == "--gaps") gapsN = std::atoi(next().c_str());
        else if (a == "--unresolved") unresN = std::atoi(next().c_str());
        else if (a == "--tables") showTables = true;
        else if (a == "--where") { whereAt = next(); doCfg = true; }
        else if (a == "--lift") { liftDir = next(); doCfg = true; }
        else if (a == "--lift-comments") liftComments = true;
        else if (a == "--lift-report") liftRep = std::atoi(next().c_str());
        else if (a == "--rebase") rebaseAt = next();
        else if (a == "--lift-module") liftModule = next();
        else if (a == "--disasm") { disasmAt = next(); doCfg = true; }
        else { usage(); return 1; }
    }

    if (!outFile.empty() && !std::freopen(outFile.c_str(), "w", stdout)) {
        std::fprintf(stderr, "error: cannot write %s\n", outFile.c_str()); return 2;
    }
    if (!annDir.empty() && !std::filesystem::is_directory(annDir)) {
        std::fprintf(stderr, "error: --annotations folder not found: %s\n", annDir.c_str()); return 2;
    }
    if (!csv.empty() && !std::filesystem::is_regular_file(csv)) {
        std::fprintf(stderr, "error: --csv file not found: %s\n", csv.c_str()); return 2;
    }
    PeImage pe; std::string err;
    if (!pe.load(image, err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 2; }
    if (!rebaseAt.empty() && !pe.rebase((uint32_t)std::strtoul(rebaseAt.c_str(), nullptr, 16), err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 2; }

    std::printf("image base   0x%08x\nentry point  0x%08x\nsize         0x%08x\nrelocs       %zu%s\n",
                pe.imageBase(), pe.entryPointVA(), pe.sizeOfImage(), pe.relocations().size(),
                pe.relocations().empty() ? " (stripped: must load at preferred base)" : "");
    std::puts("\nsections:");
    for (const auto& s : pe.sections())
        std::printf("  %-8s va=0x%08x vsize=0x%06x raw=0x%06x %s%s\n", s.name.c_str(), s.va, s.vsize,
                    s.rawSize, s.isCode() ? "X" : "-", s.isWritable() ? "W" : "-");
    std::printf("\nimports: %zu   exports: %zu\n", pe.imports().size(), pe.exports().size());

    if (showImports) {
        std::string last;
        for (const auto& im : pe.imports()) {
            if (im.dll != last) { std::printf("  [%s]\n", im.dll.c_str()); last = im.dll; }
            if (im.name.empty()) std::printf("    iat=0x%08x  #%u\n", im.iatVA, im.ordinal);
            else std::printf("    iat=0x%08x  %s\n", im.iatVA, im.name.c_str());
        }
    }
    if (showExports)
        for (const auto& e : pe.exports()) std::printf("  0x%08x  #%u  %s\n", e.va, e.ordinal, e.name.c_str());

    FuncList fl;
    size_t n = 0;
    if (!annDir.empty()) { n = fl.addFromAnnotations(annDir, module); std::printf("annotations: scanned %zu source files, %zu markers for module %s, +%zu functions\n", fl.filesScanned(), fl.markersSeen(), module.c_str(), n); }
    if (!csv.empty()) { n = fl.addFromCsv(csv); std::printf("csv:         +%zu functions\n", n); }
    for (const auto& e : pe.exports()) { FuncInfo f; f.va = e.va; f.name = e.name; f.source = "export"; fl.add(f); }
    fl.inferSizes(0x4000);

    size_t inCode = 0, outside = 0, stubs = 0; uint64_t bytes = 0;
    for (const auto& kv : fl.all()) {
        const FuncInfo& f = kv.second;
        if (const Section* sec = pe.sectionForVA(f.va); sec && sec->isCode()) {
            uint32_t span = sec->vsize ? sec->vsize : sec->rawSize;
            uint32_t room = sec->va + span - f.va;      // never count past the end of the section
            bytes += std::min(f.size, room);
            ++inCode;
        } else ++outside;
        stubs += f.stub;
        if (dumpFuncs) std::printf("  0x%08x  size~0x%04x  %s%s\n", f.va, f.size, f.name.c_str(), f.stub ? "  [STUB]" : "");
    }
    uint64_t codeBytes = 0;
    for (const auto& s : pe.sections()) if (s.isCode()) codeBytes += s.vsize ? s.vsize : s.rawSize;
    std::printf("\nfunction seeds: %zu total, %zu in code sections, %zu outside code (bad), %zu marked STUB\n",
                fl.all().size(), inCode, outside, stubs);
    std::printf("estimated code coverage: %.1f%% of %llu code bytes (rough; sizes are gap-based)\n",
                codeBytes ? 100.0 * (double)bytes / (double)codeBytes : 0.0, (unsigned long long)codeBytes);
    if (doCfg) {
        { FuncInfo e; e.va = pe.entryPointVA(); e.name = "_entry"; e.source = "entry"; fl.add(e); }   // the CRT startup is a function seed too
        DiscoveryOptions opt; opt.scanDataPtrs = scanData; opt.scanPrologues = scanProl;
        DiscoveryResult dr = discover(pe, fl, opt);

        size_t nSeed = 0, nCall = 0, nTail = 0, nData = 0, nImm = 0, nProl = 0;
        for (const auto& kv : dr.origin) {
            if (kv.second == "seed") ++nSeed; else if (kv.second == "call") ++nCall;
            else if (kv.second == "tail") ++nTail; else if (kv.second == "dataptr") ++nData; else if (kv.second == "immptr") ++nImm; else ++nProl;
        }
        size_t nInsn = 0, nBlk = 0, nTab = 0, nTabGuess = 0, nUnres = 0, nIndCall = 0, bad = 0;
        std::vector<std::pair<uint32_t, std::string>> errs;
        std::vector<uint32_t> unres;
        for (const auto& kv : dr.funcs) {
            const FuncCfg& f = kv.second;
            nInsn += f.insns.size(); nBlk += f.blocks.size(); nUnres += f.unresolvedJmps.size(); nIndCall += f.indirectCalls;
            for (const auto& jt : f.tables) { ++nTab; if (!jt.bounded) ++nTabGuess; }
            for (uint32_t u : f.unresolvedJmps) unres.push_back(u);
            if (!f.ok()) { ++bad; if (errs.size() < 25) errs.emplace_back(f.entry, f.errors.front()); }
        }
        std::printf("\n== control flow ==\n");
        std::printf("functions analyzed : %zu  (seed %zu, call %zu, tail jump %zu, data pointer %zu, immediate pointer %zu, prologue %zu)\n",
                    dr.funcs.size(), nSeed, nCall, nTail, nData, nImm, nProl);
        std::printf("instructions       : %zu in %zu basic blocks\n", nInsn, nBlk);
        std::printf("jump tables        : %zu resolved (%zu with guessed size), %zu indirect jmps unresolved\n", nTab, nTabGuess, nUnres);
        std::printf("indirect calls     : %zu    imports referenced: %zu of %zu\n", nIndCall, dr.importRefs.size(), pe.imports().size());
        std::printf("functions w/ errors: %zu\npointer candidates rejected: %zu\n", bad, dr.rejected.size());
        {
            std::string un;
            for (const auto& im : pe.imports()) if (!dr.importRefs.count(im.iatVA)) {
                char b[64]; std::snprintf(b, sizeof b, "%s ", im.name.empty() ? ("#" + std::to_string(im.ordinal)).c_str() : im.name.c_str()); un += b;
            }
            if (!un.empty()) std::printf("unreferenced imports: %s\n", un.c_str());
        }
        for (const auto& e : errs) std::printf("   0x%08x  %s\n", e.first, e.second.c_str());
        if (!unres.empty()) {
            std::map<std::string, size_t> shapes;
            for (const auto& kv : dr.funcs) for (const auto& n : kv.second.jmpNotes) ++shapes[n.second.first];
            std::printf("unresolved indirect jmps by operand shape:\n");
            for (const auto& sh : shapes) std::printf("   %4zu  %s\n", sh.second, sh.first.c_str());
            // Switch-like shapes first: vtable-forwarding thunks (jmp [reg+disp]) are expected and uninteresting.
            struct Row { int prio; uint32_t va, fn; std::string shape, ctx; };
            std::vector<Row> rows;
            for (const auto& kv : dr.funcs) for (const auto& n : kv.second.jmpNotes) {
                const std::string& sh = n.second.first;
                int prio = sh.find("idx*") != std::string::npos ? 0 : sh == "jmp reg" ? 1 : sh == "jmp [abs]" ? 2 : 3;
                rows.push_back({prio, n.first, kv.first, sh, n.second.second});
            }
            std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.prio != b.prio ? a.prio < b.prio : a.va < b.va; });
            for (int i = 0; i < unresN && i < (int)rows.size(); ++i)
                std::printf("   0x%08x in 0x%08x  %-24s %s\n", rows[i].va, rows[i].fn, rows[i].shape.c_str(), rows[i].ctx.c_str());
        }
        if (showTables) {
            std::printf("jump tables:\n");
            for (const auto& kv : dr.funcs) for (const auto& jt : kv.second.tables)
                std::printf("   jmp 0x%08x table 0x%08x  %3u entries (%zu targets)%s%s\n", jt.jmpVA, jt.tableVA, jt.count, jt.targets.size(),
                            jt.bounded ? "" : "  GUESSED", jt.indexTableVA ? "  two-level" : "");
        }
        uint64_t padBytes = 0, unexBytes = 0;
        std::vector<Gap> unex;
        for (const auto& g : dr.gaps) { if (g.padding) padBytes += g.size; else { unexBytes += g.size; unex.push_back(g); } }
        std::printf("\ncode bytes %llu: instructions %llu (%.1f%%), in-code data %llu, padding %llu, UNEXPLAINED %llu (%.1f%%) in %zu regions\n",
                    (unsigned long long)dr.codeBytes, (unsigned long long)dr.insnBytes, 100.0 * dr.insnBytes / std::max<uint64_t>(1, dr.codeBytes),
                    (unsigned long long)dr.dataBytes, (unsigned long long)padBytes, (unsigned long long)unexBytes,
                    100.0 * unexBytes / std::max<uint64_t>(1, dr.codeBytes), unex.size());
        std::sort(unex.begin(), unex.end(), [](const Gap& a, const Gap& b) { return a.size > b.size; });
        for (int i = 0; i < gapsN && i < (int)unex.size(); ++i) {
            std::printf("   gap 0x%08x  %6u bytes  :", unex[i].va, unex[i].size);
            for (uint32_t k = 0; k < 16 && k < unex[i].size; ++k) std::printf(" %02x", *pe.ptr(unex[i].va + k, 1));
            std::printf("\n");
        }

        if (!liftDir.empty()) {
            LiftOptions lo; lo.outDir = liftDir; lo.comments = liftComments; lo.module = liftModule;
            for (const auto& kv : fl.all()) if (!kv.second.name.empty()) lo.names[kv.first] = kv.second.name;
            LiftStats ls; std::string lerr;
            if (!liftProgram(pe, dr, lo, ls, lerr)) { std::fprintf(stderr, "lift error: %s\n", lerr.c_str()); return 3; }
            std::printf("\n== lift ==\nfunctions lifted    : %zu into %s\ninstructions lifted : %zu\n", ls.funcs, liftDir.c_str(), ls.insns);
            std::printf("unsupported insns   : %zu (in %zu functions)\n", ls.unsupportedInsns, ls.funcsWithUnsupported);
            std::printf("flag hand-overs     : %zu functions read flags at entry, %zu return flags to their caller\n", ls.flagsAtEntry, ls.flagsReturned);
            std::vector<std::pair<size_t, std::string>> us;
            for (const auto& kv : ls.unsupported) us.emplace_back(kv.second, kv.first);
            std::sort(us.rbegin(), us.rend());
            for (int i = 0; i < liftRep && i < (int)us.size(); ++i) std::printf("   %7zu  %s\n", us[i].first, us[i].second.c_str());
        }


        if (!whereAt.empty()) {
            uint32_t at = (uint32_t)std::strtoul(whereAt.c_str(), nullptr, 16);
            std::printf("\n== where 0x%08x ==\n", at);
            const Section* sc = pe.sectionForVA(at);
            std::printf("section: %s%s\n", sc ? sc->name.c_str() : "(none)", sc && sc->isCode() ? " (code)" : "");
            std::printf("function entry: %s", dr.funcs.count(at) ? "YES" : "no");
            if (dr.funcs.count(at)) std::printf("  (found via: %s)", dr.origin.count(at) ? dr.origin.at(at).c_str() : "?");
            std::printf("\n");
            if (dr.rejected.count(at)) std::printf("rejected as an entry candidate: %s\n", dr.rejected.at(at).c_str());
            auto up = dr.funcs.upper_bound(at);
            if (up != dr.funcs.begin()) { --up; std::printf("nearest function entry at or below: 0x%08x (%u bytes before)\n", up->first, at - up->first); }
            bool covered = false;
            for (const auto& fk : dr.funcs) {
                auto it = fk.second.insns.upper_bound(at);
                if (it == fk.second.insns.begin()) continue;
                --it;
                if (at < it->first + it->second.len) {
                    covered = true;
                    std::printf("covered by function 0x%08x: instruction at 0x%08x, length %u -> %s\n", fk.first, it->first, it->second.len,
                                it->first == at ? "exact instruction boundary" : "MID-INSTRUCTION");
                }
            }
            if (!covered) std::printf("not covered by any recovered function\n");
            std::printf("bytes:");
            for (uint32_t k = 0; k < 32; ++k) if (const uint8_t* p = pe.ptr(at + k, 1)) std::printf(" %02x", *p);
            std::printf("\ndecode:\n");
            uint32_t va = at;
            for (int i = 0; i < 8; ++i) {
                const uint8_t* p = pe.ptr(va, 1); Insn in;
                if (!p || !decode(p, pe.sizeOfImage() - (va - pe.imageBase()), va, in)) { std::printf("  %08x: undecodable\\n", va); break; }
                std::printf("  %08x: opcode=%x flow=%d target=%08x len=%u\n", va, in.opcode, (int)in.flow, in.target, in.len);
                va += in.len;
                if (in.flow == Flow::Ret || in.flow == Flow::Jmp || in.flow == Flow::JmpInd || in.flow == Flow::Stop) break;
            }
            std::printf("references:\n");
            int shown = 0;
            for (const auto& fk : dr.funcs)
                for (const auto& ik : fk.second.insns) {
                    const Insn& in = ik.second;
                    bool hit = ((in.flow == Flow::Call || in.flow == Flow::Jmp || in.flow == Flow::Jcc || in.flow == Flow::Loop) && in.target == at) ||
                               (in.immSize == 4 && (uint32_t)in.imm == at) || (in.dispSize == 4 && (uint32_t)in.disp == at);
                    if (hit && shown++ < 25) std::printf("  code: instruction 0x%08x in function 0x%08x (opcode %x)\n", ik.first, fk.first, in.opcode);
                }
            for (const auto& s2 : pe.sections()) {
                if (s2.isCode()) continue;
                uint32_t span = s2.vsize ? s2.vsize : s2.rawSize;
                for (uint32_t off = 0; off + 4 <= span; off += 4)
                    if (pe.read32(s2.va + off) == at && shown++ < 25) std::printf("  data: dword at 0x%08x (%s)\n", s2.va + off, s2.name.c_str());
            }
            if (!shown) std::printf("  none found\n");
        }

        if (!disasmAt.empty()) {
            uint32_t at = (uint32_t)std::strtoul(disasmAt.c_str(), nullptr, 16);
            auto it = dr.funcs.find(at);
            if (it == dr.funcs.end()) { std::printf("\nno function analyzed at 0x%08x\n", at); }
            else {
                const FuncCfg& f = it->second;
                std::printf("\n== function 0x%08x (%zu blocks, %zu insns) ==\n", at, f.blocks.size(), f.insns.size());
                static const char* fn[] = {"", "call", "call*", "jmp", "jmp*", "jcc", "loop", "ret", "stop", "?"};
                for (const auto& bk : f.blocks) {
                    std::printf("block 0x%08x..0x%08x ->", bk.second.start, bk.second.end);
                    for (uint32_t t : bk.second.succ) std::printf(" 0x%08x", t);
                    std::printf("\n");
                    for (auto i = f.insns.find(bk.first); i != f.insns.end() && i->first < bk.second.end; ++i) {
                        std::printf("  %08x: ", i->first);
                        for (uint32_t k = 0; k < i->second.len; ++k) std::printf("%02x ", *pe.ptr(i->first + k, 1));
                        for (uint32_t k = i->second.len; k < 9; ++k) std::printf("   ");
                        std::printf(" op=%x %s", i->second.opcode, fn[(int)i->second.flow]);
                        if (i->second.flow == Flow::Call || i->second.flow == Flow::Jmp || i->second.flow == Flow::Jcc || i->second.flow == Flow::Loop)
                            std::printf(" 0x%08x", i->second.target);
                        std::printf("\n");
                    }
                }
                for (const auto& jt : f.tables) {
                    std::printf("jump table @0x%08x: %u entries%s%s\n", jt.tableVA, jt.count, jt.bounded ? "" : " (SIZE GUESSED)",
                                jt.indexTableVA ? " (two-level)" : "");
                }
            }
        }
    }
    return 0;
}
