#include "amiibo_import.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#if defined(__ANDROID__)
#include <android/api-level.h>
#endif

#include "amiibo_decode.h"

namespace nx::amiibo {

namespace {

int rename_new(const char* from, const char* to) {
#if defined(__ANDROID__)
    // Bionic has renameat2 from Android 11; before, the system may end an app that makes a call bionic does not have.
    if (android_get_device_api_level() < 30) return errno = ENOSYS, -1;
#endif
#if defined(SYS_renameat2)
    return int(syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 1u /* RENAME_NOREPLACE */));
#else
    return errno = ENOSYS, -1;
#endif
}

// `from` becomes `to`, which must not exist: 0, or an errno (EEXIST: it does).
int publish(const std::string& from, const std::string& to) {
    if (import_rename_new(from.c_str(), to.c_str()) == 0) return 0;
    if (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP && errno != EOPNOTSUPP) return errno;
    // Without it: the name is taken by creating it, which fails if it exists, and the rename then replaces that empty
    // file of ours, in one step too. The app ended between the two, or an unlink that fails below, leaves that empty
    // file there: it is no Amiibo, and the next import of that name takes another one. The player can delete it.
    const int fd = open(to.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0660);
    if (fd < 0) return errno;
    close(fd);
    if (import_rename(from.c_str(), to.c_str()) == 0) return 0;
    const int error = errno;
    struct stat st {};
    if (lstat(to.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 0) unlink(to.c_str());
    return error;
}

// `data` in a new file, on the disk: 0, or an errno (the file is then gone).
int write_new(const std::string& path, const std::vector<uint8_t>& data) {
    const int fd = open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0660);
    if (fd < 0) return errno;
    int error = 0;
    for (size_t at = 0; at < data.size() && !error;) {
        const ssize_t n = write(fd, data.data() + at, data.size() - at);
        if (n > 0) at += size_t(n);
        else if (n == 0 || errno != EINTR) error = n == 0 ? EIO : errno;
    }
    if (!error && fsync(fd) != 0 && errno != EINVAL) error = errno;
    if (close(fd) != 0 && !error) error = errno;
    if (error) unlink(path.c_str());
    return error;
}

bool same_file(const std::string& path, const struct stat& st, const std::vector<uint8_t>& data) {
    if (!S_ISREG(st.st_mode) || size_t(st.st_size) != data.size()) return false;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> there(data.size() + 1);
    const size_t n = std::fread(there.data(), 1, there.size(), f);
    std::fclose(f);
    return n == data.size() && std::memcmp(there.data(), data.data(), n) == 0;
}

// A provider's name for the file as one that any file system takes (memory cards are exFAT), never a path.
std::string clean_name(const std::string& given) {
    std::string name = given.substr(given.find_last_of('/') + 1);  // npos + 1 is 0
    for (char& c : name)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f || std::strchr("\\:*?\"<>|", c)) c = '_';
    name.erase(0, name.find_first_not_of(". "));  // none: all of it
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    return name.empty() ? "amiibo.bin" : name;
}

// The k-th name to try: "01.bin", "01 (2).bin"... A long one is cut (255 bytes at most) between UTF-8 characters.
std::string numbered(const std::string& name, int k) {
    const size_t dot = name.find_last_of('.');
    std::string stem = name, ext;
    if (dot != std::string::npos && dot > 0 && name.size() - dot <= 16) stem = name.substr(0, dot), ext = name.substr(dot);
    if (stem.size() > 200) {
        size_t at = 200;
        while (at && (static_cast<unsigned char>(stem[at]) & 0xc0) == 0x80) at--;
        stem.resize(at);
    }
    return stem + (k > 1 ? " (" + std::to_string(k) + ")" : "") + ext;
}

bool make_dir(const std::string& dir) {
    struct stat st {};
    if (stat(dir.c_str(), &st) == 0) return S_ISDIR(st.st_mode) || (errno = ENOTDIR, false);
    return mkdir(dir.c_str(), 0770) == 0;
}

// The file in `dir`, or "" with the reason.
std::string import_into(const std::string& dir, const std::vector<uint8_t>& data, const std::string& name,
                        std::string& why) {
    if (!make_dir(dir)) return why = "cannot create " + dir + ": " + std::strerror(errno), std::string();
    const std::string temp = dir + "/.acnh-import.tmp";
    unlink(temp.c_str());  // one the app was ended over
    bool written = false;
    for (int k = 1; k < 1000; k++) {
        const std::string path = dir + "/" + numbered(name, k);
        struct stat st {};
        if (lstat(path.c_str(), &st) == 0) {
            if (!same_file(path, st, data)) continue;
            if (written) unlink(temp.c_str());
            return path;
        }
        int error = errno == ENOENT ? 0 : errno;
        if (!error && !written) error = write_new(temp, data), written = !error;
        if (!error) error = publish(temp, path);
        if (!error) return path;
        if (error == EEXIST) {  // taken meanwhile: the same name again, now as one that exists
            if (lstat(path.c_str(), &st) == 0 && same_file(path, st, data)) return unlink(temp.c_str()), path;
            continue;
        }
        if (written) unlink(temp.c_str());
        return why = "cannot write " + path + ": " + std::strerror(error), std::string();
    }
    if (written) unlink(temp.c_str());
    return why = "too many files named " + name + " in " + dir, std::string();
}

}  // namespace

int (*import_rename_new)(const char*, const char*) = rename_new;
int (*import_rename)(const char*, const char*) = [](const char* from, const char* to) { return std::rename(from, to); };

std::string import_dump(const std::vector<uint8_t>& data, const std::string& name, const std::vector<std::string>& dirs,
                        std::string* why) {
    std::string reason;
    DecodedTag tag;
    if (decode_tag_dump(data.data(), data.size(), tag, &reason)) {
        for (const std::string& dir : dirs)
            if (std::string path = import_into(dir, data, clean_name(name), reason); !path.empty()) return path;
    }
    if (why) *why = reason;
    return {};
}

}  // namespace nx::amiibo
