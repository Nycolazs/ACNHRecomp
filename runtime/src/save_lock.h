// user/save.lock: the launcher's work on the saves and a running game keep out of each other's way, also between
// programs. The system lets go of the lock when its program ends, however it ends.
#pragma once

#include <cstdint>
#include <string>

namespace nx {

class SaveLock {
public:
    enum class Result {
        Held,
        Busy,         // another program has it
        Unsupported,  // this folder can't have locks (some network and card file systems), or can't be written at all
        Failed,       // it should work, but didn't (error()): not known to be alone
    };
    SaveLock() = default;
    SaveLock(const SaveLock&) = delete;
    SaveLock& operator=(const SaveLock&) = delete;
    ~SaveLock() { release(); }

    // Games share it; the launcher's work needs it alone. Waits up to `wait_ms` for others to let go. A second lock in
    // the same program counts as another's.
    Result take(const std::string& data_root, bool shared, int wait_ms);
    void release();
    const std::string& error() const { return error_; }  // after Failed

private:
    intptr_t handle_ = -1;
    std::string error_;
};

}  // namespace nx
