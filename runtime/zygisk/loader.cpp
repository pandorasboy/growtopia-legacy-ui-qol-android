#include <sys/types.h>
#include <stdint.h>
#include <jni.h>
#include <android/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zygisk.hpp"

#define LOG_TAG "GrowSlopZygisk"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

static constexpr const char *kTargetPackage = "com.rtsoft.growtopia";
static constexpr const char *kHudLibrary = "libclassic562.so";
static constexpr size_t kMaxHudLibrarySize = 16 * 1024 * 1024;

static JavaVM *g_vm = nullptr;
static unsigned char *g_hud_bytes = nullptr;
static size_t g_hud_size = 0;
static char g_app_data_dir[PATH_MAX] = {};
static bool g_target_process = false;

static bool copyJavaString(JNIEnv *env, jstring value, char *output, size_t capacity) {
    if (!env || !value || !output || capacity == 0) return false;
    const char *utf = env->GetStringUTFChars(value, nullptr);
    if (!utf) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return false;
    }
    const int written = snprintf(output, capacity, "%s", utf);
    env->ReleaseStringUTFChars(value, utf);
    return written > 0 && static_cast<size_t>(written) < capacity;
}

static bool readHudFromModule(zygisk::Api *api) {
    const int module_dir = api->getModuleDir();
    if (module_dir < 0) {
        LOGE("Zygisk could not provide the module directory");
        return false;
    }

    const int fd = openat(module_dir, kHudLibrary, O_RDONLY | O_CLOEXEC);
    close(module_dir);
    if (fd < 0) {
        LOGE("Cannot open %s from the installed module: errno=%d", kHudLibrary, errno);
        return false;
    }

    struct stat st {};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || static_cast<uint64_t>(st.st_size) > kMaxHudLibrarySize) {
        LOGE("The bundled HUD library has an invalid size or file type");
        close(fd);
        return false;
    }

    const size_t size = static_cast<size_t>(st.st_size);
    unsigned char *bytes = static_cast<unsigned char *>(malloc(size));
    if (!bytes) {
        LOGE("Not enough memory to stage the HUD library");
        close(fd);
        return false;
    }

    size_t offset = 0;
    while (offset < size) {
        const ssize_t count = read(fd, bytes + offset, size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            LOGE("Could not read the complete HUD library");
            free(bytes);
            close(fd);
            return false;
        }
        offset += static_cast<size_t>(count);
    }
    close(fd);

    g_hud_bytes = bytes;
    g_hud_size = size;
    LOGI("Staged the existing %s (%zu bytes)", kHudLibrary, size);
    return true;
}

