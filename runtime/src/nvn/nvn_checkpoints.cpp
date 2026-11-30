// Where the GPU was when it hung (NX_GPU_CHECKPOINTS=1; off by default: the barriers keep the GPU from overlapping
// passes). The hang report names the programs of whole submits (hang_note, nvn_vk.cpp), ~90 of them in an ACNH frame,
// and is no help when no single shader is to blame (the Adreno 642L and 644 with Turnip). Here the command buffers get
// a mark at each part's start and end, each render pass's and each dispatch's: a 4-byte copy into host-visible memory
// once everything before it has finished. When the GPU hangs, the first mark that was not written says which work did
// not finish: the report names the marks around it, with the passes' targets and the programs drawn in them.
//
// Not in the parallel replay's workers (NX_PARALLEL_REPLAY).
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include "nvn_shaders.h"
#include "nvn_vk.h"

namespace nx::nvn {

using namespace nx::vk;

namespace {

constexpr uint32_t kMarks = 4096;  // a few frames' worth: a slot is reused long after the GPU is done with it

struct Mark {
    uint64_t id = 0;  // 1...; 0: never used
    std::string what;  // the work after this mark
    struct Program {
        const ShaderInfo *vs, *fs;
        uint32_t times;  // in a row
    };
    std::vector<Program> programs;  // drawn after it, in order; a repeated draw state (the fast path) only once
};

std::mutex g_lock;
Mark g_marks[kMarks];
uint64_t g_next = 1;
VkBuffer g_buffer = VK_NULL_HANDLE;  // kMarks words, then one that holds 1 (the copies' source)
volatile uint32_t* g_words = nullptr;

bool init() {
    static const bool ok = [] {
        VkDevice d = vk_device();
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = (kMarks + 1) * 4;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (p_vkCreateBuffer(d, &bi, nullptr, &g_buffer) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        p_vkGetBufferMemoryRequirements(d, g_buffer, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex =
            memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void* p = nullptr;
        if (p_vkAllocateMemory(d, &ai, nullptr, &memory) != VK_SUCCESS ||
            p_vkBindBufferMemory(d, g_buffer, memory, 0) != VK_SUCCESS ||
            p_vkMapMemory(d, memory, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS)
            return false;
        g_words = static_cast<volatile uint32_t*>(p);
        for (uint32_t k = 0; k < kMarks; k++) g_words[k] = 0;
        g_words[kMarks] = 1;
        return true;
    }();
    static bool logged = false;
    if (!logged) {
        logged = true;
        log("nvn/vk: GPU checkpoints %s (NX_GPU_CHECKPOINTS)", ok ? "on" : "off: no memory for them");
    }
    return ok;
}

}  // namespace

bool gpu_checkpoints_on() {
    static const bool on = [] {
        const char* e = std::getenv("NX_GPU_CHECKPOINTS");
        return e && std::atoi(e) != 0;
    }();
    return on;
}

void gpu_checkpoint(VkCommandBuffer cb, const char* format, ...) {
    if (!gpu_checkpoints_on() || !cb || (*t_parallel_worker)) return;
    char what[160];
    va_list args;
    va_start(args, format);
    std::vsnprintf(what, sizeof what, format, args);
    va_end(args);
    uint32_t at;
    {
        std::lock_guard lk(g_lock);
        if (!init()) return;
        at = uint32_t(g_next % kMarks);
        Mark& m = g_marks[at];
        m.id = g_next++, m.what = what, m.programs.clear();
        g_words[at] = 0;
    }
    VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0,
                           nullptr, 0, nullptr);
    VkBufferCopy copy{kMarks * 4ull, at * 4ull, 4};
    p_vkCmdCopyBuffer(cb, g_buffer, g_buffer, 1, &copy);
    VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    after.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after, 0, nullptr, 0,
                           nullptr);
}

void gpu_checkpoint_draw(const ShaderInfo* vs, const ShaderInfo* fs) {
    if (!gpu_checkpoints_on() || (*t_parallel_worker)) return;
    std::lock_guard lk(g_lock);
    if (g_next == 1) return;
    std::vector<Mark::Program>& v = g_marks[(g_next - 1) % kMarks].programs;
    if (!v.empty() && v.back().vs == vs && v.back().fs == fs) v.back().times++;
    else if (v.size() < 1024) v.push_back({vs, fs, 1});
}

void gpu_checkpoints_report() {
    if (!gpu_checkpoints_on()) return;
    std::lock_guard lk(g_lock);
    if (!g_words || g_next == 1) return;
    const uint64_t first = g_next > kMarks ? g_next - kMarks : 1;
    uint64_t reached = 0;  // the last mark the GPU wrote; 0: none of them
    for (uint64_t id = first; id < g_next; id++)
        if (g_words[id % kMarks]) reached = id;
    if (reached + 1 == g_next) {
        log("nvn/vk: checkpoints: the GPU finished all the marked work (%llu marks): the hang came after it",
            (unsigned long long)reached);
        return;
    }
    if (!reached) {
        log("nvn/vk: checkpoints: none of the last %llu marks was written (the driver may drop them with the device)",
            (unsigned long long)(g_next - first));
        return;
    }
    log("nvn/vk: checkpoints: the GPU passed mark %llu and not %llu (%llu recorded): it hung in \"%s\"",
        (unsigned long long)reached, (unsigned long long)(reached + 1), (unsigned long long)(g_next - 1),
        g_marks[reached % kMarks].what.c_str());
    for (uint64_t id = std::max(first, reached > 3 ? reached - 3 : 1); id < std::min(g_next, reached + 4); id++) {
        const Mark& m = g_marks[id % kMarks];
        log("nvn/vk: checkpoints: mark %llu (%s): %s", (unsigned long long)id,
            id < reached ? "done" : id == reached ? "HUNG" : "not reached", m.what.c_str());
        // The programs, 8 to a line (a log line is cut at ~1 KB): vertex/fragment shader, xN when drawn N times in a row
        std::string line;
        size_t n = 0;
        for (const Mark::Program& p : m.programs) {
            line += " " + (p.vs ? p.vs->hash : std::string("-")) + "/" + (p.fs ? p.fs->hash : std::string("-"));
            if (p.times > 1) line += "x" + std::to_string(p.times);
            if (++n % 8 == 0 || n == m.programs.size()) {
                log("nvn/vk: checkpoints:   programs%s", line.c_str());
                line.clear();
            }
        }
    }
}

}  // namespace nx::nvn
