#include <cstdlib>
// Android host (NativeActivity): memory (mmap at fixed addresses), pthreads, the app's window (ANativeWindow),
// game controllers + touch, AAudio, the Vulkan loader and android surface, a signal crash handler and
// android_main. Game data lives in the app's external files dir (see docs/ANDROID.md):
//   <files>/analysis/{main,sdk}.bin   module images (tools/nso2bin.py)
//   <files>/extract/romfs/...         the RomFS
//   <files>/user/...                  saves
//   <files>/config.txt                optional: resolution=WxH
#include <aaudio/AAudio.h>
#include <android/asset_manager.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <malloc.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <adrenotools/driver.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#include <nx/game.h>
#include <nx/runtime.h>

#include "amiibo_import.h"
#include "game_clock.h"
#include "kernel.h"
#include "nfp_host.h"
#include "platform.h"
#include "config.h"
#include "driver_trial.h"
#include "platform_android.h"
#include "ui/amiibo_importer.h"
#include "ui/i18n.h"
#include "ui/ui.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

namespace nx {
void boot();
}

namespace nx::plat {

void driver_trial_paused(bool paused);  // the GPU driver's trial, with load_vulkan
void driver_trial_picture();

std::string g_native_lib_dir;  // ApplicationInfo.nativeLibraryDir: Turnip and libadrenotools' hooks
std::string g_cache_dir;       // the app's own internal folder

namespace {
android_app* g_app = nullptr;
std::string g_root;
std::atomic<ANativeWindow*> g_window{nullptr};
std::atomic<uint64_t> g_window_gen{0};  // bumped for every new window
std::atomic<bool> g_visible{false};
std::atomic<uint64_t> g_shown_count{0};  // window_shown_count

// This thread's JNIEnv: attached for the scope when it was not already, and detached again at its end. A thread that
// ends while attached aborts the app (ART: "Native thread exited without calling DetachCurrentThread"), which is what
// the short-lived threads of Nextendo's sign-in and requests are.
struct JniScope {
    JNIEnv* env = nullptr;
    bool attached = false;
    JniScope() {
        if (!g_app) return;
        JavaVM* vm = g_app->activity->vm;
        if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) return;
        env = nullptr;
        if (vm->AttachCurrentThread(&env, nullptr) == JNI_OK && env) attached = true;
        else env = nullptr;
    }
    ~JniScope() {
        if (attached) g_app->activity->vm->DetachCurrentThread();
    }
    JniScope(const JniScope&) = delete;
    JniScope& operator=(const JniScope&) = delete;
};
}  // namespace

// ---- memory ---------------------------------------------------------------------------------------------------

bool reserve(uint64_t addr, uint64_t size) {
    void* p = mmap(reinterpret_cast<void*>(addr), size, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return false;
    if (uint64_t(p) != addr) {  // old kernels ignore the flag and treat addr as a hint
        munmap(p, size);
        return false;
    }
    return true;
}

bool commit(uint64_t addr, uint64_t size) {
    uint64_t a = addr & ~0xFFFull, e = (addr + size + 0xFFF) & ~0xFFFull;
    return mprotect(reinterpret_cast<void*>(a), e - a, PROT_READ | PROT_WRITE) == 0;
}

void decommit(uint64_t addr, uint64_t size) {
    madvise(reinterpret_cast<void*>(addr), size, MADV_DONTNEED);
    mprotect(reinterpret_cast<void*>(addr), size, PROT_NONE);
}

// ---- threads and time -----------------------------------------------------------------------------------------

struct ThreadStart {
    ThreadFn fn;
    void* arg;
};

static void* thread_entry(void* p) {
    ThreadStart s = *static_cast<ThreadStart*>(p);
    delete static_cast<ThreadStart*>(p);
    s.fn(s.arg);
    return nullptr;
}

void start_thread(ThreadFn fn, void* arg, size_t stack_size) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, stack_size);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    pthread_create(&t, &a, thread_entry, new ThreadStart{fn, arg});
    pthread_attr_destroy(&a);
}

void exit_thread() { pthread_exit(nullptr); }
void exit_process(int code) {
    if (code == 0) driver_trial_left();
    nx::log_flush();
    _exit(code);
}

