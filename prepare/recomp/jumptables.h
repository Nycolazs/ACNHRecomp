// recomp/jumptables.py: which addresses the br of a compressed clang jump table can go to, by reaching definitions.
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "analysis.h"

namespace rc {

constexpr int64_t MAX_ENTRIES = 256;  // how many entries are read when nothing says how many there are

// (targets, misses) of the table at `table`; count: how many entries it has, -1 when that is not known
std::pair<std::vector<uint64_t>, int> read_entries(const Analysis& an, const Function& f, int64_t table, int64_t anchor, int size,
                                                   bool is_signed, int shift, int64_t count, int64_t limit = MAX_ENTRIES);

struct TableTargets {
    std::map<uint64_t, std::set<uint64_t>> found, windows;  // br -> targets, its window
    // br -> how many targets it can have, of the tables whose address is not known and that can have too many
    std::map<uint64_t, size_t> wide;
};

// What the tables of f's brs can give, with the targets found so far (an.jump_tables, an.jump_windows) and the other
// entries in f (roots)
TableTargets resolve_tables(const Analysis& an, const Function& f, const std::vector<uint64_t>& brs, std::set<uint64_t> roots,
                            const std::vector<uint32_t>& words, uint64_t t0);

// Whether the code before the br (of the function from start) adds its address up as jump tables do
bool looks_like_table(uint64_t br, uint64_t start, const std::vector<uint32_t>& words, uint64_t t0);

}  // namespace rc
