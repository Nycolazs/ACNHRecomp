// An Amiibo dump the player picked, put in the folder where they are kept (Android: the picked file is only an address
// the picker's activity may read, so the game needs a copy; the desktop hosts open the picked file itself). POSIX.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nx::amiibo {

// `data` as a file named after `name` ("": amiibo.bin) in the first of `dirs` that can be written; its path, or "" with
// the reason in `why`. Only a dump that loads (decode_tag_dump) is written. Nothing there is ever replaced or removed: a
// name taken by the same bytes is that file, which is the answer, and another takes " (2)", " (3)"... The file appears
// whole, or not at all.
std::string import_dump(const std::vector<uint8_t>& data, const std::string& name, const std::vector<std::string>& dirs,
                        std::string* why);

// The system calls that give the written file its name (0, or -1 with errno), for the tests to fail. The first refuses
// to replace a file (renameat2's RENAME_NOREPLACE); some kernels and file systems do not have it (EINVAL, ENOSYS).
extern int (*import_rename_new)(const char* from, const char* to);
extern int (*import_rename)(const char* from, const char* to);

}  // namespace nx::amiibo