void restart_app() {
    JNIEnv* env = nullptr;
    if (g_app && g_app->activity->vm->AttachCurrentThread(&env, nullptr) == JNI_OK && env) {
        jobject act = g_app->activity->clazz;
        jclass actc = env->GetObjectClass(act);
        jobject pm = env->CallObjectMethod(act, env->GetMethodID(actc, "getPackageManager", "()Landroid/content/pm/PackageManager;"));
        jobject pkg = env->CallObjectMethod(act, env->GetMethodID(actc, "getPackageName", "()Ljava/lang/String;"));
        jobject intent = pm && pkg ? env->CallObjectMethod(pm, env->GetMethodID(env->GetObjectClass(pm), "getLaunchIntentForPackage",
                                                                                  "(Ljava/lang/String;)Landroid/content/Intent;"), pkg)
                                   : nullptr;
        if (intent) {
            jclass ic = env->GetObjectClass(intent);
            // FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_CLEAR_TASK: a new task, this one gone.
            env->CallObjectMethod(intent, env->GetMethodID(ic, "addFlags", "(I)Landroid/content/Intent;"), 0x10000000 | 0x8000);
            env->CallVoidMethod(act, env->GetMethodID(actc, "startActivity", "(Landroid/content/Intent;)V"), intent);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
        nx::log("app: restarting (settings that take effect at start)");
    }
    exit_process(0);
}

bool open_url_in_app(const std::string& url, const char* package) {
    JniScope jni;  // Nextendo's sign-in thread opens the browser and then ends
    JNIEnv* env = jni.env;
    if (!env) return false;
    jobject act = g_app->activity->clazz;
    jclass actc = env->GetObjectClass(act);
    jclass uric = env->FindClass("android/net/Uri");
    jobject uri = env->CallStaticObjectMethod(uric, env->GetStaticMethodID(uric, "parse", "(Ljava/lang/String;)Landroid/net/Uri;"),
                                              env->NewStringUTF(url.c_str()));
    jclass ic = env->FindClass("android/content/Intent");
    jmethodID start = env->GetMethodID(actc, "startActivity", "(Landroid/content/Intent;)V");
    // ACTION_VIEW in the app first (startActivity throws ActivityNotFoundException when it is not installed), then in
    // whatever opens links (the browser). FLAG_ACTIVITY_NEW_TASK: the game stays as it is behind it.
    for (const char* pkg : {package, static_cast<const char*>(nullptr)}) {
        jobject intent = env->NewObject(ic, env->GetMethodID(ic, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V"),
                                        env->NewStringUTF("android.intent.action.VIEW"), uri);
        env->CallObjectMethod(intent, env->GetMethodID(ic, "addFlags", "(I)Landroid/content/Intent;"), 0x10000000);
        if (pkg)
            env->CallObjectMethod(intent, env->GetMethodID(ic, "setPackage", "(Ljava/lang/String;)Landroid/content/Intent;"),
                                  env->NewStringUTF(pkg));
        env->CallVoidMethod(act, start, intent);
        if (!env->ExceptionCheck()) {
            nx::log("app: opened %s%s%s", url.c_str(), pkg ? " in " : "", pkg ? pkg : "");
            return true;
        }
        env->ExceptionClear();
        if (!pkg) break;
    }
    nx::log("app: nothing opens %s", url.c_str());
    return false;
}

bool open_sign_in(const std::string& url) {
    {
        JniScope jni;  // Nextendo's sign-in thread, which then waits for the redirect
        JNIEnv* env = jni.env;
        if (!env) return false;
        jobject act = g_app->activity->clazz;
        jclass actc = env->GetObjectClass(act);
        jclass ic = env->FindClass("android/content/Intent");
        if (!env->ExceptionCheck() && ic) {
            jobject intent = env->NewObject(ic, env->GetMethodID(ic, "<init>", "()V"));
            jobject pkg = env->CallObjectMethod(act, env->GetMethodID(actc, "getPackageName", "()Ljava/lang/String;"));
            env->CallObjectMethod(intent, env->GetMethodID(ic, "setClassName", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"),
                                  pkg, env->NewStringUTF("io.github.acnhrecomp.SignIn"));
            env->CallObjectMethod(intent, env->GetMethodID(ic, "putExtra", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"),
                                  env->NewStringUTF("url"), env->NewStringUTF(url.c_str()));
            // No FLAG_ACTIVITY_NEW_TASK: the screen goes on top of the game, in its task, and closing it returns there.
            if (!env->ExceptionCheck())
                env->CallVoidMethod(act, env->GetMethodID(actc, "startActivity", "(Landroid/content/Intent;)V"), intent);
            if (!env->ExceptionCheck()) {
                nx::log("app: Nextendo's sign-in page opened in the app");
                return true;
            }
        }
        env->ExceptionClear();
    }
    nx::log("app: the sign-in screen did not start: the browser instead");
    return open_url_in_app(url, nullptr);
}

// nextendo_http.cpp on Android, where there is no curl: java.net.HttpURLConnection, so Android's own TLS and its
// certificate store check nextendo.network. Redirects are followed (same protocol); errors read the error stream.
bool https_request(const std::string& method, const std::string& url,
                   const std::vector<std::pair<std::string, std::string>>& headers, const std::string& body,
                   int& status, std::string& out, std::string& error) {
    status = 0, out.clear(), error.clear();
    JniScope jni;
    JNIEnv* env = jni.env;
    if (!env) {
        error = "no Java VM";
        return false;
    }
    std::vector<jobject> refs;  // local references, released at the end (a request can run on a long-lived thread)
    auto keep = [&](jobject o) { if (o) refs.push_back(o); return o; };
    auto failed = [&](const char* what) {
        if (!env->ExceptionCheck()) return false;
        jthrowable t = env->ExceptionOccurred();
        env->ExceptionClear();
        error = what;
        if (t) {
            // The exception's class (java.net.SocketTimeoutException), never its message: this text goes into the log,
            // which players post, and a connection's message can have the phone's own address.
            jclass tc = env->GetObjectClass(t), cc = env->GetObjectClass(tc);
            if (jmethodID name = env->GetMethodID(cc, "getName", "()Ljava/lang/String;")) {
                if (jstring m = static_cast<jstring>(env->CallObjectMethod(tc, name)); m && !env->ExceptionCheck()) {
                    const char* c = env->GetStringUTFChars(m, nullptr);
                    if (c) error += std::string(": ") + c, env->ReleaseStringUTFChars(m, c);
                    env->DeleteLocalRef(m);
                }
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(cc), env->DeleteLocalRef(tc), env->DeleteLocalRef(t);
        }
        return true;
    };
    auto done = [&](bool ok) {
        for (jobject o : refs) env->DeleteLocalRef(o);
        return ok;
    };
    jclass urlc = static_cast<jclass>(keep(env->FindClass("java/net/URL")));
    jclass connc = static_cast<jclass>(keep(env->FindClass("java/net/HttpURLConnection")));
    jclass osc = static_cast<jclass>(keep(env->FindClass("java/io/OutputStream")));
    jclass isc = static_cast<jclass>(keep(env->FindClass("java/io/InputStream")));
    if (failed("Java classes") || !urlc || !connc || !osc || !isc) return done(false);
    jobject u = keep(env->NewObject(urlc, env->GetMethodID(urlc, "<init>", "(Ljava/lang/String;)V"),
                                    keep(env->NewStringUTF(url.c_str()))));
    if (failed("bad URL")) return done(false);
    jobject conn = keep(env->CallObjectMethod(u, env->GetMethodID(urlc, "openConnection", "()Ljava/net/URLConnection;")));
    if (failed("could not open the connection") || !conn) return done(false);
    // Every call that may throw is checked before the next one: JNI must not be called with an exception pending.
    env->CallVoidMethod(conn, env->GetMethodID(connc, "setRequestMethod", "(Ljava/lang/String;)V"),
                        keep(env->NewStringUTF(method.c_str())));
    if (failed("bad method")) return done(false);
    env->CallVoidMethod(conn, env->GetMethodID(connc, "setConnectTimeout", "(I)V"), jint(15000));  // as curl's
    env->CallVoidMethod(conn, env->GetMethodID(connc, "setReadTimeout", "(I)V"), jint(45000));
    env->CallVoidMethod(conn, env->GetMethodID(connc, "setInstanceFollowRedirects", "(Z)V"), jboolean(JNI_TRUE));
    env->CallVoidMethod(conn, env->GetMethodID(connc, "setUseCaches", "(Z)V"), jboolean(JNI_FALSE));
    if (failed("could not set up the connection")) return done(false);
    jmethodID setp = env->GetMethodID(connc, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V");
    for (const auto& [k, v] : headers) {
        env->CallVoidMethod(conn, setp, keep(env->NewStringUTF(k.c_str())), keep(env->NewStringUTF(v.c_str())));
        if (failed("bad request header")) return done(false);
    }
    if (!body.empty()) {
        env->CallVoidMethod(conn, env->GetMethodID(connc, "setDoOutput", "(Z)V"), jboolean(JNI_TRUE));
        jobject os = keep(env->CallObjectMethod(conn, env->GetMethodID(connc, "getOutputStream", "()Ljava/io/OutputStream;")));
        if (failed("could not connect") || !os) return done(false);
        jbyteArray b = static_cast<jbyteArray>(keep(env->NewByteArray(jsize(body.size()))));
        if (failed("out of memory") || !b) return done(false);
        env->SetByteArrayRegion(b, 0, jsize(body.size()), reinterpret_cast<const jbyte*>(body.data()));
        env->CallVoidMethod(os, env->GetMethodID(osc, "write", "([B)V"), b);
        if (failed("could not send the request")) return done(false);
        env->CallVoidMethod(os, env->GetMethodID(osc, "close", "()V"));
        if (failed("could not send the request")) return done(false);
    }
    status = env->CallIntMethod(conn, env->GetMethodID(connc, "getResponseCode", "()I"));
    if (failed("no response") || status <= 0) {  // -1: not a valid HTTP response
        if (status <= 0 && error.empty()) error = "not a valid HTTP response";
        status = 0;
        return done(false);
    }
    jobject in = keep(env->CallObjectMethod(conn, env->GetMethodID(connc, status >= 400 ? "getErrorStream" : "getInputStream",
                                                                    "()Ljava/io/InputStream;")));
    if (env->ExceptionCheck()) env->ExceptionClear(), in = nullptr;  // no body (a 204, or an error without one)
    if (in) {
        jbyteArray buf = static_cast<jbyteArray>(keep(env->NewByteArray(16384)));
        if (failed("out of memory") || !buf) return done(false);
        jmethodID rd = env->GetMethodID(isc, "read", "([B)I");
        for (;;) {
            const jint n = env->CallIntMethod(in, rd, buf);
            if (failed("the response was cut off")) return done(false);
            if (n < 0) break;
            const size_t at = out.size();
            out.resize(at + size_t(n));
            env->GetByteArrayRegion(buf, 0, n, reinterpret_cast<jbyte*>(out.data() + at));
            if (out.size() > (16u << 20)) {  // the account API's answers are small
                error = "response too large";
                break;
            }
        }
        env->CallVoidMethod(in, env->GetMethodID(isc, "close", "()V"));
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    env->CallVoidMethod(conn, env->GetMethodID(connc, "disconnect", "()V"));
    if (env->ExceptionCheck()) env->ExceptionClear();
    return done(error.empty());
}

void sleep_ns(int64_t ns) {
    timespec ts{time_t(ns / 1000000000), long(ns % 1000000000)};
    nanosleep(&ts, nullptr);
}

// Wonder's job system yields after every job item and in its barriers (svc YieldThread; DEBUG.md #44). NX_YIELD=spin:
// a short pause on the core instead of the scheduler (the main thread made ~52 voluntary context switches per frame
// in course, PHASE3.md B5); unset or sched: sched_yield, as before.
void yield() {
    static const bool spin = [] {
        const char* e = std::getenv("NX_YIELD");
        return e && std::strcmp(e, "spin") == 0;
    }();
    if (!spin) {
        sched_yield();
        return;
    }
    for (int k = 0; k < 64; k++) asm volatile("yield" ::: "memory");
}
void set_thread_name(const char* name) { pthread_setname_np(pthread_self(), name); }
int64_t current_thread_id() { return gettid(); }

// ---- sampling profiler (simpleperf is not always allowed on retail phones) ------------------------------------

namespace {
constexpr uint32_t kMaxSamples = 1u << 18;
constexpr int kFrames = 12;
struct Sample {
    int32_t tid;
    uint64_t guest_lr;
    uint64_t pc[kFrames];  // host pc, lr, then return addresses from the frame-pointer chain
};
std::atomic<uint32_t> g_nsamples{0};
Sample* g_samples = nullptr;
const int64_t* g_prof_tids = nullptr;
const uint64_t* const* g_prof_lr = nullptr;
size_t g_prof_count = 0;

void on_sample(int, siginfo_t*, void* uc) {
    uint32_t i = g_nsamples.fetch_add(1, std::memory_order_relaxed);
    if (i >= kMaxSamples) return;
    Sample& s = g_samples[i];
    const mcontext_t& m = static_cast<ucontext_t*>(uc)->uc_mcontext;
    s.tid = gettid();
    s.guest_lr = 0;
    for (size_t k = 0; k < g_prof_count; k++)
        if (g_prof_tids[k] == s.tid) s.guest_lr = *g_prof_lr[k];
    std::memset(s.pc, 0, sizeof s.pc);
    s.pc[0] = m.pc;
    s.pc[1] = m.regs[30];
    // Frame records (fp -> [prev fp, lr]) on this thread's stack only: between sp and sp + 256 MiB, going up.
    uint64_t fp = m.regs[29], lo = m.sp, hi = m.sp + (256ull << 20);
    for (int k = 2; k < kFrames && fp >= lo && fp < hi && (fp & 7) == 0; k++) {
        const uint64_t* rec = reinterpret_cast<const uint64_t*>(fp);
        s.pc[k] = rec[1];
        if (rec[0] <= fp) break;
        fp = rec[0];
    }
}
}  // namespace

bool profile(const int64_t* tids, const uint64_t* const* guest_lr, size_t count, int seconds, const std::string& path) {
    if (!g_samples) g_samples = new Sample[kMaxSamples];
    g_prof_tids = tids;
    g_prof_lr = guest_lr;
    g_prof_count = count;
    g_nsamples = 0;
    struct sigaction sa{};
    sa.sa_sigaction = on_sample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, nullptr);
    std::vector<timer_t> timers;
    for (size_t k = 0; k < count; k++) {
        // The thread's CPU-time clock (Linux: MAKE_THREAD_CPUCLOCK(tid, CPUCLOCK_SCHED)).
        clockid_t clock = clockid_t((~uint32_t(tids[k]) << 3) | 6);
        sigevent sev{};
        sev.sigev_notify = SIGEV_THREAD_ID;
        sev.sigev_signo = SIGPROF;
        sev.sigev_notify_thread_id = int(tids[k]);
        timer_t t;
        if (timer_create(clock, &sev, &t) != 0) continue;
        itimerspec its{{0, 1'000'000}, {0, 1'000'000}};
        timer_settime(t, 0, &its, nullptr);
        timers.push_back(t);
    }
    sleep_ns(int64_t(seconds) * 1'000'000'000);
    for (timer_t t : timers) timer_delete(t);
    sleep_ns(10'000'000);
    g_prof_count = 0;
    uint32_t n = std::min(g_nsamples.load(), kMaxSamples);
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) return false;
    Dl_info self{};
    dladdr(reinterpret_cast<void*>(&on_sample), &self);
    for (uint32_t i = 0; i < n; i++) {
        const Sample& s = g_samples[i];
        std::fprintf(f, "%d %llx", s.tid, (unsigned long long)s.guest_lr);
        for (int k = 0; k < kFrames && s.pc[k]; k++) {
            Dl_info d{};
            if (dladdr(reinterpret_cast<void*>(s.pc[k]), &d) && d.dli_fbase) {
                const char* name = d.dli_fbase == self.dli_fbase ? "self" : d.dli_fname;
                const char* slash = std::strrchr(name, '/');
                std::fprintf(f, " %s:%llx", slash ? slash + 1 : name,
                             (unsigned long long)(s.pc[k] - uint64_t(d.dli_fbase)));
            } else {
                std::fprintf(f, " ?:%llx", (unsigned long long)s.pc[k]);
            }
        }
        std::fputc('\n', f);
    }
    std::fclose(f);
    return true;
}

uint64_t monotonic_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

// ---- files and output -----------------------------------------------------------------------------------------

FILE* fopen_utf8(const std::string& path, const char* mode) { return std::fopen(path.c_str(), mode); }
int64_t ftell64(FILE* f) { return ftello(f); }
int fseek64(FILE* f, int64_t off, int origin) { return fseeko(f, off, origin); }
uint64_t read_at(FILE* f, int64_t off, void* buf, uint64_t size) {
    // A size that does not fit ssize_t (the game passes -1) reads nothing, as fread did (and the game expects).
    if (size > uint64_t(SSIZE_MAX)) return 0;
    int fd = fileno(f);
    uint64_t done = 0;
    while (done < size) {
        ssize_t n = pread(fd, static_cast<uint8_t*>(buf) + done, size_t(size - done), off + int64_t(done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += uint64_t(n);
    }
    return done;
}
bool make_dirs(const std::string& path) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    return !ec;
}

void log_line(const char* line) { __android_log_write(ANDROID_LOG_INFO, nx::game::kInfo.id, line); }

// ---- the game's code: lib<game>_game.so from the game folder ---------------------------------------------------
// The APK holds no game code. The player's computer builds the recompiled game as lib<game>_game.so
// (tools/build_android.sh) and it goes into the game folder with the data. Shared storage cannot hold code that
// runs (noexec), so it is copied into the app's own folder first, again whenever it changes.

namespace {
std::mutex g_game_mx;
void* g_game_lib = nullptr;
std::string g_game_from;  // the folder it was loaded from
using LongJmpFn = void (*)(uint64_t, uint64_t);
LongJmpFn g_game_longjmp = nullptr;

std::string game_lib_name() { return std::string("lib") + nx::game::kInfo.id + "_game.so"; }

// Copies src to dst unless dst already is a copy of it (size and modification time, kept in dst + ".from").
bool copy_if_changed(const std::string& src, const std::string& dst, std::string& err) {
    struct stat ss{};
    if (stat(src.c_str(), &ss) != 0) return err = "missing " + src, false;
    char stamp[64];
    std::snprintf(stamp, sizeof stamp, "%lld %lld", (long long)ss.st_size, (long long)ss.st_mtime);
    {
        std::ifstream f(dst + ".from");
        std::string have;
        std::getline(f, have);
        struct stat ds{};
        if (have == stamp && stat(dst.c_str(), &ds) == 0 && ds.st_size == ss.st_size) return true;
    }
    make_dirs(dst.substr(0, dst.rfind('/')));
    std::string tmp = dst + ".part";
    int in = open(src.c_str(), O_RDONLY | O_CLOEXEC), out = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
    bool ok = in >= 0 && out >= 0;
    std::vector<char> buf(8 << 20);
    while (ok) {
        ssize_t n = read(in, buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ok = n == 0;
            break;
        }
        for (ssize_t done = 0; ok && done < n;) {
            ssize_t w = write(out, buf.data() + done, size_t(n - done));
            if (w < 0 && errno == EINTR) continue;
            ok = w > 0, done += w;
        }
    }
    if (in >= 0) close(in);
    if (out >= 0 && close(out) != 0) ok = false;
    if (!ok || rename(tmp.c_str(), dst.c_str()) != 0) {
        unlink(tmp.c_str());
        return err = "could not copy " + src + " (" + std::strerror(errno) + ")", false;
    }
    std::ofstream(dst + ".from") << stamp << "\n";
    return true;
}
}  // namespace

// The folder whose game this process loaded (Home.java has it loaded before the game's activity starts), or "".
std::string loaded_game_folder() {
    std::lock_guard lk(g_game_mx);
    return g_game_lib ? g_game_from : std::string();
}

std::string load_game(const std::string& folder, const std::string& own_dir) {
#ifndef NX_GAME_DYNAMIC
    return "";  // linked in (NX_ANDROID_GAME_IN_APP)
#endif
    std::lock_guard lk(g_game_mx);
    // One game library per process. The same folder may come spelled another way (/sdcard, /storage/emulated/0):
    // compared as real paths, else the app asked to restart for the folder it already had.
    auto same_folder = [](const std::string& a, const std::string& b) {
        std::error_code ec;
        return a == b || std::filesystem::equivalent(a, b, ec);  // same device and inode; false when one is missing
    };
    if (g_game_lib) return same_folder(g_game_from, folder) ? "" : "restart";
    std::string err, lib = own_dir + "/game/" + game_lib_name();
    // the game folder ACNHRecomp-Importer prepares: game/android-arm64/; one tools/android_install.sh filled: its top
    std::string src = folder + "/game/android-arm64/" + game_lib_name();
    if (access(src.c_str(), R_OK) != 0) src = folder + "/" + game_lib_name();
    if (!copy_if_changed(src, lib, err)) return err;
    void* h = dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) return std::string("dlopen: ") + dlerror();
    auto abi = reinterpret_cast<const char* (*)()>(dlsym(h, "nx_game_abi"));
    auto jmp = reinterpret_cast<LongJmpFn>(dlsym(h, "nx_game_longjmp"));
    if (!abi || !jmp || !dlsym(h, "nx_module_main") || !dlsym(h, "nx_module_sdk")) {
        dlclose(h);
        return "not a game library: " + folder + "/" + game_lib_name();
    }
    if (std::strcmp(abi(), NX_GAME_ABI) != 0) {
        std::string got = abi();
        dlclose(h);
        return "abi " + got + " (app " + NX_GAME_ABI + ")";
    }
    g_game_lib = h, g_game_from = folder, g_game_longjmp = jmp;
    return "";
}

const nx::ModuleInfo* game_module(const char* name) {
    std::string sym = std::string("nx_module_") + name;
    return g_game_lib ? static_cast<const nx::ModuleInfo*>(dlsym(g_game_lib, sym.c_str())) : nullptr;
}

[[noreturn]] void game_longjmp(uint64_t buf, uint64_t val) {
    g_game_longjmp(buf, val);
    __builtin_unreachable();
}

std::string data_root() { return g_root; }

bool read_asset(const std::string& path, std::string& out) {
    out.clear();
    AAsset* a = g_app ? AAssetManager_open(g_app->activity->assetManager, path.c_str(), AASSET_MODE_STREAMING) : nullptr;
    if (!a) return false;
    char b[65536];
    for (int n; (n = AAsset_read(a, b, sizeof b)) > 0;) out.append(b, size_t(n));
    AAsset_close(a);
    return true;
}

std::string device_locale() {
    if (!g_app || !g_app->activity || !g_app->activity->vm) return "";
    JNIEnv* env = nullptr;
    if (g_app->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return "";
    jclass cls = env->FindClass("java/util/Locale");
    if (!cls) {
        env->ExceptionClear();
        return "";
    }
    jmethodID get_default = env->GetStaticMethodID(cls, "getDefault", "()Ljava/util/Locale;");
    jmethodID language = env->GetMethodID(cls, "getLanguage", "()Ljava/lang/String;");
    jmethodID script = env->GetMethodID(cls, "getScript", "()Ljava/lang/String;");
    jmethodID country = env->GetMethodID(cls, "getCountry", "()Ljava/lang/String;");
    if (!get_default || !language || !script || !country) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        return "";
    }
    jobject loc = env->CallStaticObjectMethod(cls, get_default);
    if (env->ExceptionCheck() || !loc) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        return "";
    }
    auto part = [&](jmethodID method) {
        std::string out;
        jstring s = static_cast<jstring>(env->CallObjectMethod(loc, method));
        if (env->ExceptionCheck() || !s) {
            env->ExceptionClear();
            return out;
        }
        const char* chars = env->GetStringUTFChars(s, nullptr);
        if (chars) out = chars;
        env->ReleaseStringUTFChars(s, chars);
        env->DeleteLocalRef(s);
        return out;
    };
    std::string lang = part(language), scr = part(script), region = part(country);
    env->DeleteLocalRef(loc);
    env->DeleteLocalRef(cls);
    if (lang.empty()) return "";
    std::string tag = lang;
    if (!scr.empty()) tag += "-" + scr;
    if (!region.empty()) tag += "-" + region;
    return tag;
}

std::string setting(const std::string& key) {
    // config.txt read once (again only if the data folder changes): window_size asks for two settings every frame,
    // and each read of the file (on shared storage, through FUSE) took milliseconds on the replay thread.
    static std::mutex m;
    static std::string read_root = "\n";
    static std::vector<std::pair<std::string, std::string>> lines;
    std::unique_lock lk(m);
    if (read_root != g_root) {
        read_root = g_root;
        lines.clear();
        std::ifstream f(g_root + "/config.txt");
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            auto eq = line.find('=');
            if (eq != std::string::npos) lines.emplace_back(line.substr(0, eq), line.substr(eq + 1));
        }
    }
    for (const auto& [k, v] : lines)
        if (k == key) return v;
    // Else NX_<KEY>, as on the other platforms: what config.ini set through config_apply (the game language among
    // others: Android sent the game en-US whatever the settings said).
    std::string env = "NX_";
    for (char ch : key) env += char(std::toupper(static_cast<unsigned char>(ch)));
    const char* v = std::getenv(env.c_str());
    return v ? v : "";
}

// ---- window ---------------------------------------------------------------------------------------------------

// The window handed out stays valid for good (we hold a reference): Android destroys the activity's window when
// the app goes to the background or the screen locks (APP_CMD_TERM_WINDOW), and until then we wait for one.
void* create_window() {
    ANativeWindow* w;
    while (!(w = g_window.load())) sleep_ns(10'000'000);
    ANativeWindow_acquire(w);
    return w;
}

void release_window(void* w) { ANativeWindow_release(static_cast<ANativeWindow*>(w)); }
// The window is shown from the start here (the launcher's hand-over, NX_WINDOW_RECT, is Windows only).
void picture_shown() { driver_trial_picture(); }
uint64_t wait_vblank() { return 0; }  // no display vblank to wait on here: hle_vi.cpp keeps its timed tick
uint64_t display_generation() { return 0; }

uint64_t window_generation() { return g_window_gen; }

ANativeWindow* android_window() { return g_window.load(); }  // platform_android.h
JavaVM* java_vm() { return g_app ? g_app->activity->vm : nullptr; }

uint64_t window_shown_count() { return g_shown_count; }
bool window_minimized() { return !g_visible || !g_window; }

void screen_size(uint32_t& w, uint32_t& h) {
    ANativeWindow* win = static_cast<ANativeWindow*>(create_window());
    int32_t a = ANativeWindow_getWidth(win), b = ANativeWindow_getHeight(win);
    ANativeWindow_release(win);
    w = uint32_t(std::max(a, b));  // landscape
    h = uint32_t(std::min(a, b));
}

// The render size: resolution=WxH if set, else the screen's size times the render scale (render_scale=0.5..1, or
// the GPU's default), never taller than 1080 (the game's art is made for 720p/1080p; more only costs GPU time).
void window_size(uint32_t& w, uint32_t& h) {
    std::string r = setting("resolution");
    unsigned cw = 0, ch = 0;
    if (!r.empty() && std::sscanf(r.c_str(), "%ux%u", &cw, &ch) == 2 && cw && ch) {
        w = cw;
        h = ch;
        return;
    }
    uint32_t sw = 0, sh = 0;
    screen_size(sw, sh);
    std::string rs = setting("render_scale");
    float scale = rs.empty() ? default_render_scale() : std::strtof(rs.c_str(), nullptr);
    scale = std::clamp(scale, 0.25f, 1.0f);
    scale = std::min(scale, 1080.0f / float(sh));
    w = uint32_t(float(sw) * scale + 0.5f) & ~1u;
    h = uint32_t(float(sh) * scale + 0.5f) & ~1u;
}

// The default render scale for a Vulkan device name: 1 (1080 rows) for current fast GPUs (Adreno 725 and newer 7xx, 8xx
// from the 820 on, Mali-G7xx, Immortalis, Xclipse), 900 rows for what is about an Adreno 650 or a little below it, else
// 2/3 (720 rows, the Switch's handheld resolution). A model's number alone is not its speed: the Adreno 702-722 and 810
// and the Mali-G310 and G510 are small GPUs with a high number, and got what the fast ones do.
float scale_for_gpu(const std::string& name) {
    int adreno = 0, mali = 0, cores = 0;
    // "Adreno (TM) 740" (the phone's driver), "Turnip Adreno (TM) 740" or "Adreno 7c+ Gen 3" (Turnip's names)
    if (size_t a = name.find("Adreno"); a != std::string::npos) {
        const char* c = name.c_str() + a + 6;
        while (*c == ' ') c++;
        if (std::strncmp(c, "(TM)", 4) == 0) c += 4;
        std::sscanf(c, "%d", &adreno);
    }
    if (auto m = name.find("Mali-G"); m != std::string::npos) std::sscanf(name.c_str() + m, "Mali-G%d MC%d", &mali, &cores);
    // Names that aren't a three-digit model: Adreno "7c+ Gen 3" / "8cx" (the compute parts, about a 6xx),
    // read as 7 or 8; Arm's 2025 Mali-G1 (-Ultra: high end, -Premium / -Pro: mid), read as 1.
    const bool g1 = name.find("Mali-G1-") != std::string::npos || name.find("Mali-G1 ") != std::string::npos;
    if (name.find("Immortalis") != std::string::npos || name.find("Xclipse") != std::string::npos) return 1.0f;
    if (g1) return name.find("Ultra") != std::string::npos ? 1.0f : 900.0f / 1080;
    constexpr float k900 = 900.0f / 1080;  // Adreno 650 at 900 rows: 27 ms of GPU a frame, 66 C; 1080 rows needed 35 ms
    if (adreno >= 820 || (adreno >= 725 && adreno < 800)) return 1.0f;
    if (adreno >= 710 || (adreno >= 630 && adreno < 700) || (adreno > 0 && adreno < 100)) return k900;
    if (mali >= 710) return 1.0f;
    if (mali == 310 || mali == 510 || (mali >= 600 && cores > 0 && cores <= 2)) return 2.0f / 3;
    return mali >= 76 ? k900 : 2.0f / 3;
}

// scale_for_gpu of this phone's GPU (queried once, before the game starts its renderer).
float default_render_scale() {
    static float scale = [] {
        auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_get_instance_proc_addr());
        if (!gipa) return 2.0f / 3;
        auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &app;
        VkInstance inst = VK_NULL_HANDLE;
        if (!create || create(&ci, nullptr, &inst) != VK_SUCCESS) return 2.0f / 3;
        auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(inst, "vkEnumeratePhysicalDevices"));
        auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(inst, "vkGetPhysicalDeviceProperties"));
        auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(inst, "vkDestroyInstance"));
        uint32_t n = 1;
        VkPhysicalDevice pd = VK_NULL_HANDLE;
        float s = 2.0f / 3;
        if (enumerate(inst, &n, &pd) >= 0 && n && pd) {
            VkPhysicalDeviceProperties p{};
            props(pd, &p);
            s = scale_for_gpu(p.deviceName);
            nx::log("gpu: %s -> default render scale %.2f", p.deviceName, s);
        }
        destroy(inst, nullptr);
        return s;
    }();
    return scale;
}

