// recomp/clobbers.py: which callee-saved registers each function may leave changed, decided on its code. regcache
// reloads such a register after a call only when the callee is one of them.
#pragma once
#include <cstdint>
#include <unordered_map>

#include "analysis.h"

namespace rc {

// Sets are masks: bit n for xn (31: SP), bit 32 + n for vn. KEPT: x19-x29, SP, v8-v15.
constexpr uint64_t KEPT = 0x3FF80000ull | 1ull << 31 | 0xFFull << 40;

using Clobbers = std::unordered_map<uint64_t, uint64_t>;  // function start -> mask, those that may change any

// The registers of KEPT the instruction may write, base register updates included. gp: the general registers meant
// instead of x19-x29 (jumptables.cpp: all).
uint64_t writes(uint32_t w, uint64_t gp = 0x3FF80000);

// extra: masks to add to the calls' (the other body of a --variant function)
Clobbers analyze_clobbers(const Analysis& an, const Clobbers& extra = {});

}  // namespace rc