static bool writeHudIntoAppData(char *library_path, size_t path_capacity) {
    char files_dir[PATH_MAX];
    char runtime_dir[PATH_MAX];

    if (snprintf(files_dir, sizeof(files_dir), "%s/files", g_app_data_dir) >=
            static_cast<int>(sizeof(files_dir)) ||
        snprintf(runtime_dir, sizeof(runtime_dir), "%s/growslop-runtime", files_dir) >=
            static_cast<int>(sizeof(runtime_dir)) ||
        snprintf(library_path, path_capacity, "%s/%s", runtime_dir, kHudLibrary) >=
            static_cast<int>(path_capacity)) {
        LOGE("The app data path is too long");
        return false;
    }

    if (mkdir(files_dir, 0700) != 0 && errno != EEXIST) {
        LOGE("Cannot create the app files directory: errno=%d", errno);
        return false;
    }
    if (mkdir(runtime_dir, 0700) != 0 && errno != EEXIST) {
        LOGE("Cannot create the GrowSlop runtime directory: errno=%d", errno);
        return false;
    }

    const int fd = open(library_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
    if (fd < 0) {
        LOGE("Cannot stage HUD library in app-private storage: errno=%d", errno);
        return false;
    }

    size_t offset = 0;
    while (offset < g_hud_size) {
        const ssize_t count = write(fd, g_hud_bytes + offset, g_hud_size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            LOGE("Could not write the complete HUD library");
            close(fd);
            return false;
        }
        offset += static_cast<size_t>(count);
    }

    const bool synced = fsync(fd) == 0;
    const bool executable = fchmod(fd, 0700) == 0;
    close(fd);
    if (!synced || !executable) {
        LOGE("Could not finalize the staged HUD library");
        return false;
    }

    free(g_hud_bytes);
    g_hud_bytes = nullptr;
    g_hud_size = 0;
    return true;
}

static int findGrowtopiaLibrary(struct dl_phdr_info *info, size_t, void *opaque) {
    bool *found = static_cast<bool *>(opaque);
    const char *name = info->dlpi_name;
    if (!name) return 0;

    const size_t length = strlen(name);
    const size_t suffix_length = strlen("/libgrowtopia.so");
    if (strcmp(name, "libgrowtopia.so") == 0 ||
        (length >= suffix_length &&
         strcmp(name + length - suffix_length, "/libgrowtopia.so") == 0)) {
        *found = true;
        return 1;
    }
    return 0;
}

static bool waitForGrowtopiaLibrary() {
    // Main.onCreate loads libgrowtopia.so before nativeInitActivity().
    // Wait for that load to finish so the HUD's existing JNI_OnLoad can
    // perform its build-ID check and install its native hooks.
    for (int attempt = 0; attempt < 900; ++attempt) {
        bool found = false;
        dl_iterate_phdr(findGrowtopiaLibrary, &found);
        if (found) return true;
        usleep(100000);
    }
    return false;
}

static void *loadHudWorker(void *) {
    char library_path[PATH_MAX];
    if (!writeHudIntoAppData(library_path, sizeof(library_path))) return nullptr;

    LOGI("Waiting for the game's native library");
    if (!waitForGrowtopiaLibrary()) {
        LOGW("Timed out waiting for libgrowtopia.so; HUD was not loaded");
        return nullptr;
    }

    dlerror();
    void *handle = dlopen(library_path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char *error = dlerror();
        LOGE("dlopen of the staged HUD library failed: %s", error ? error : "unknown error");
        return nullptr;
    }

    dlerror();
    using JniOnLoad = jint (*)(JavaVM *, void *);
    auto on_load = reinterpret_cast<JniOnLoad>(dlsym(handle, "JNI_OnLoad"));
    const char *symbol_error = dlerror();
    if (!on_load || symbol_error) {
        LOGE("The HUD library does not export JNI_OnLoad: %s",
             symbol_error ? symbol_error : "symbol not found");
        return nullptr;
    }

    JNIEnv *env = nullptr;
    bool attached = false;
    const jint status = g_vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (status == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
            LOGE("Could not attach the loader thread to the Java VM");
            return nullptr;
        }
        attached = true;
    } else if (status != JNI_OK) {
        LOGE("Java VM GetEnv failed: %d", status);
        return nullptr;
    }

    LOGI("Calling the existing HUD library JNI_OnLoad");
    const jint version = on_load(g_vm, nullptr);
    if (attached) g_vm->DetachCurrentThread();

    LOGI("HUD JNI_OnLoad returned 0x%x; check ClassicHUD562 for the build-ID result", version);
    // Keep the handle open: the game's import hooks point into this library.
    return nullptr;
}

class GrowSlopRuntime final : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api *api, JNIEnv *env) override {
        api_ = api;
        if (env && env->GetJavaVM(&g_vm) != JNI_OK) g_vm = nullptr;
    }

    void preAppSpecialize(zygisk::AppSpecializeArgs *args) override {
        if (!api_ || !g_vm || !args || !args->nice_name || !args->app_data_dir) return;

        char process_name[256] = {};
        if (!copyJavaString(envForCurrentThread(), args->nice_name,
                            process_name, sizeof(process_name))) return;
        if (strcmp(process_name, kTargetPackage) != 0) return;

        if (!copyJavaString(envForCurrentThread(), args->app_data_dir,
                            g_app_data_dir, sizeof(g_app_data_dir))) {
            LOGE("Could not read the target app data directory");
            return;
        }

        if (!readHudFromModule(api_)) return;
        g_target_process = true;
        LOGI("Prepared runtime loading for %s", kTargetPackage);
    }

    void postAppSpecialize(const zygisk::AppSpecializeArgs *) override {
        if (!g_target_process || !g_hud_bytes || !g_hud_size || !g_vm) return;

        pthread_t worker {};
        if (pthread_create(&worker, nullptr, loadHudWorker, nullptr) != 0) {
            LOGE("Could not start the HUD loader thread");
            return;
        }
        pthread_detach(worker);
    }

private:
    zygisk::Api *api_ = nullptr;

    JNIEnv *envForCurrentThread() const {
        JNIEnv *env = nullptr;
        if (!g_vm || g_vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) {
            return nullptr;
        }
        return env;
    }
};

REGISTER_ZYGISK_MODULE(GrowSlopRuntime)