// ---- Vulkan ---------------------------------------------------------------------------------------------------

void* load_vulkan();

// The GPU driver (video.gpu_driver, NX_GPU_DRIVER: auto, turnip or system). On a Snapdragon phone, "auto" loads
// Turnip (Mesa's Vulkan driver for Adreno, in the APK: tools/build_turnip.sh) through libadrenotools instead of the
// phone's own driver: the Adreno 6xx ones phones ship are Vulkan 1.1, without dynamic rendering, and drew nothing of
// the game. Adreno 8xx keep their own driver (load_vulkan). "system" keeps the phone's driver.
void* vulkan_get_instance_proc_addr() {
    // Loaded once: a second libadrenotools load is a second copy of the driver, whose functions do not know the first
    // one's objects (the settings screen crashed binding its font texture's memory).
    static void* const once = [] { return load_vulkan(); }();
    return once;
}

// The Adreno model the phone's own driver reports (830 for "Adreno (TM) 830"), 0 when it is not an Adreno.
int system_adreno_model(void* lib) {
    auto gipa = lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr")) : nullptr;
    if (!gipa) return 0;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (!create || create(&ci, nullptr, &inst) != VK_SUCCESS) return 0;
    auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(inst, "vkEnumeratePhysicalDevices"));
    auto props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(inst, "vkGetPhysicalDeviceProperties"));
    auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(inst, "vkDestroyInstance"));
    int model = 0;
    uint32_t n = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    if (enumerate && props && enumerate(inst, &n, &pd) >= 0 && n && pd) {
        VkPhysicalDeviceProperties p{};
        props(pd, &p);
        if (const char* a = std::strstr(p.deviceName, "Adreno")) std::sscanf(a, "Adreno (TM) %d", &model);
    }
    if (destroy) destroy(inst, nullptr);
    return model;
}

