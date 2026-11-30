// Controller vibration on Android (plat::rumble): the motors of the controller the player used last (android.view.
// InputDevice), never the phone's own. The game sends values all the time and from its own threads, and every change
// to a motor is a call to a system service: rumble() only keeps the newest value, and one thread, attached to Java for
// as long as it lives, plays it. A value like the one playing costs nothing; an effect lasts kEffectMs and is renewed
// while the values go on, so none outlives the app by more than that.
#include <android/api-level.h>
#include <jni.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <thread>

#include <nx/runtime.h>

#include "platform.h"
#include "platform_android.h"

namespace nx::plat {

namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr jlong kEffectMs = 1000;
constexpr milliseconds kRenew{800};
constexpr milliseconds kHold{100};   // a value lasts at least this: the next one comes a frame later, at 20 fps too
constexpr milliseconds kApart{30};   // between two starts; a stop does not wait
constexpr milliseconds kBurst{4};    // the game sends its left and right sides one after the other: the stronger counts
constexpr int kSame = 8;             // of 255: not worth a call
constexpr int kFullOnly = 40;        // of 255: motors without amplitude control stay off below it

struct Level {
    int low = 0, high = 0;  // 0..255
    bool on() const { return low || high; }
    bool like(const Level& o) const {
        return on() == o.on() && std::abs(low - o.low) < kSame && std::abs(high - o.high) < kSame;
    }
};

struct State {
    std::mutex lock;
    std::condition_variable wake;
    Level level;
    Clock::time_point until, burst;
    int32_t device = -1;  // the last one used; -1: touch, or none
    int32_t mute = -1;    // the one found to have no motor
    // The app is in front when both are. They start true: android_main may have let the first RESUME and
    // GAINED_FOCUS pass before it handles commands.
    bool focused = true, resumed = true;
    bool started = false;

    Level wanted(Clock::time_point now) const {
        return focused && resumed && device >= 0 && device != mute && now < until ? level : Level{};
    }
};

State& state() {  // never freed: the thread outlives static destruction
    static State* s = new State;
    return *s;
}

// Everything below runs on the rumble thread.
struct Motors {
    JNIEnv* env;
    bool ready = false;
    jclass device_c = nullptr, effect_c = nullptr, combined_c = nullptr;
    jmethodID get_device = nullptr, sources = nullptr, is_virtual = nullptr, device_vibrator = nullptr;
    jmethodID has_vibrator = nullptr, has_amplitude = nullptr, vibrate = nullptr, cancel = nullptr, one_shot = nullptr;
    // API 31+
    jmethodID device_manager = nullptr, vibrator_ids = nullptr, manager_vibrator = nullptr, vibrate_all = nullptr;
    jmethodID cancel_all = nullptr, start_parallel = nullptr, add_vibrator = nullptr, combine = nullptr;
    // The controller: its Vibrator, or its VibratorManager when it has two motors.
    int32_t id = -1;
    jobject target = nullptr;
    bool two = false, amplitude = false;
    jint ids[2] = {};

    explicit Motors(JNIEnv* e) : env(e) {
        if (env->PushLocalFrame(16) != JNI_OK) {
            ok();
            return;
        }
        ready = find();
        env->PopLocalFrame(nullptr);
    }

    ~Motors() {
        drop();
        for (jclass c : {device_c, effect_c, combined_c})
            if (c) env->DeleteGlobalRef(c);
    }

    Motors(const Motors&) = delete;
    Motors& operator=(const Motors&) = delete;

    bool ok() {  // no exception pending (one that was is cleared)
        if (!env->ExceptionCheck()) return true;
        env->ExceptionClear();
        return false;
    }

    jclass find_class(const char* name) {
        jclass c = env->FindClass(name);
        return ok() ? c : nullptr;
    }

    jmethodID method(jclass c, const char* name, const char* sig) {
        jmethodID m = c ? env->GetMethodID(c, name, sig) : nullptr;
        return ok() ? m : nullptr;
    }

    jmethodID static_method(jclass c, const char* name, const char* sig) {
        jmethodID m = c ? env->GetStaticMethodID(c, name, sig) : nullptr;
        return ok() ? m : nullptr;
    }

    jclass keep(jclass c) { return c ? static_cast<jclass>(env->NewGlobalRef(c)) : nullptr; }

