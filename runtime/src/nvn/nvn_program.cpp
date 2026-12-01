// NVN programs (docs/NVN.md, N5): the shader stages the game binds. Each stage arrives as Maxwell code at a GPU
// address in one of its memory pools, plus the NVN control section (docs/nvn/SHADERS.md). The code was translated
// to SPIR-V offline (docs/nvn/TRANSLATOR.md); nvn_shaders.cpp finds each stage's by the hash of its code block.
//
// nvnProgramSetShaders(NVNprogram*, int count, const NVNshaderData*): {NVNbufferAddress code; const void* control}
// per stage (0x10 bytes); the Ext variant's entries have a third, zero word (0x18 bytes).
#include <atomic>
#include <cstdlib>
#include <string>
#include <vector>

#include "nvn.h"
#include "nvn_pipeline.h"
#include "nvn_shaders.h"

namespace nx::nvn {

namespace {

struct Program : Object {
    std::vector<const ShaderInfo*> shaders;  // a stage with no translation is left out (and logged once)
    uint32_t missing = 0;                    // stages left out: draws with it lose them (a fragment: depth only)
    std::atomic<bool> bound{false};          // pipeline_program_bound was told
};

void ProgramInitialize(CPU& c) {  // NVNboolean (NVNprogram*, NVNdevice*)
    make<Program>(c.x[0]);
    c.x[0] = 1;
}

void ProgramFinalize(CPU& c) { destroy(c.x[0]); }

void set_shaders(CPU& c, size_t stride) {
    std::vector<const ShaderInfo*> shaders;
    uint32_t missing = 0;
    for (int k = 0; k < int(c.x[1]); k++) {
        auto [code, control] = *as<ShaderData>(c.x[2] + uint64_t(k) * stride);
        uint64_t offset = 0;
        MemoryPool* pool = pool_at_gpu(code, &offset);
        if (!pool || !control) {
            log("nvn: program %llx stage %d: code %llx control %llx not found", (unsigned long long)c.x[0], k,
                (unsigned long long)code, (unsigned long long)control);
            missing++;
            continue;
        }
        if (const ShaderInfo* s = shader_for(pool->memory + offset, control)) shaders.push_back(s);
        else missing++;
    }
    static const bool trace = std::getenv("NX_TRACE_PROGRAMS") != nullptr;  // each program's stages when set
    if (trace) {
        std::string line;
        for (const ShaderInfo* s : shaders) line += " " + s->hash;
        log("nvn: program %llx set:%s", (unsigned long long)c.x[0], line.c_str());
    }
    if (auto* p = get<Program>(c.x[0])) {
        // Compute shaders (27 here, ~200 ms each the first time) are built as soon as the game has them.
        const bool compute = !shaders.empty() && shaders[0]->stage == ShaderStage::Compute;
        if (compute) pipeline_program_bound(shaders);
        p->shaders = std::move(shaders), p->missing = missing, p->bound = compute;
    }
    c.x[0] = 1;
}

void ProgramSetShaders(CPU& c) { set_shaders(c, 0x10); }
void ProgramSetShadersExt(CPU& c) { set_shaders(c, 0x18); }

}  // namespace

const std::vector<const ShaderInfo*>* program_shaders(uint64_t program) {
    auto* p = get<Program>(program);
    return p ? &p->shaders : nullptr;
}

void program_bound(uint64_t program) {
    auto* p = get<Program>(program);
    if (p && !p->bound.exchange(true, std::memory_order_relaxed)) pipeline_program_bound(p->shaders);
}

uint32_t program_missing_stages(uint64_t program) {
    auto* p = get<Program>(program);
    return p ? p->missing : 0;
}

NX_HLE("nvnProgramInitialize", ProgramInitialize);
NX_HLE("nvnProgramFinalize", ProgramFinalize);
NX_HLE("nvnProgramSetShaders", ProgramSetShaders);
NX_HLE("nvnProgramSetShadersExt", ProgramSetShadersExt);

}  // namespace nx::nvn