// The first .so file in <game folder>/drivers/ (sorted by name), "" when there is none.
std::string custom_driver_file() {
    std::vector<std::string> found;
    if (DIR* d = opendir((g_root + "/drivers").c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() > 3 && n.compare(n.size() - 3, 3, ".so") == 0) found.push_back(n);
        }
        closedir(d);
    }
    std::sort(found.begin(), found.end());
    return found.empty() ? std::string() : g_root + "/drivers/" + found[0];
}

void* load_custom_driver(const std::string& so) {
    namespace fs = std::filesystem;
    std::string name = fs::path(so).filename().string();
    std::string dir = g_cache_dir + "/custom_driver/";
    std::error_code ec;
    fs::create_directories(dir, ec);
    // Copied again when the file in the game folder changed (another size or a newer time).
    fs::path dst = fs::path(dir) / name;
    bool fresh = fs::exists(dst, ec) && fs::file_size(dst, ec) == fs::file_size(so, ec) &&
                 fs::last_write_time(dst, ec) >= fs::last_write_time(so, ec);
    if (!fresh) {
        for (const auto& e : fs::directory_iterator(dir, ec)) fs::remove(e.path(), ec);  // one driver at a time
        fs::copy_file(so, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            nx::log("vulkan: could not copy the custom driver %s (%s): the default driver", so.c_str(), ec.message().c_str());
            return nullptr;
        }
        chmod(dst.c_str(), 0700);
    }
    std::string tmp = g_cache_dir + "/adrenotools/";
    mkdir(tmp.c_str(), 0700);
    std::string hooks = g_native_lib_dir + "/";
    if (void* h = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, tmp.c_str(), hooks.c_str(), dir.c_str(),
                                             name.c_str(), nullptr, nullptr)) {
        if (void* gipa = dlsym(h, "vkGetInstanceProcAddr")) {
            nx::log("vulkan: custom driver %s (from the game folder's drivers/) through libadrenotools", name.c_str());
            return gipa;
        }
    }
    nx::log("vulkan: the custom driver %s could not be loaded (%s): the default driver", name.c_str(), dlerror());
    return nullptr;
}

// Whether a Vulkan driver finds a GPU: a throwaway instance and its physical devices. Turnip loads on an Adreno it
// doesn't support yet (the 710, 720, 722 and 732 with Mesa 26.2.5) and then lists none: the game ran with nothing
// drawn, sound only ("no GPU" in the log).
bool driver_finds_gpu(void* gipa_ptr) {
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipa_ptr);
    auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    if (!create) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (create(&ci, nullptr, &inst) != VK_SUCCESS || !inst) return false;
    uint32_t n = 0;
    if (auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(inst, "vkEnumeratePhysicalDevices")))
        enumerate(inst, &n, nullptr);
    if (auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(inst, "vkDestroyInstance"))) destroy(inst, nullptr);
    return n > 0;
}

// The trial of a driver chosen in the settings (driver_trial.h). It ends kTrialTime after the first picture; a start
// that the player ended or left for another app before then doesn't count, nor one the memory limit ended.
constexpr auto kTrialTime = std::chrono::seconds(20);
std::mutex g_trial_mu;
std::unique_ptr<nx::DriverTrial> g_trial;  // null: none
std::string g_trial_notice;                // the driver was changed: told once there is a picture
bool g_trial_paused = false;               // the app is in the background
bool g_trial_seen = false;                 // it hasn't been since the first picture: the notice was on screen

std::string custom_driver_id() {
    const std::string so = custom_driver_file();
    struct stat st {};
    if (so.empty() || stat(so.c_str(), &st) != 0) return "";
    return "custom:" + std::filesystem::path(so).filename().string() + ":" + std::to_string(st.st_size) + ":" +
           std::to_string(st.st_mtime);
}

// The driver to load: `pick`, or another one when it ended the game too early too many times.
std::string driver_trial_start(const std::string& pick) {
    if (g_cache_dir.empty()) return pick;
    const std::string custom = custom_driver_id();
    std::lock_guard lk(g_trial_mu);
    if (g_trial_paused) return pick;  // left already: Android may end the app
    g_trial = std::make_unique<nx::DriverTrial>(g_cache_dir + "/driver_trial.txt");
    const std::string to = g_trial->start(pick == "custom" && !custom.empty() ? custom : pick, custom);
    if (g_trial->notice()) g_trial_notice = nx::ui::tr("video.gpu_driver.recovered");
    if (to.empty()) return pick;
    nx::log("vulkan: the game ended early %d times in a row with video.gpu_driver = %s: %s instead",
            nx::DriverTrial::kStarts, pick.c_str(), to.c_str());
    nx::config_set("video.gpu_driver", to);
    if (!nx::config_save()) nx::log("vulkan: config.ini could not be saved");
    return to;
}

void driver_trial_left() {
    std::lock_guard lk(g_trial_mu);
    if (g_trial) g_trial->left();
}

void driver_trial_paused(bool paused) {
    std::lock_guard lk(g_trial_mu);
    g_trial_paused = paused;
    if (!paused) return;
    g_trial_seen = false;
    if (g_trial) g_trial->left();
}

void driver_trial_picture() {
    std::string notice;
    {
        std::lock_guard lk(g_trial_mu);
        notice.swap(g_trial_notice);
        g_trial_seen = !g_trial_paused;
        if (g_trial)
            std::thread([] {
                std::this_thread::sleep_for(kTrialTime);
                std::lock_guard lk(g_trial_mu);
                g_trial->worked();
                if (g_trial_seen) g_trial->notice_shown();
            }).detach();
    }
    if (!notice.empty()) nx::ui::ui_notice(notice, 10.0f);
}

void* load_vulkan() {
    const char* env = std::getenv("NX_GPU_DRIVER");
    std::string pick = env ? env : driver_trial_start(nx::config_get("video.gpu_driver", "auto"));
    char vk[PROP_VALUE_MAX] = {};
    __system_property_get("ro.hardware.vulkan", vk);
    const std::string turnip = g_native_lib_dir + "/libvulkan_freedreno.so";
    if (pick == "custom") {
        // A driver the player chose (issue #47): the first .so in <game folder>/drivers/, e.g. a newer Turnip build's
        // libvulkan_freedreno.so. Shared storage cannot hold code that runs, so it is copied into the app's own
        // storage first and loaded from there through libadrenotools, the way the bundled Turnip is. Adreno only.
        std::string so = custom_driver_file();
        if (so.empty())
            nx::log("vulkan: video.gpu_driver = custom, but %s/drivers/ has no .so: the default driver", g_root.c_str());
        else if (std::strcmp(vk, "adreno") != 0)
            nx::log("vulkan: a custom driver needs an Adreno GPU (this one is \"%s\"): the phone's driver", vk);
        else if (void* gipa = load_custom_driver(so)) {
            if (driver_finds_gpu(gipa)) return gipa;
            nx::log("vulkan: the custom driver %s finds no GPU: the default driver", so.c_str());
        }
        pick = "auto";
    }
    // After the custom driver: one that can't be used falls back here, and an Adreno 8xx must not get the bundled Turnip
    if (pick == "auto" && std::strcmp(vk, "adreno") == 0) {
        // Adreno 8xx (Snapdragon 8 Elite and newer): the Turnip in the APK draws only coloured noise there (Adreno 830
        // and 840 players), while the phone's own driver is Vulkan 1.4 and draws the game, with framebuffer
        // compression and zero copy off (what those players found working; config.txt can still turn them on).
        int model = system_adreno_model(dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL));
        if (model >= 800) {
            nx::log("vulkan: Adreno %d: the phone's driver (Turnip is for Adreno 6xx/7xx)", model);
            pick = "system";
            setenv("NX_UBWC_FLAGS", "0", 0);
            setenv("NX_ZERO_COPY", "0", 0);
        }
    }
    if (pick != "system" && std::strcmp(vk, "adreno") == 0 && !g_native_lib_dir.empty() && access(turnip.c_str(), R_OK) == 0) {
        // Binning on (Turnip's default): the main pass and the whole frame took much less GPU time with it on the S20
        // FE's Adreno 650 (the intro 27 -> ~18 ms a frame) and it ran without a fault through every test on 2026-10-26.
        // It once faulted the GPU on this game (a write at 0x40 from VSC/VPC); NX_TURNIP_NOBIN=1 turns it off again,
        // and config.txt can set TU_DEBUG itself.
        if (const char* e = getenv("NX_TURNIP_NOBIN"); e && e[0] == '1') setenv("TU_DEBUG", "nobin", 0);
        std::string tmp = g_cache_dir + "/adrenotools/";
        mkdir(tmp.c_str(), 0700);
        std::string libs = g_native_lib_dir + "/";
        if (void* h = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, tmp.c_str(), libs.c_str(), libs.c_str(),
                                                 "libvulkan_freedreno.so", nullptr, nullptr)) {
            if (void* gipa = dlsym(h, "vkGetInstanceProcAddr")) {
                if (driver_finds_gpu(gipa)) {
                    nx::log("vulkan: Turnip (Mesa) through libadrenotools, instead of the phone's Adreno driver");
                    return gipa;
                }
                nx::log("vulkan: Turnip finds no GPU (Adreno %d, not supported by it yet): the phone's driver",
                        system_adreno_model(dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL)));
            }
        } else {
            nx::log("vulkan: Turnip could not be loaded (%s): the phone's driver", dlerror());
        }
    }
    void* lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    return lib ? dlsym(lib, "vkGetInstanceProcAddr") : nullptr;
}