    bool find() {
        device_c = keep(find_class("android/view/InputDevice"));
        effect_c = keep(find_class("android/os/VibrationEffect"));
        jclass vibrator = find_class("android/os/Vibrator");
        get_device = static_method(device_c, "getDevice", "(I)Landroid/view/InputDevice;");
        sources = method(device_c, "getSources", "()I");
        is_virtual = method(device_c, "isVirtual", "()Z");
        device_vibrator = method(device_c, "getVibrator", "()Landroid/os/Vibrator;");
        has_vibrator = method(vibrator, "hasVibrator", "()Z");
        has_amplitude = method(vibrator, "hasAmplitudeControl", "()Z");
        vibrate = method(vibrator, "vibrate", "(Landroid/os/VibrationEffect;)V");
        cancel = method(vibrator, "cancel", "()V");
        one_shot = static_method(effect_c, "createOneShot", "(JI)Landroid/os/VibrationEffect;");
        if (!get_device || !sources || !is_virtual || !device_vibrator || !has_vibrator || !has_amplitude || !vibrate ||
            !cancel || !one_shot)
            return false;
        if (android_get_device_api_level() < 31) return true;
        jclass manager = find_class("android/os/VibratorManager");
        jclass parallel = find_class("android/os/CombinedVibration$ParallelCombination");
        combined_c = keep(find_class("android/os/CombinedVibration"));
        vibrator_ids = method(manager, "getVibratorIds", "()[I");
        manager_vibrator = method(manager, "getVibrator", "(I)Landroid/os/Vibrator;");
        vibrate_all = method(manager, "vibrate", "(Landroid/os/CombinedVibration;)V");
        cancel_all = method(manager, "cancel", "()V");
        start_parallel =
            static_method(combined_c, "startParallel", "()Landroid/os/CombinedVibration$ParallelCombination;");
        add_vibrator = method(parallel, "addVibrator",
                              "(ILandroid/os/VibrationEffect;)Landroid/os/CombinedVibration$ParallelCombination;");
        combine = method(parallel, "combine", "()Landroid/os/CombinedVibration;");
        if (vibrator_ids && manager_vibrator && vibrate_all && cancel_all && start_parallel && add_vibrator && combine)
            device_manager = method(device_c, "getVibratorManager", "()Landroid/os/VibratorManager;");
        return true;  // else getVibrator alone
    }

    void drop() {
        if (target) env->DeleteGlobalRef(target);
        target = nullptr, id = -1, two = amplitude = false;
    }

    // The motors of `dev` (a local reference to the InputDevice `device`); none leaves `target` null.
    void open(jobject dev, int32_t device) {
        drop();
        id = device;
        const jint src = env->CallIntMethod(dev, sources);
        if (!ok()) return;
        const bool virt = env->CallBooleanMethod(dev, is_virtual);
        // SOURCE_GAMEPAD / SOURCE_JOYSTICK, as the controllers platform_android.cpp looks for
        if (!ok() || virt || ((src & 0x401) != 0x401 && (src & 0x1000010) != 0x1000010)) return;

        jobject vibrator = nullptr, manager = nullptr;
        jsize count = 0;
        if (device_manager) {  // API 31+
            manager = env->CallObjectMethod(dev, device_manager);
            if (!ok() || !manager) return;
            auto list = static_cast<jintArray>(env->CallObjectMethod(manager, vibrator_ids));
            if (!ok() || !list) return;
            count = env->GetArrayLength(list);
            if (count < 1) return;
            env->GetIntArrayRegion(list, 0, std::min<jsize>(count, 2), ids);
            if (!ok()) return;
            vibrator = env->CallObjectMethod(manager, manager_vibrator, ids[0]);
        } else {
            vibrator = env->CallObjectMethod(dev, device_vibrator);
        }
        if (!ok() || !vibrator) return;
        const bool has = env->CallBooleanMethod(vibrator, has_vibrator);
        if (!ok() || !has) return;
        const bool amp = env->CallBooleanMethod(vibrator, has_amplitude);
        amplitude = ok() && amp;
        two = count >= 2;
        target = env->NewGlobalRef(two ? manager : vibrator);
    }

    jobject effect(int level) {  // -1: VibrationEffect.DEFAULT_AMPLITUDE
        jobject e = env->CallStaticObjectMethod(effect_c, one_shot, kEffectMs,
                                                jint(amplitude ? std::clamp(level, 1, 255) : -1));
        return ok() ? e : nullptr;
    }

    void stop() {
        if (!target) return;
        env->CallVoidMethod(target, two ? cancel_all : cancel);
        ok();
    }

    enum class Played { Yes, Gone, NoMotor };

