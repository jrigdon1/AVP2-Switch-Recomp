// x86 -> C lifter. Consumes the recovered CFGs and emits one C function per guest function.
#pragma once
#include "cfg.h"
#include <map>
#include <string>

namespace recomp {

struct LiftOptions {
    std::string outDir;
    size_t funcsPerFile = 120;
    bool comments = false;      // annotate every lifted instruction with its guest address
    std::map<uint32_t, std::string> names;   // function names (decomp symbols) for runtime diagnostics
    // Empty for the main executable (tables rt_funcs/rt_imports/rt_func_names). For a DLL: its file name
    // (e.g. "cshell.dll"); tables get a C prefix derived from it and recomp_module.c registers the module
    // with the runtime, which then maps the DLL at the address it was lifted for.
    std::string module;
};

struct LiftStats {
    size_t funcs = 0, insns = 0, unsupportedInsns = 0, funcsWithUnsupported = 0, flagsAtEntry = 0, flagsReturned = 0;
    std::map<std::string, size_t> unsupported;   // opcode key -> count
};

bool liftProgram(const PeImage& pe, const DiscoveryResult& dr, const LiftOptions& opt, LiftStats& st, std::string& err);

} // namespace recomp