const char* vulkan_surface_extension() { return VK_KHR_ANDROID_SURFACE_EXTENSION_NAME; }

int vulkan_create_surface(void* instance, void* native_window, uint64_t* surface, void* gipa) {
    auto create = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipa)(
        static_cast<VkInstance>(instance), "vkCreateAndroidSurfaceKHR"));
    VkAndroidSurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    ci.window = static_cast<ANativeWindow*>(native_window);
    VkSurfaceKHR s = VK_NULL_HANDLE;
    VkResult r = create(static_cast<VkInstance>(instance), &ci, nullptr, &s);
    *surface = reinterpret_cast<uint64_t>(s);
    return r;
}

// ---- settings screen hooks (platform.h): the screen is not built for this platform yet (ui_stub.cpp) ----
void set_fullscreen(bool) {}
// The panel's current refresh rate (Display.getRefreshRate), read every second by android_main's loop (a thread
// attached to Java for good, read_refresh_rate below): phones switch between 60, 90 and 120 Hz. It was a fixed 60, so on
// a 120 Hz screen a 30 fps frame was shown for 2 refreshes instead of 4 (nvn_vk.cpp's repeats): 60 fps where the game
// was light enough, interiors running twice as fast (Discord, 0.10.0). The frame's threads only load it.
std::atomic<int> g_refresh_hz{60};
int display_refresh_hz() { return g_refresh_hz.load(std::memory_order_relaxed); }
void show_fatal(const char*) {}  // the app's own screens explain (Home.java reads nx.log's FATAL line)
void set_master_volume(float) {}
// controller_name, controller_kind: platform_android_input.cpp (the controllers set_gamepads gets)
// rumble: platform_android_rumble.cpp
// The folder picker and "open folder" (the settings screen's Saves page) are android/java Picker: NativeActivity gets
// no activity results, so each request's answer comes back through a file of its own in the app's own folder,
// pick/<this process>-<request>.txt. One request of each kind (a folder, a driver, a file) can be pending: a newer one
// of the same kind replaces it. What an answer nobody waits for any more leaves (a replaced request's, or one from a
// process Android ended while its picker was up) is deleted before the next request.
namespace {
enum PickKind { kPickFolder, kPickDriver, kPickFile, kPickKinds };
struct PickRequest {
    uint32_t id = 0;  // 0: none
    bool failed = false;  // its picker did not start: an empty answer, so the screen does not wait forever
    uint64_t next_look = 0;
    std::string base;  // its files: this and .txt (the answer), .bin (a picked file's copy)
};
std::mutex g_pick_lock;
PickRequest g_picks[kPickKinds];

std::string pick_dir() { return std::string(g_app ? g_app->activity->internalDataPath : "") + "/pick"; }

// With g_pick_lock held: every file in pick/ but the pending requests'.
void sweep_picks() {
    const std::string dir = pick_dir();
    mkdir(dir.c_str(), 0700);
    std::remove((dir + "_result.txt").c_str());  // the one file every request shared, up to 0.11.0
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        const std::string path = dir + "/" + e->d_name;
        bool pending = e->d_type == DT_DIR;  // "." and ".."
        for (const PickRequest& r : g_picks) pending |= r.id && path.rfind(r.base + ".", 0) == 0;
        if (!pending) std::remove(path.c_str());
    }
    closedir(d);
}

bool start_picker(const char* key, const std::string& value, const char* key2 = nullptr, const std::string& value2 = "") {
    JNIEnv* env = nullptr;
    if (!g_app || g_app->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return false;
    jobject act = g_app->activity->clazz;
    jclass actc = env->GetObjectClass(act);
    jclass ic = env->FindClass("android/content/Intent");
    jobject intent = env->NewObject(ic, env->GetMethodID(ic, "<init>", "()V"));
    jobject pkg = env->CallObjectMethod(act, env->GetMethodID(actc, "getPackageName", "()Ljava/lang/String;"));
    env->CallObjectMethod(intent, env->GetMethodID(ic, "setClassName", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"),
                          pkg, env->NewStringUTF("io.github.acnhrecomp.Picker"));
    jmethodID put = env->GetMethodID(ic, "putExtra", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;");
    env->CallObjectMethod(intent, put, env->NewStringUTF(key), env->NewStringUTF(value.c_str()));
    if (key2) env->CallObjectMethod(intent, put, env->NewStringUTF(key2), env->NewStringUTF(value2.c_str()));
    env->CallVoidMethod(act, env->GetMethodID(actc, "startActivity", "(Landroid/content/Intent;)V"), intent);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        nx::log("app: the folder picker did not start");
        return false;
    }
    return true;
}

// Starts the picker with `key` = `value` (a file: where its copy goes, the request's .bin); its request's id.
uint32_t request_pick(PickKind kind, const char* key = nullptr, const std::string& value = "") {
    static const std::string process = std::to_string(getpid()) + "-" + std::to_string(monotonic_ns());
    static uint32_t last = 0;
    std::lock_guard lk(g_pick_lock);
    PickRequest& r = g_picks[kind];
    r = {};
    r.id = ++last;
    r.base = pick_dir() + "/" + process + "-" + std::to_string(r.id);
    sweep_picks();
    const std::string arg = kind == kPickFile ? r.base + ".bin" : value;
    r.failed = !(key ? start_picker(key, arg, "out", r.base + ".txt") : start_picker("out", r.base + ".txt"));
    return r.id;
}
}  // namespace

void open_path(const std::string& path) { start_picker("open", path); }

uint32_t pick_path(bool, const std::string&) { return request_pick(kPickFolder); }

// A GPU driver (.so, or the .zip emulators' drivers come in) copied into the game folder's drivers/ by the picker
// activity (Picker.java): pick_result then gives "ok:<file>", "error:<why>" or "" (cancelled).
uint32_t import_gpu_driver() { return request_pick(kPickDriver, "driver", g_root + "/drivers"); }

void wifi_multicast(bool on) {
    static std::mutex mu;
    static jobject lock = nullptr;  // a global reference to the WifiManager.MulticastLock while held
    std::lock_guard lk(mu);
    if (on == (lock != nullptr)) return;
    JniScope jni;
    JNIEnv* env = jni.env;
    if (!env) return;
    if (!on) {
        env->CallVoidMethod(lock, env->GetMethodID(env->GetObjectClass(lock), "release", "()V"));
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteGlobalRef(lock);
        lock = nullptr;
        nx::log("ldn: Wi-Fi multicast lock released");
        return;
    }
    jobject act = g_app->activity->clazz;
    jclass actc = env->GetObjectClass(act);
    jobject wifi = env->CallObjectMethod(act, env->GetMethodID(actc, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"),
                                         env->NewStringUTF("wifi"));
    if (env->ExceptionCheck() || !wifi) {
        env->ExceptionClear();
        return;
    }
    jclass wc = env->GetObjectClass(wifi);
    jobject ml = env->CallObjectMethod(wifi, env->GetMethodID(wc, "createMulticastLock",
                                                              "(Ljava/lang/String;)Landroid/net/wifi/WifiManager$MulticastLock;"),
                                       env->NewStringUTF("acnhrecomp-local-play"));
    if (env->ExceptionCheck() || !ml) {
        env->ExceptionClear();
        return;
    }
    jclass mc = env->GetObjectClass(ml);
    env->CallVoidMethod(ml, env->GetMethodID(mc, "setReferenceCounted", "(Z)V"), jboolean(JNI_FALSE));
    env->CallVoidMethod(ml, env->GetMethodID(mc, "acquire", "()V"));
    if (env->ExceptionCheck()) {  // no CHANGE_WIFI_MULTICAST_STATE, or no Wi-Fi: searches by broadcast may not arrive
        env->ExceptionClear();
        nx::log("ldn: no Wi-Fi multicast lock");
        return;
    }
    lock = env->NewGlobalRef(ml);
    nx::log("ldn: Wi-Fi multicast lock held");
}

// A file (the Amiibo .bin): the picker activity copies it into pick/, the only place it writes it to, and pick_result
// checks the copy and puts it in the game folder's amiibo/ (or the app's own files/amiibo; amiibo_import.h): its path,
// "error:<why>" or "" (cancelled). It answered "" at once before, without a dialog, and nothing
// read that answer on this platform (android_main's loop now does): "Choose .bin" did nothing (Discord, 0.11.0).
uint32_t pick_file(const std::string&, const char* extension) {
    const uint32_t id = request_pick(kPickFile, "file");
    nx::log("app: file picker (.%s) requested (%u)", extension ? extension : "", id);
    return id;
}

bool pick_result(uint32_t id, std::string& path) {
    path.clear();
    std::unique_lock lk(g_pick_lock);
    auto r = std::find_if(std::begin(g_picks), std::end(g_picks), [id](const PickRequest& p) { return p.id == id; });
    if (!id || r == std::end(g_picks)) return true;  // another request replaced it
    if (!r->failed) {
        // The settings screen asks every frame: the file is looked for 10 times a second.
        const uint64_t now = monotonic_ns();
        if (now < r->next_look) return false;
        r->next_look = now + 90'000'000;
        if (FILE* f = std::fopen((r->base + ".txt").c_str(), "r")) {
            char buf[4096];
            size_t n = std::fread(buf, 1, sizeof buf, f);
            std::fclose(f);
            std::remove((r->base + ".txt").c_str());
            path.assign(buf, n);
        } else if (access((r->base + ".fail").c_str(), F_OK) == 0) {  // the picker could not write it (Picker.write)
            std::remove((r->base + ".fail").c_str());
            nx::log("app: the picker could not write its answer");
            // A folder's answer is a path, so a failed one is an empty one, as a cancelled one is.
            if (r - std::begin(g_picks) != kPickFolder) path = "error:the answer could not be written (is the storage full?)";
        } else {
            return false;
        }
        while (!path.empty() && (path.back() == '\n' || path.back() == '\r')) path.pop_back();
    }
    std::vector<uint8_t> copy;
    const bool file = r - std::begin(g_picks) == kPickFile;
    if (file) {
        if (FILE* f = std::fopen((r->base + ".bin").c_str(), "rb")) {
            uint8_t buf[4096];
            for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) copy.insert(copy.end(), buf, buf + n);
            std::fclose(f);
        }
        std::remove((r->base + ".bin").c_str());
    }
    *r = {};
    lk.unlock();  // the game folder may be on a slow memory card
    if (file && path.rfind("ok:", 0) == 0) {
        std::string why;
        const std::string imported = nx::amiibo::import_dump(
            copy, path.substr(3), {g_root + "/amiibo", std::string(g_app->activity->internalDataPath) + "/amiibo"}, &why);
        path = imported.empty() ? "error:" + why : imported;
    }
    return true;
}

}  // namespace nx::plat