    Played play_level(int32_t device, const Level& l) {
        jobject dev = env->CallStaticObjectMethod(device_c, get_device, jint(device));
        if (!ok() || !dev) return Played::Gone;
        if (id != device) {
            open(dev, device);
            log("input: controller %d: %s", int(device),
                !target ? "no vibration"
                : two   ? (amplitude ? "vibration, two motors" : "vibration, two motors, on or off")
                        : (amplitude ? "vibration, one motor" : "vibration, one motor, on or off"));
        }
        if (!target) return Played::NoMotor;

        const int strongest = std::max(l.low, l.high);
        if (!amplitude && strongest < kFullOnly) {
            stop();
            return Played::Yes;
        }

        if (!two) {
            if (jobject e = effect(strongest)) env->CallVoidMethod(target, vibrate, e);
            return ok() ? Played::Yes : Played::NoMotor;
        }

        // The first motor is the low (strong) one, the second the high one, as SDL takes them.
        jobject parallel = env->CallStaticObjectMethod(combined_c, start_parallel);
        if (!ok() || !parallel) return Played::NoMotor;
        for (int k = 0; k < 2; k++) {
            jobject e = effect(k ? l.high : l.low);
            if (!e) return Played::NoMotor;
            env->CallObjectMethod(parallel, add_vibrator, ids[k], e);
            if (!ok()) return Played::NoMotor;
        }
        jobject both = env->CallObjectMethod(parallel, combine);
        if (!ok() || !both) return Played::NoMotor;
        env->CallVoidMethod(target, vibrate_all, both);
        return ok() ? Played::Yes : Played::NoMotor;
    }

    Played play(int32_t device, const Level& l) {
        if (env->PushLocalFrame(16) != JNI_OK) {
            ok();
            return Played::NoMotor;
        }
        Played p = play_level(device, l);
        env->PopLocalFrame(nullptr);
        return p;
    }
};

void play_values(JNIEnv* env) {
    State& s = state();
    Motors motors(env);
    if (!motors.ready) {
        log("input: no controller vibration (Android's vibrator classes were not found)");
        return;
    }

    Level playing;
    Clock::time_point renew{}, next{};
    std::unique_lock lk(s.lock);
    for (;;) {
        const auto now = Clock::now();
        const Level want = s.wanted(now);
        const int32_t device = s.device;
        if (playing.on() && (!want.on() || device != motors.id)) {
            lk.unlock();
            motors.stop();
            playing = {};
            lk.lock();
            continue;
        }

        if (!want.on()) {
            s.wake.wait(lk);
            continue;
        }

        const bool start = !want.like(playing) || now >= renew;
        if (!start || now < next) {
            s.wake.wait_until(lk, std::min(s.until, start ? next : renew));
            continue;
        }

        lk.unlock();
        const Motors::Played p = motors.play(device, want);
        next = Clock::now() + kApart;
        if (p == Motors::Played::Yes) {
            playing = want;
            renew = Clock::now() + kRenew;
        } else {  // disconnected, or it cannot: nothing more for it until another one is used
            motors.stop();
            motors.drop();
            playing = {};
        }
        lk.lock();
        if (p == Motors::Played::Gone && s.device == device) s.device = -1;
        if (p == Motors::Played::NoMotor) s.mute = device;
    }
}

void rumble_thread() {
    JavaVM* vm = java_vm();
    JNIEnv* env = nullptr;
    JavaVMAttachArgs args{JNI_VERSION_1_6, "rumble", nullptr};
    if (!vm || vm->AttachCurrentThreadAsDaemon(&env, &args) != JNI_OK || !env) {
        log("input: no controller vibration (the thread did not attach to Java)");
        return;
    }
    play_values(env);
    vm->DetachCurrentThread();
}

}  // namespace

void rumble(float low_freq, float high_freq, uint32_t duration_ms) {
    auto level = [](float v) { return v > 0.0f ? int(std::lround(std::min(v, 1.0f) * 255.0f)) : 0; };
    Level l{level(low_freq), level(high_freq)};
    State& s = state();
    std::lock_guard lk(s.lock);
    if (!s.focused || !s.resumed || s.device < 0 || s.device == s.mute) {
        s.level = {};
        return;
    }

    const auto now = Clock::now();
    const Level before = s.wanted(now);
    if (now - s.burst < kBurst)
        l.low = std::max(l.low, before.low), l.high = std::max(l.high, before.high);
    else
        s.burst = now;
    s.level = l;
    if (l.on()) s.until = now + std::max(kHold, milliseconds(duration_ms));
    if (!s.started && l.on()) {
        s.started = true;
        std::thread(rumble_thread).detach();
    }
    if (l.low != before.low || l.high != before.high) s.wake.notify_one();
}

void rumble_device(int32_t device) {
    State& s = state();
    std::lock_guard lk(s.lock);
    if (device == s.device) return;
    s.device = device;
    s.level = {};
    s.wake.notify_one();
}

namespace {
void set_front(bool State::*part, bool on) {
    State& s = state();
    std::lock_guard lk(s.lock);
    s.*part = on;
    if (on) return;
    s.level = {};
    s.wake.notify_one();
}
}  // namespace

void rumble_focused(bool focused) { set_front(&State::focused, focused); }
void rumble_resumed(bool resumed) { set_front(&State::resumed, resumed); }

}  // namespace nx::plat