// ---- crash handler and entry ----------------------------------------------------------------------------------

namespace {

struct sigaction g_previous[32];  // the handlers before ours (debuggerd's)

void crash(int sig, siginfo_t* info, void* uc);

// Something else in the process that sets its own fault handler (the WebView of Nextendo's sign-in may, as Chromium
// does) takes the faults the game needs (write_watch_fault). Ours is put back on top when the game is in front again.
// The newcomer is not chained: it likely saved ours as its previous one, and chaining back would loop on a real crash.
void keep_signal_handlers() {
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) {
        struct sigaction cur{};
        if (sigaction(s, nullptr, &cur) != 0 || ((cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == crash)) continue;
        struct sigaction sa{};
        sa.sa_sigaction = crash;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigaction(s, &sa, nullptr);
        nx::log("app: signal %d had another handler: the game's own is back on top", s);
    }
}

void crash(int sig, siginfo_t* info, void* uc) {
    if ((sig == SIGSEGV || sig == SIGBUS) && nx::plat::write_watch_fault(info->si_addr)) return;  // write_watch.cpp
    nx::log("CRASH: signal %d, fault address %p", sig, info->si_addr);
    if (nx::self_thread()) {
        nx::CPU& c = nx::current_cpu();
        nx::log("  guest lr %s  sp %llx", nx::describe(c.x[30]).c_str(), (unsigned long long)c.x[31]);
        for (int k = 0; k < 32; k += 4)
            nx::log("  x%-2d %016llx %016llx %016llx %016llx", k, (unsigned long long)c.x[k],
                    (unsigned long long)c.x[k + 1], (unsigned long long)c.x[k + 2], (unsigned long long)c.x[k + 3]);
        nx::backtrace(c);
        nx::log_recent_files();
    }
    // Hand the signal to the previous handler, Android's debuggerd: it logs the host backtrace (a tombstone).
    const struct sigaction& prev = g_previous[sig];
    if (prev.sa_flags & SA_SIGINFO) {
        if (prev.sa_sigaction) prev.sa_sigaction(sig, info, uc);
    } else if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN && prev.sa_handler) {
        prev.sa_handler(sig);
    }
    _exit(128 + sig);
}

void game_thread(void*) {
    try {
        nx::boot();
    } catch (const nx::LongJmp& j) {
        nx::fatal("longjmp to buffer %llx with no setjmp frame", (unsigned long long)j.buf);
    } catch (const std::exception& e) {
        nx::fatal("host exception: %s", e.what());
    }
}

void request_immersive();  // below: runs on the UI thread

// android_main's thread, attached to Java for good (as gamepad_connected): the panel's refresh rate now, 0 if unknown.
int read_refresh_rate(android_app* app) {
    static JNIEnv* env = nullptr;
    if (!env && app->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return 0;
    int value = 0;
    jobject activity = app->activity->clazz;
    jclass ac = env->GetObjectClass(activity);
    jmethodID wm_m = env->GetMethodID(ac, "getWindowManager", "()Landroid/view/WindowManager;");
    jobject wm = wm_m ? env->CallObjectMethod(activity, wm_m) : nullptr;
    if (wm && !env->ExceptionCheck()) {
        jclass wc = env->GetObjectClass(wm);
        jmethodID disp_m = env->GetMethodID(wc, "getDefaultDisplay", "()Landroid/view/Display;");  // minSdk 29
        jobject disp = disp_m ? env->CallObjectMethod(wm, disp_m) : nullptr;
        if (disp && !env->ExceptionCheck()) {
            jclass dc = env->GetObjectClass(disp);
            jmethodID rate_m = env->GetMethodID(dc, "getRefreshRate", "()F");
            const float rate = rate_m ? env->CallFloatMethod(disp, rate_m) : 0.0f;
            if (!env->ExceptionCheck() && rate >= 20.0f && rate <= 500.0f) value = int(std::lround(rate));
            env->DeleteLocalRef(dc);
        }
        if (disp) env->DeleteLocalRef(disp);
        env->DeleteLocalRef(wc);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (wm) env->DeleteLocalRef(wm);
    env->DeleteLocalRef(ac);
    return value;
}

// The physical game controllers connected (InputDevice: a gamepad or joystick source, not virtual), with their names
// and USB/Bluetooth ids, through JNI on android_main's thread.
std::vector<nx::plat::GamepadInfo> gamepads_connected(android_app* app) {
    std::vector<nx::plat::GamepadInfo> pads;
    static JNIEnv* env = nullptr;
    if (!env && app->activity->vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return pads;
    jclass dev = env->FindClass("android/view/InputDevice");
    if (!dev || env->ExceptionCheck()) return env->ExceptionClear(), pads;
    jmethodID ids_m = env->GetStaticMethodID(dev, "getDeviceIds", "()[I");
    jmethodID get_m = env->GetStaticMethodID(dev, "getDevice", "(I)Landroid/view/InputDevice;");
    jmethodID src_m = env->GetMethodID(dev, "getSources", "()I");
    jmethodID virt_m = env->GetMethodID(dev, "isVirtual", "()Z");
    jmethodID name_m = env->GetMethodID(dev, "getName", "()Ljava/lang/String;");
    jmethodID vendor_m = env->GetMethodID(dev, "getVendorId", "()I");
    jmethodID product_m = env->GetMethodID(dev, "getProductId", "()I");
    if (ids_m && get_m && src_m && virt_m && name_m && vendor_m && product_m) {
        auto ids = static_cast<jintArray>(env->CallStaticObjectMethod(dev, ids_m));
        jsize n = ids ? env->GetArrayLength(ids) : 0;
        jint* v = n ? env->GetIntArrayElements(ids, nullptr) : nullptr;
        for (jsize k = 0; k < n; k++) {
            jobject d = env->CallStaticObjectMethod(dev, get_m, v[k]);
            if (!d) continue;
            const jint src = env->CallIntMethod(d, src_m);
            const bool virt = env->CallBooleanMethod(d, virt_m);
            if (!virt && ((src & 0x401) == 0x401 || (src & 0x1000010) == 0x1000010)) {  // SOURCE_GAMEPAD / _JOYSTICK
                nx::plat::GamepadInfo pad{v[k], env->CallIntMethod(d, vendor_m), env->CallIntMethod(d, product_m), {}};
                if (auto name = static_cast<jstring>(env->CallObjectMethod(d, name_m))) {
                    if (const char* c = env->GetStringUTFChars(name, nullptr)) {
                        pad.name = c;
                        env->ReleaseStringUTFChars(name, c);
                    }
                    env->DeleteLocalRef(name);
                }
                pads.push_back(std::move(pad));
            }
            env->DeleteLocalRef(d);
        }
        if (v) env->ReleaseIntArrayElements(ids, v, JNI_ABORT);
        if (ids) env->DeleteLocalRef(ids);
    }
    if (env->ExceptionCheck()) env->ExceptionClear(), pads.clear();
    env->DeleteLocalRef(dev);
    return pads;
}

void on_cmd(android_app* app, int32_t cmd) {
    using namespace nx::plat;
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            g_window = app->window;
            g_window_gen++;
            g_visible = true;
            g_shown_count++;
            request_immersive();
            break;
        case APP_CMD_TERM_WINDOW:  // the window goes away once this returns
            g_window = nullptr;
            g_visible = false;
            break;
        case APP_CMD_GAINED_FOCUS:
            g_visible = g_window != nullptr;
            g_shown_count++;
            request_immersive();  // bars shown by a swipe hide again
            rumble_focused(true);
            break;
        case APP_CMD_LOST_FOCUS:
            rumble_focused(false);
            input_lost();
            break;
        case APP_CMD_PAUSE:  // home, app switcher, screen off: the game holds (no window), so does its sound
            nx::plat::driver_trial_paused(true);  // Android or the player may end the app from there: no fault of the driver
            audio_pause(true);
            rumble_resumed(false);
            input_lost();
            thermal_pause(true);  // and the phone gets the system's clock caps back
            nx::game_clock_save();  // a faster clock's gained time: Android may end the app from the background
            break;
        case APP_CMD_RESUME:
            nx::plat::driver_trial_paused(false);
            keep_signal_handlers();  // back from Nextendo's sign-in screen, whose WebView may have set its own
            audio_pause(false);
            rumble_resumed(true);
            thermal_pause(false);
            break;
    }
}

}  // namespace

// ---- immersive mode: the status and navigation bars hidden (a swipe from an edge shows them for a moment) --------
// Only the UI thread may touch the window's views; android_main runs on another. Our ANativeActivity_onCreate (on
// the UI thread) registers a pipe with the UI thread's looper: writing a byte to it runs the request there.

extern "C" void glue_ANativeActivity_onCreate(ANativeActivity* activity, void* saved, size_t size);

namespace {

ANativeActivity* g_activity = nullptr;
int g_ui_pipe[2] = {-1, -1};

void hide_system_bars(JNIEnv* env, jobject activity) {
    jclass act = env->GetObjectClass(activity);
    jobject window = env->CallObjectMethod(activity, env->GetMethodID(act, "getWindow", "()Landroid/view/Window;"));
    if (env->ExceptionCheck() || !window) {
        env->ExceptionClear();
        return;
    }
    jclass winc = env->GetObjectClass(window);
    jmethodID get_ctl = env->GetMethodID(winc, "getInsetsController", "()Landroid/view/WindowInsetsController;");
    if (env->ExceptionCheck()) env->ExceptionClear();
    jobject ctl = get_ctl ? env->CallObjectMethod(window, get_ctl) : nullptr;
    if (env->ExceptionCheck()) env->ExceptionClear(), ctl = nullptr;
    if (ctl) {  // Android 11+
        jclass cc = env->GetObjectClass(ctl);
        jclass types = env->FindClass("android/view/WindowInsets$Type");
        jint bars = env->CallStaticIntMethod(types, env->GetStaticMethodID(types, "systemBars", "()I"));
        env->CallVoidMethod(ctl, env->GetMethodID(cc, "setSystemBarsBehavior", "(I)V"), 2);  // show transient by swipe
        env->CallVoidMethod(ctl, env->GetMethodID(cc, "hide", "(I)V"), bars);
    } else {  // Android 10: immersive sticky | hide navigation | fullscreen | layout stable/hide navigation/fullscreen
        jobject decor = env->CallObjectMethod(window, env->GetMethodID(winc, "getDecorView", "()Landroid/view/View;"));
        if (decor)
            env->CallVoidMethod(decor, env->GetMethodID(env->GetObjectClass(decor), "setSystemUiVisibility", "(I)V"), 0x1706);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
}

// ---- the phone's keyboard for the settings screen's text fields (android/java/.../TextInput.java) ----------------
// NativeActivity's own view is no text editor and never has the focus, so the system keyboard did not come up for it
// (One UI: Discord, 0.9.0), and nothing typed reached the field. A TextInput view, added to the activity on the UI thread
// the first time a field is edited, takes the focus and the keyboard while one is; what is typed comes back through its
// native methods (registered here: the library is NativeActivity's, not loaded by its class loader), on the UI thread,
// into the settings screen's input queue (ui.cpp).
jobject g_text_view = nullptr;  // UI thread only: a global reference, dropped with its activity
jmethodID g_text_show = nullptr, g_text_hide = nullptr;
enum : char { kUiBars = 1, kUiKeyboardShow = 2, kUiKeyboardHide = 3 };  // the bytes of the UI thread's pipe

void JNICALL text_typed(JNIEnv* env, jclass, jbyteArray utf8) {
    const jsize n = utf8 ? env->GetArrayLength(utf8) : 0;
    if (n <= 0) return;
    std::string s(size_t(n), '\0');
    env->GetByteArrayRegion(utf8, 0, n, reinterpret_cast<jbyte*>(s.data()));
    nx::ui::ui_text_input(s.c_str());
}

void JNICALL text_key(JNIEnv*, jclass, jint code) {
    switch (code) {
        case AKEYCODE_DEL: nx::ui::ui_text_key(nx::ui::TextKey::Backspace); break;
        case AKEYCODE_FORWARD_DEL: nx::ui::ui_text_key(nx::ui::TextKey::Delete); break;
        case AKEYCODE_ENTER: nx::ui::ui_text_key(nx::ui::TextKey::Enter); break;
        default: break;
    }
}

// The activity's TextInput, made on first use; null when it cannot be (logged once).
jobject text_view(JNIEnv* env, jobject activity) {
    static bool failed = false;
    if (g_text_view || failed) return g_text_view;
    if (env->PushLocalFrame(16) != JNI_OK) return env->ExceptionClear(), nullptr;
    // Each step stops at a Java exception (a JNI call with one pending is not allowed).
    auto ok = [&](const void* p) {
        if (env->ExceptionCheck()) return env->ExceptionClear(), false;
        return p != nullptr;
    };
    jobject view = nullptr;
    jclass actc = env->GetObjectClass(activity);
    // The app's own classes come from the activity's class loader: FindClass on this thread sees the system's only.
    jmethodID get_loader = env->GetMethodID(actc, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject loader = ok(get_loader) ? env->CallObjectMethod(activity, get_loader) : nullptr;
    jclass loaderc = ok(loader) ? env->FindClass("java/lang/ClassLoader") : nullptr;
    jmethodID load = ok(loaderc) ? env->GetMethodID(loaderc, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;") : nullptr;
    jstring name = ok(load) ? env->NewStringUTF("io.github.acnhrecomp.TextInput") : nullptr;
    auto cls = static_cast<jclass>(ok(name) ? env->CallObjectMethod(loader, load, name) : nullptr);
    if (ok(cls)) {
        static const JNINativeMethod methods[] = {
            {"nativeText", "([B)V", reinterpret_cast<void*>(text_typed)},
            {"nativeKey", "(I)V", reinterpret_cast<void*>(text_key)},
        };
        const bool registered = env->RegisterNatives(cls, methods, 2) == JNI_OK;
        jmethodID ctor = ok(registered ? cls : nullptr) ? env->GetMethodID(cls, "<init>", "(Landroid/content/Context;)V") : nullptr;
        g_text_show = ok(ctor) ? env->GetMethodID(cls, "show", "()V") : nullptr;
        g_text_hide = ok(g_text_show) ? env->GetMethodID(cls, "hide", "()V") : nullptr;
        jobject v = ok(g_text_hide) ? env->NewObject(cls, ctor, activity) : nullptr;
        // 1 x 1 pixel in the corner, over NativeActivity's view (it draws nothing).
        jclass lpc = ok(v) ? env->FindClass("android/view/ViewGroup$LayoutParams") : nullptr;
        jmethodID lpi = ok(lpc) ? env->GetMethodID(lpc, "<init>", "(II)V") : nullptr;
        jobject lp = ok(lpi) ? env->NewObject(lpc, lpi, jint(1), jint(1)) : nullptr;
        jmethodID add = ok(lp) ? env->GetMethodID(actc, "addContentView",
                                                    "(Landroid/view/View;Landroid/view/ViewGroup$LayoutParams;)V")
                               : nullptr;
        if (ok(add)) {
            env->CallVoidMethod(activity, add, v, lp);
            if (ok(v)) view = env->NewGlobalRef(v);
        }
    }
    env->PopLocalFrame(nullptr);
    if (!view) {
        failed = true;
        nx::log("android: no TextInput view; the settings screen's text fields get no system keyboard");
        return nullptr;
    }
    g_text_view = view;
    return view;
}

void soft_keyboard(JNIEnv* env, jobject activity, bool show) {
    jobject v = show ? text_view(env, activity) : g_text_view;
    if (!v) return;
    env->CallVoidMethod(v, show ? g_text_show : g_text_hide);
    if (env->ExceptionCheck()) env->ExceptionClear();
    nx::log("android: system keyboard %s", show ? "asked for" : "put away");
}

int on_ui_request(int fd, int, void*) {
    char buf[16];
    ssize_t n;
    bool bars = false;
    char keyboard = 0;  // the last keyboard request read: show or hide
    while ((n = read(fd, buf, sizeof buf)) > 0)
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == kUiKeyboardShow || buf[i] == kUiKeyboardHide) keyboard = buf[i];
            else bars = true;
        }
    if (!g_activity) return 1;
    if (keyboard) soft_keyboard(g_activity->env, g_activity->clazz, keyboard == kUiKeyboardShow);
    // The keyboard can bring the navigation bar up with it: hidden again once it has gone.
    if (bars || keyboard == kUiKeyboardHide) hide_system_bars(g_activity->env, g_activity->clazz);
    return 1;
}

void ui_thread_request(char what) {
    if (g_ui_pipe[1] >= 0) (void)write(g_ui_pipe[1], &what, 1);
}

void request_immersive() { ui_thread_request(kUiBars); }

}  // namespace

// Frames presented so far, for the launcher's FPS counter (GameActivity.nativeFrames, in the game's own process).
extern "C" JNIEXPORT jlong JNICALL Java_io_github_belmantegu_wonderrecomp_GameActivity_nativeFrames(JNIEnv*, jclass) {
    return jlong(nx::g_frame.load());
}

// The home screen (android/java/.../Home.java) checks the game folder the player picked with this before starting
// the game: "" when lib<game>_game.so loads from it, else why not.
extern "C" JNIEXPORT jstring JNICALL Java_io_github_acnhrecomp_Home_nativeLoadGame(JNIEnv* env, jclass, jstring folder,
                                                                                  jstring files) {
    auto str = [&](jstring js) {
        std::string out;
        if (const char* cs = js ? env->GetStringUTFChars(js, nullptr) : nullptr) out = cs, env->ReleaseStringUTFChars(js, cs);
        return out;
    };
    return env->NewStringUTF(nx::plat::load_game(str(folder), str(files)).c_str());
}

// Back to the home screen with why the game cannot start (its game library did not load).
static void open_home(android_app* app, const std::string& why) {
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);
    jclass intentc = env->FindClass("android/content/Intent");
    jobject intent = env->NewObject(intentc, env->GetMethodID(intentc, "<init>", "()V"));
    env->CallObjectMethod(intent, env->GetMethodID(intentc, "setClassName",
                                                   "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"),
                          env->NewStringUTF(nx::game::kInfo.android_package),
                          env->NewStringUTF("io.github.acnhrecomp.Home"));
    env->CallObjectMethod(intent, env->GetMethodID(intentc, "putExtra",
                                                   "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"),
                          env->NewStringUTF("error"), env->NewStringUTF(why.c_str()));
    jclass actc = env->GetObjectClass(app->activity->clazz);
    env->CallVoidMethod(app->activity->clazz, env->GetMethodID(actc, "startActivity", "(Landroid/content/Intent;)V"), intent);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

extern "C" JNIEXPORT void ANativeActivity_onCreate(ANativeActivity* activity, void* saved, size_t size) {
    g_activity = activity;
    if (g_text_view) {  // the last activity's: a new one gets its own when a field is edited
        activity->env->DeleteGlobalRef(g_text_view);
        g_text_view = nullptr;
    }
    if (g_ui_pipe[0] < 0 && pipe2(g_ui_pipe, O_NONBLOCK | O_CLOEXEC) == 0)
        ALooper_addFd(ALooper_forThread(), g_ui_pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_ui_request, nullptr);
    glue_ANativeActivity_onCreate(activity, saved, size);
}

// All-files access (Android 11+): needed to read Internal storage/<game title>. Asks for it by opening the system page.
static bool has_all_files_access(android_app* app) {
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);
    jclass envc = env->FindClass("android/os/Environment");
    jmethodID m = env->GetStaticMethodID(envc, "isExternalStorageManager", "()Z");
    bool ok = m && env->CallStaticBooleanMethod(envc, m);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return ok;
}

static void request_all_files_access(android_app* app) {
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);
    jclass uric = env->FindClass("android/net/Uri");
    jobject uri = env->CallStaticObjectMethod(uric, env->GetStaticMethodID(uric, "parse", "(Ljava/lang/String;)Landroid/net/Uri;"),
                                              env->NewStringUTF((std::string("package:") + nx::game::kInfo.android_package).c_str()));
    jclass intentc = env->FindClass("android/content/Intent");
    jobject intent = env->NewObject(intentc, env->GetMethodID(intentc, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V"),
                                    env->NewStringUTF("android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION"), uri);
    jclass actc = env->GetObjectClass(app->activity->clazz);
    env->CallVoidMethod(app->activity->clazz, env->GetMethodID(actc, "startActivity", "(Landroid/content/Intent;)V"), intent);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

static std::string native_library_dir(android_app* app) {
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);
    jobject act = app->activity->clazz;
    jobject info = env->CallObjectMethod(act, env->GetMethodID(env->GetObjectClass(act), "getApplicationInfo",
                                                               "()Landroid/content/pm/ApplicationInfo;"));
    if (env->ExceptionCheck() || !info) return env->ExceptionClear(), "";
    jfieldID f = env->GetFieldID(env->GetObjectClass(info), "nativeLibraryDir", "Ljava/lang/String;");
    auto js = static_cast<jstring>(env->GetObjectField(info, f));
    std::string out;
    if (const char* cs = js ? env->GetStringUTFChars(js, nullptr) : nullptr) out = cs, env->ReleaseStringUTFChars(js, cs);
    return out;
}

static bool has_data(const std::string& root) { return access((root + "/analysis/main.bin").c_str(), R_OK) == 0; }

// The app's own folders on every storage volume, the phone's first and then memory cards
// (Context.getExternalFilesDirs(null)): the app may not list /storage, but it reads these without any permission.
static std::vector<std::string> external_files_dirs(android_app* app) {
    std::vector<std::string> out;
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);
    jobject act = app->activity->clazz;
    jclass c = env->GetObjectClass(act);
    jmethodID m = env->GetMethodID(c, "getExternalFilesDirs", "(Ljava/lang/String;)[Ljava/io/File;");
    auto dirs = m ? static_cast<jobjectArray>(env->CallObjectMethod(act, m, nullptr)) : nullptr;
    if (env->ExceptionCheck()) env->ExceptionClear(), dirs = nullptr;
    for (jsize i = 0; dirs && i < env->GetArrayLength(dirs); i++) {
        jobject f = env->GetObjectArrayElement(dirs, i);
        if (!f) continue;  // a volume not mounted now
        jmethodID path = env->GetMethodID(env->GetObjectClass(f), "getAbsolutePath", "()Ljava/lang/String;");
        auto js = static_cast<jstring>(env->CallObjectMethod(f, path));
        if (const char* cs = js ? env->GetStringUTFChars(js, nullptr) : nullptr) {
            out.emplace_back(cs);
            env->ReleaseStringUTFChars(js, cs);
        }
        env->DeleteLocalRef(f);
    }
    return out;  // the thread stays attached, as for the other calls here
}

#ifdef NX_PGO_GENERATE
// An instrumented build (NX_PGO=generate, CMakeLists.txt): the counters go to <data folder>/acnh.profraw after
// NX_PGO_SECONDS (240) of play, and again every minute after (the app is never exited normally).
extern "C" void __llvm_profile_set_filename(const char*);
extern "C" int __llvm_profile_write_file(void);
static void pgo_writer(void*) {
    const char* e = std::getenv("NX_PGO_SECONDS");
    nx::plat::sleep_ns(int64_t(e ? std::atoi(e) : 240) * 1'000'000'000);
    static std::string path = nx::plat::data_root() + "/acnh.profraw";
    for (;;) {
        __llvm_profile_set_filename(path.c_str());
        int r = __llvm_profile_write_file();
        nx::log("pgo: profile written to %s (%d)", path.c_str(), r);
        nx::plat::sleep_ns(60'000'000'000);
    }
}
#endif

extern "C" void android_main(android_app* app) {
    using namespace nx::plat;
    g_app = app;
    // Game data: Internal storage/<game title> (put there by the player, needs all-files access) or the app's own
    // external files folder (adb push).
    // The folder picked on the home screen (games/<game>/java Home.java writes <files>/data_root.txt) comes first.
    g_native_lib_dir = native_library_dir(app);
    g_cache_dir = app->activity->internalDataPath ? app->activity->internalDataPath : "";
    std::string chosen;
    if (app->activity->internalDataPath) {
        std::ifstream f(std::string(app->activity->internalDataPath) + "/data_root.txt");
        std::getline(f, chosen);
        while (!chosen.empty() && (chosen.back() == '\r' || chosen.back() == '\n' || chosen.back() == ' ')) chosen.pop_back();
    }
    const std::string shared = !chosen.empty() ? chosen : std::string("/storage/emulated/0/") + nx::game::kInfo.title;
    std::string own = app->activity->externalDataPath ? app->activity->externalDataPath : shared;
    // The app's folder on a memory card, where the data (10 GB for ACNH) usually goes: the phone's own storage is
    // smaller. The first folder that has the data wins, the phone's own first.
    if (!has_data(own))
        for (const std::string& d : external_files_dirs(app))
            if (has_data(d)) {
                own = d;
                break;
            }
    if (!has_data(own) && !has_all_files_access(app)) {
        request_all_files_access(app);
        while (!has_all_files_access(app)) {  // keep the app responsive until the switch is turned on
            int events;
            android_poll_source* src;
            while (ALooper_pollOnce(100, nullptr, &events, reinterpret_cast<void**>(&src)) >= 0) {
                if (src) src->process(app, src);
                if (app->destroyRequested) nx::log_flush(), _exit(0);
            }
        }
    }
    // The picked folder wins over the app's own one; else the own one (adb push), else Internal storage/<title>.
    g_root = !chosen.empty() && has_data(chosen) ? chosen : has_data(own) ? own : shared;
    // The home screen loaded the game from the folder it was given just before: that folder wins. Choosing another
    // here (data_root.txt not written, its main.bin not readable from here, a copy in the app's own folder) only made
    // load_game ask for a restart, which came back on every start (Discord, 0.9.0).
    std::string passed_over;  // logged below, once the log is opened in the right folder (its first line opens it)
    if (std::string loaded = loaded_game_folder(); !loaded.empty() && loaded != g_root) {
        passed_over = g_root;
        g_root = loaded;
    }
    // config.txt's NX_* lines become environment variables (the NVN layer reads its switches with getenv), without
    // overriding a variable already set. Android defaults: handheld (720p, the lighter GPU load).
    {
        std::ifstream f(g_root + "/config.txt");
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            auto eq = line.find('=');
            // NX_* for the runtime; TU_* / MESA_* / FD_* for Turnip (read when the driver loads, later).
            bool ours = line.rfind("NX_", 0) == 0 || line.rfind("TU_", 0) == 0 || line.rfind("MESA_", 0) == 0 ||
                        line.rfind("FD_", 0) == 0 || line.rfind("IR3_", 0) == 0;  // IR3_*: Turnip's shader compiler
            if (ours && eq != std::string::npos)
                setenv(line.substr(0, eq).c_str(), line.substr(eq + 1).c_str(), 0);
        }
        // NX_HANDHELD=0 in config.txt (the launcher's TV mode): docked, 1080p. svc_am.cpp tests only whether the variable
        // exists, so "0" must remove it.
        if (const char* h = getenv("NX_HANDHELD"); h && h[0] == '0')
            unsetenv("NX_HANDHELD");
        else
            setenv("NX_HANDHELD", "1", 0);
    }
    // config.ini (the settings screen's file, as on the other platforms): NX_* defaults for what config.txt left unset.
    // Without it the game language, frame generation and the frame rate chosen there were ignored on Android.
    nx::config_apply();
    // For the texts before the settings screen is there (the GPU driver's notice). Here, on a thread Java knows: "auto"
    // asks it for the phone's language, which would leave a game thread attached, and that aborts when it ends.
    nx::ui::ui_set_language(nx::config_get("ui.language", "auto"));
    // The heap (scudo) zero-fills every allocation and gives freed pages back at once by default: in the replay, a
    // memset under each allocation and madvise churn (docs/nvn/android-perf/PLAN.md, phase 2). NX_MALLOC_TUNE=0: as
    // the system set it.
    if (const char* e = getenv("NX_MALLOC_TUNE"); !(e && e[0] == '0')) {
        int zero = mallopt(M_BIONIC_ZERO_INIT, 0), decay = mallopt(M_DECAY_TIME, 1);
        nx::log("heap: zero-fill off (%d), page release delayed (%d)", zero, decay);
    }
    start_memory_guard();
    gpu_turbo();
    thermal_start();  // thermal.cpp: the thermal mode, and the clock caps on a rooted phone (NX_ROOT_CLOCKS=1)
    app->onAppCmd = on_cmd;
    app->onInputEvent = on_input;
    // NX_SHOW_WHEN_LOCKED=1 (unattended test runs, tools/wonder_phone_course.sh): shown over the lock screen and turning
    // the screen on, as an alarm app; the phone itself stays locked.
    uint32_t flags = AWINDOW_FLAG_KEEP_SCREEN_ON | AWINDOW_FLAG_FULLSCREEN;
    if (const char* e = getenv("NX_SHOW_WHEN_LOCKED"); e && e[0] == '1')
        flags |= AWINDOW_FLAG_SHOW_WHEN_LOCKED | AWINDOW_FLAG_TURN_SCREEN_ON;
    ANativeActivity_setWindowFlags(app->activity, flags, 0);

    struct sigaction sa{};
    sa.sa_sigaction = crash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(s, &sa, &g_previous[s]);

    nx::log("%s (Switch recomp) on Android, data at %s (own folder %s: %s)", nx::game::kInfo.title, g_root.c_str(),
            own.c_str(), has_data(own) ? "has the data" : "no analysis/main.bin");
    if (!passed_over.empty())
        nx::log("app: the folder the home screen loaded, not %s (data_root.txt or its access disagreed)", passed_over.c_str());
    if (std::string why = load_game(g_root, g_cache_dir); !why.empty()) {
        nx::log("game library: %s", why.c_str());
        open_home(app, why);
        ANativeActivity_finish(app->activity);
        while (!app->destroyRequested) {  // the home screen lives in this process: no _exit
            int events;
            android_poll_source* src;
            if (ALooper_pollOnce(100, nullptr, &events, reinterpret_cast<void**>(&src)) >= 0 && src) src->process(app, src);
        }
        return;
    }
    static bool started = false;
    for (;;) {
        int events;
        android_poll_source* src;
        while (ALooper_pollOnce(started ? 0 : 50, nullptr, &events, reinterpret_cast<void**>(&src)) >= 0) {
            if (src) src->process(app, src);
            if (app->destroyRequested) nx::log_flush(), _exit(0);
        }
        if (!started && g_window) {
            started = true;
#ifdef NX_PGO_GENERATE
            start_thread(pgo_writer, nullptr, 1 << 20);
#endif
            start_thread(game_thread, nullptr, 256ull << 20);  // the guest main thread; deep host recursion
        }
        if (started) sleep_ns(2'000'000);
        // The phone's keyboard while one of the settings screen's text fields is being edited (TextInput.java). It is
        // asked for once the edit has lasted a moment with no finger on the screen (a drag that starts on the field
        // scrolls the page and ends the edit: the keyboard would flash), and again after each later tap that leaves the
        // field edited (the player may have put it away with Back; a tap elsewhere ends the edit instead).
        {
            constexpr uint64_t kSettleNs = 150'000'000;
            static bool keyboard = false;
            static uint64_t since = 0, tap_ns = 0, taps_seen = 0, taps_shown = 0;
            const uint64_t now = monotonic_ns(), taps = ui_taps();
            if (taps != taps_seen) taps_seen = taps, tap_ns = now;
            if (!nx::ui::ui_text_field()) {
                since = 0;
                if (keyboard) keyboard = false, ui_thread_request(kUiKeyboardHide);
            } else {
                if (!since) since = now;
                const bool settled = !ui_finger_down() && now - since > kSettleNs && now - tap_ns > kSettleNs;
                if (settled && (!keyboard || taps != taps_shown)) {
                    keyboard = true;
                    taps_shown = taps;
                    ui_thread_request(kUiKeyboardShow);
                }
            }
        }
        // The Amiibo tab's file pick (pick_file), whether or not the settings screen is open or the game reads the
        // controller when it answers, and a tag loaded while the game scans. Here and not in read_pad, which runs on a
        // game thread with the HID's lock held: an answer reads and writes files. Only a pending pick costs anything,
        // and it looks for its answer 10 times a second.
        if (started) {
            static uint64_t next_pick_poll = 0;
            if (const uint64_t now = monotonic_ns(); now >= next_pick_poll) {
                next_pick_poll = now + 100'000'000;
                nx::ui::amiibo_importer_poll();
            }
            nx::nfp_host::poll();
        }
        // Every second: the panel's refresh rate (display_refresh_hz: the frames' pacing).
        static uint64_t next_refresh_poll = 0;
        if (uint64_t now = monotonic_ns(); now >= next_refresh_poll) {
            next_refresh_poll = now + 1'000'000'000;
            if (const int hz = read_refresh_rate(app); hz && hz != nx::plat::g_refresh_hz.load(std::memory_order_relaxed)) {
                nx::log("display: %d Hz", hz);
                nx::plat::g_refresh_hz.store(hz, std::memory_order_relaxed);
                nx::plat::g_shown_count++;
            }
        }
        // Every 2 s: whether a game controller is connected (the touch controls hide while one is).
        static uint64_t next_pad_poll = 0;
        if (uint64_t now = monotonic_ns(); now >= next_pad_poll) {
            next_pad_poll = now + 2'000'000'000;
            set_gamepads(gamepads_connected(app));
        }
    }
}

namespace nx {
void cpu_profile_register(const char*) {}  // the sampling profiler is macOS and Linux only (cpu_profile.cpp)
}  // namespace nx
