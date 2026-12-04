#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "chat_history.hpp"
#include "chat_prefix.hpp"
#include "chat_spam.hpp"
#include "native_layout.hpp"

#if defined(__ANDROID__)
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {
using Handle = uintptr_t;

// The verified 5.62 Rml::FileInterface virtual layout (including destructor slots).
struct FileInterface {
    virtual ~FileInterface() = default;
    virtual Handle Open(const std::string& path) = 0;
    virtual void Close(Handle file) = 0;
    virtual size_t Read(void* output, size_t count, Handle file) = 0;
    virtual bool Seek(Handle file, long offset, int origin) = 0;
    virtual size_t Tell(Handle file) = 0;
    virtual size_t Length(Handle file) = 0;
    virtual bool LoadFile(const std::string& path, std::string& file) = 0;
};

struct Asset {
    std::string_view path;
    std::string_view content;
};

#include "payload.inc"

const Asset* findAsset(std::string_view path)
{
    if (path.starts_with("/")) {
        path.remove_prefix(1);
    }
    if (path.starts_with("assets/")) {
        path.remove_prefix(7);
    }
    if (!path.starts_with("GameData/UI/")) {
        return nullptr;
    }

    // Rml joins the stylesheet's relative URL to its template directory.
    std::string normalized;
    if (path.find("/.") != std::string_view::npos) {
        for (size_t start = 0; start < path.size();) {
            const size_t separator = path.find('/', start);
            const auto component = path.substr(start, separator - start);
            if (component == "..") {
                const auto end = normalized.rfind('/');
                if (end == std::string::npos) return nullptr;
                normalized.resize(end);
            } else if (!component.empty() && component != ".") {
                if (!normalized.empty()) normalized += '/';
                normalized += component;
            }
            if (separator == std::string_view::npos) break;
            start = separator + 1;
        }
        path = normalized;
    }
    for (const auto& asset : kAssets) {
        if (path == asset.path) {
            return &asset;
        }
    }
    return nullptr;
}

struct Stream {
    const Asset* asset;
    size_t position;
};

class HudFiles final : public FileInterface {
public:
    explicit HudFiles(FileInterface& stock) : stock_(stock) {}

    Handle Open(const std::string& path) override
    {
        const Asset* asset = findAsset(path);
        if (!asset) {
            return stock_.Open(path);
        }
        auto* stream = new Stream{asset, 0};
        const Handle handle = reinterpret_cast<Handle>(stream);
        std::lock_guard lock(mutex_);
        streams_.emplace(handle, stream);
        return handle;
    }

    void Close(Handle file) override
    {
        {
            std::lock_guard lock(mutex_);
            auto found = streams_.find(file);
            if (found != streams_.end()) {
                delete found->second;
                streams_.erase(found);
                return;
            }
        }
        stock_.Close(file);
    }

    size_t Read(void* output, size_t count, Handle file) override
    {
        {
            std::lock_guard lock(mutex_);
            auto found = streams_.find(file);
            if (found != streams_.end()) {
                Stream& stream = *found->second;
                const auto bytes = stream.asset->content.substr(stream.position, count);
                if (!bytes.empty()) {
                    std::memcpy(output, bytes.data(), bytes.size());
                    stream.position += bytes.size();
                }
                return bytes.size();
            }
        }
        return stock_.Read(output, count, file);
    }

    bool Seek(Handle file, long offset, int origin) override
    {
        {
            std::lock_guard lock(mutex_);
            auto found = streams_.find(file);
            if (found != streams_.end()) {
                Stream& stream = *found->second;
                const long length = static_cast<long>(stream.asset->content.size());
                long start = 0;
                if (origin == SEEK_CUR) {
                    start = static_cast<long>(stream.position);
                } else if (origin == SEEK_END) {
                    start = length;
                } else if (origin != SEEK_SET) {
                    return false;
                }
                if (offset < -start || offset > length - start) {
                    return false;
                }
                stream.position = static_cast<size_t>(start + offset);
                return true;
            }
        }
        return stock_.Seek(file, offset, origin);
    }

    size_t Tell(Handle file) override { return getNumber(file, false); }

    size_t Length(Handle file) override { return getNumber(file, true); }

    bool LoadFile(const std::string& path, std::string& file) override
    {
        const Asset* asset = findAsset(path);
        if (!asset) {
            return stock_.LoadFile(path, file);
        }
        file.assign(asset->content);
        return true;
    }

private:
    size_t getNumber(Handle file, bool length)
    {
        {
            std::lock_guard lock(mutex_);
            auto found = streams_.find(file);
            if (found != streams_.end()) {
                return length ? found->second->asset->content.size() : found->second->position;
            }
        }
        return length ? stock_.Length(file) : stock_.Tell(file);
    }

    FileInterface& stock_;
    std::mutex mutex_;
    std::unordered_map<Handle, Stream*> streams_;
};

#if defined(__ANDROID__)
using GetFiles = FileInterface* (*)();
GetFiles getOriginalFiles;
uintptr_t gameBase;

JavaVM* javaVm;
jclass sharedActivity;
jfieldID hideVideoToast;

using AndroidText = void (*)(JNIEnv*, jclass, jstring);
using AndroidKey = void (*)(JNIEnv*, jclass, jint, jint, jint);
AndroidText stockAndroidText;
AndroidKey stockAndroidKey;
jfieldID androidEditor;
jmethodID editorText, editorShown, editableString, encodeString;
jstring utf8Charset;
bool consoleSubmitAvailable;
std::atomic<bool> optionsKeyboardInstalled{false};

enum class EditorOrigin { Other, PanelDone, PanelCancel, ImeDone, HardwareEnter, TextWatcher, Visibility };

jclass throwableClass;
jmethodID throwableConstructor, stackTrace, stackMethodName, stackClassName;
std::atomic<int64_t> chatCloseUntil{0};
std::atomic<bool> classicChatActive{false};

int64_t monotonicMilliseconds()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool javaStringEquals(JNIEnv* env, jstring value, const char* expected)
{
    if (!value) return false;
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (!chars) return false;
    const bool equal = std::strcmp(chars, expected) == 0;
    env->ReleaseStringUTFChars(value, chars);
    return equal;
}

EditorOrigin editorOrigin(JNIEnv* env)
{
    if (!throwableClass || env->PushLocalFrame(16) != JNI_OK) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return EditorOrigin::Other;
    }
    const auto trace = env->NewObject(throwableClass, throwableConstructor);
    const auto callers = trace && !env->ExceptionCheck() ?
        static_cast<jobjectArray>(env->CallObjectMethod(trace, stackTrace)) : nullptr;
    auto result = EditorOrigin::Other;
    if (callers && !env->ExceptionCheck()) {
        const jsize count = std::min<jsize>(env->GetArrayLength(callers), 8);
        for (jsize index = 0; index < count && result == EditorOrigin::Other; ++index) {
            const auto frame = env->GetObjectArrayElement(callers, index);
            if (!frame || env->ExceptionCheck()) break;
            const auto name = static_cast<jstring>(env->CallObjectMethod(frame, stackMethodName));
            if (env->ExceptionCheck()) break;
            const auto owner = static_cast<jstring>(env->CallObjectMethod(frame, stackClassName));
            if (env->ExceptionCheck()) break;
            if (javaStringEquals(env, name, "UpdateEditBoxInView") &&
                javaStringEquals(env, owner, "com.rtsoft.growtopia.SharedActivity")) result = EditorOrigin::Visibility;
            if (javaStringEquals(env, name, "onClick") &&
                javaStringEquals(env, owner, "com.rtsoft.growtopia.SharedActivity$3")) result = EditorOrigin::PanelDone;
            if (javaStringEquals(env, name, "onClick") &&
                javaStringEquals(env, owner, "com.rtsoft.growtopia.SharedActivity$4")) result = EditorOrigin::PanelCancel;
            if (javaStringEquals(env, name, "onEditorAction") &&
                javaStringEquals(env, owner, "com.rtsoft.growtopia.SharedActivity$7")) result = EditorOrigin::ImeDone;
            if (javaStringEquals(env, name, "onKey") &&
                javaStringEquals(env, owner, "com.rtsoft.growtopia.SharedActivity$6")) result = EditorOrigin::HardwareEnter;
            if (javaStringEquals(env, name, "onTextChanged") &&
                javaStringEquals(env, owner, "com.rtsoft.growtopia.SharedActivity$8")) result = EditorOrigin::TextWatcher;
            env->DeleteLocalRef(owner);
            env->DeleteLocalRef(name);
            env->DeleteLocalRef(frame);
            if (env->ExceptionCheck()) break;
        }
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->PopLocalFrame(nullptr);
    return result;
}

void installEditorOrigin(JNIEnv* env)
{
    const auto throwable = env->FindClass("java/lang/Throwable");
    const auto element = env->FindClass("java/lang/StackTraceElement");
    if (throwable && element && !env->ExceptionCheck()) {
        throwableConstructor = env->GetMethodID(throwable, "<init>", "()V");
        stackTrace = env->GetMethodID(throwable, "getStackTrace", "()[Ljava/lang/StackTraceElement;");
        stackMethodName = env->GetMethodID(element, "getMethodName", "()Ljava/lang/String;");
        stackClassName = env->GetMethodID(element, "getClassName", "()Ljava/lang/String;");
        if (throwableConstructor && stackTrace && stackMethodName && stackClassName) {
            throwableClass = static_cast<jclass>(env->NewGlobalRef(throwable));
        }
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (throwable) env->DeleteLocalRef(throwable);
    if (element) env->DeleteLocalRef(element);
}

struct ChatSubmit {
    std::mutex mutex;
    void* console = nullptr;
    void* input = nullptr;
    uint64_t generation = 0;
    std::string pending;
    std::chrono::steady_clock::time_point queuedAt{};
    bool commitRequested = false;
};

ChatSubmit chatSubmit;

void* pointerAt(const void* source, size_t offset)
{
    void* result = nullptr;
    if (source) std::memcpy(&result, static_cast<const unsigned char*>(source) + offset, sizeof(result));
    return result;
}

void chatFocusBegin(void* callback, void* event)
{
    reinterpret_cast<void (*)(void*, void*)>(gameBase + 0x1c56bc4)(callback, event);
    void* console = pointerAt(callback, 8);
    if (!console || !static_cast<const unsigned char*>(console)[0x455]) return;
    const std::lock_guard lock(chatSubmit.mutex);
    chatSubmit.console = console;
    chatSubmit.input = pointerAt(pointerAt(console, 0x3a8), 8);
    ++chatSubmit.generation;
    chatSubmit.pending.clear();
    chatSubmit.commitRequested = false;
}

void chatFocusEnd(void* callback, void* event)
{
    {
        const std::lock_guard lock(chatSubmit.mutex);
        if (chatSubmit.console == pointerAt(callback, 8)) {
            chatSubmit.console = chatSubmit.input = nullptr;
            ++chatSubmit.generation;
            chatSubmit.pending.clear();
            chatSubmit.commitRequested = false;
        }
    }
    reinterpret_cast<void (*)(void*, void*)>(gameBase + 0x1c56c94)(callback, event);
}

jstring androidDraft(JNIEnv* env, jclass activity, bool explicitDone)
{
    const auto editor = env->GetStaticObjectField(activity, androidEditor);
    jstring text = nullptr;
    if (editor && (explicitDone || env->CallBooleanMethod(editor, editorShown))) {
        const auto editable = env->CallObjectMethod(editor, editorText);
        if (editable && !env->ExceptionCheck()) text = static_cast<jstring>(env->CallObjectMethod(editable, editableString));
        if (editable) env->DeleteLocalRef(editable);
    }
    if (editor) env->DeleteLocalRef(editor);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return nullptr;
    }
    return text;
}

std::string keyboardString(JNIEnv* env, jstring value)
{
    if (!value || env->GetStringLength(value) > 120) return {};
    auto bytes = static_cast<jbyteArray>(env->CallObjectMethod(value, encodeString, utf8Charset));
    std::string text;
    if (bytes && !env->ExceptionCheck()) {
        text.resize(static_cast<size_t>(env->GetArrayLength(bytes)));
        if (!text.empty()) env->GetByteArrayRegion(bytes, 0, static_cast<jsize>(text.size()),
            reinterpret_cast<jbyte*>(text.data()));
    }
    if (bytes) env->DeleteLocalRef(bytes);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return {};
    }
    return text;
}

struct AndroidCommit {
    std::string text;
    std::chrono::steady_clock::time_point time{};
    bool swallowEnterRelease = false;
};

thread_local AndroidCommit androidCommit;

struct OptionsDraft {
    std::mutex mutex;
    void* field = nullptr;
    bool keyboardOpen = false;
    uint64_t generation = 0;
    std::optional<std::string> text;
    std::unordered_map<void*, std::string> committed;
};

OptionsDraft optionsDraft;

void captureOptionsDraft(JNIEnv* env, jclass activity, bool done)
{
    uint64_t generation;
    {
        const std::lock_guard lock(optionsDraft.mutex);
        if (!optionsDraft.field || !optionsDraft.keyboardOpen) return;
        generation = optionsDraft.generation;
    }
    const auto origin = editorOrigin(env);
    if (!done && (origin == EditorOrigin::PanelCancel || origin == EditorOrigin::Visibility)) {
        const std::lock_guard lock(optionsDraft.mutex);
        if (generation == optionsDraft.generation) {
            optionsDraft.keyboardOpen = false;
            optionsDraft.text.reset();
        }
        return;
    }
    if (done ? (origin != EditorOrigin::PanelDone && origin != EditorOrigin::ImeDone &&
        origin != EditorOrigin::HardwareEnter) : origin != EditorOrigin::TextWatcher) return;
    std::optional<std::string> text;
    if (jstring draft = androidDraft(env, activity, done)) {
        if (env->GetStringLength(draft) <= 120) text = keyboardString(env, draft);
        env->DeleteLocalRef(draft);
    }
    const std::lock_guard lock(optionsDraft.mutex);
    if (generation != optionsDraft.generation || !optionsDraft.keyboardOpen) return;
    if (done) {
        if (text) optionsDraft.committed.insert_or_assign(optionsDraft.field, std::move(*text));
        optionsDraft.keyboardOpen = false;
        optionsDraft.text.reset();
    } else if (text) {
        optionsDraft.text = std::move(text);
    }
}

void androidText(JNIEnv* env, jclass activity, jstring value)
{
    captureOptionsDraft(env, activity, false);
    if (!classicChatActive.load(std::memory_order_acquire)) {
        stockAndroidText(env, activity, value);
        return;
    }
    const auto now = monotonicMilliseconds();
    if (now < chatCloseUntil.load(std::memory_order_acquire) &&
        editorOrigin(env) == EditorOrigin::Visibility) return;

    // Done's follow-up copy is identified by its Java listener. Stock text
    // input from a new keyboard session must remain eligible even if it
    // matches the preceding message.
    if (!androidCommit.text.empty() && std::chrono::steady_clock::now() - androidCommit.time <
        std::chrono::milliseconds(150) && keyboardString(env, value) == androidCommit.text &&
        editorOrigin(env) == EditorOrigin::PanelDone) {
        androidCommit.text.clear();
        return;
    }
    stockAndroidText(env, activity, value);
}

void androidKey(JNIEnv* env, jclass activity, jint pressed, jint key, jint character)
{
    constexpr jint androidBack = 500000;
    if (pressed == 1 && character == 13 && (key == 13 || key == 0)) {
        captureOptionsDraft(env, activity, true);
    } else if (pressed == 1 && key == androidBack && character == 0) {
        const std::lock_guard lock(optionsDraft.mutex);
        optionsDraft.keyboardOpen = false;
        optionsDraft.text.reset();
    }
    if (!classicChatActive.load(std::memory_order_acquire)) {
        stockAndroidKey(env, activity, pressed, key, character);
        return;
    }
    if (pressed == 1 && key == androidBack && character == 0 &&
        monotonicMilliseconds() < chatCloseUntil.load(std::memory_order_acquire) &&
        editorOrigin(env) == EditorOrigin::Visibility) {
        chatCloseUntil.store(0, std::memory_order_release);
        return;
    }

    const bool enter = character == 13 && (key == 13 || key == 0);
    if (enter && pressed == 0 && std::exchange(androidCommit.swallowEnterRelease, false)) return;
    androidCommit = {};
    if (enter && pressed == 1) {
        uint64_t generation = 0;
        {
            const std::lock_guard lock(chatSubmit.mutex);
            if (chatSubmit.input) generation = chatSubmit.generation;
        }
        if (generation) {
            const auto origin = editorOrigin(env);
            const bool explicitDone = origin == EditorOrigin::PanelDone || origin == EditorOrigin::ImeDone ||
                origin == EditorOrigin::HardwareEnter;
            if (jstring draft = androidDraft(env, activity, explicitDone)) {
                auto text = keyboardString(env, draft);
                env->DeleteLocalRef(draft);
                if (!text.empty()) {
                    const std::lock_guard lock(chatSubmit.mutex);
                    if (generation == chatSubmit.generation && chatSubmit.input) {
                        if (!chatSubmit.commitRequested) {
                            chatSubmit.pending = text;
                            chatSubmit.queuedAt = std::chrono::steady_clock::now();
                            chatSubmit.commitRequested = true;
                        }
                        androidCommit = {std::move(text), std::chrono::steady_clock::now(), key == 0};
                        return;
                    }
                }
            }
        }
    }
    stockAndroidKey(env, activity, pressed, key, character);
}

void installAndroidKeyboard(JNIEnv* env, jclass activity)
{
    if (!consoleSubmitAvailable) return;
    installEditorOrigin(env);
    const auto editorClass = env->FindClass("android/widget/EditText");
    const auto objectClass = env->FindClass("java/lang/Object");
    const auto stringClass = env->FindClass("java/lang/String");
    androidEditor = env->GetStaticFieldID(activity, "m_editText", "Landroid/widget/EditText;");
    if (editorClass && !env->ExceptionCheck()) {
        editorText = env->GetMethodID(editorClass, "getText", "()Landroid/text/Editable;");
        editorShown = env->GetMethodID(editorClass, "isShown", "()Z");
        env->DeleteLocalRef(editorClass);
    }
    if (objectClass && !env->ExceptionCheck()) {
        editableString = env->GetMethodID(objectClass, "toString", "()Ljava/lang/String;");
        env->DeleteLocalRef(objectClass);
    }
    if (stringClass && !env->ExceptionCheck()) {
        encodeString = env->GetMethodID(stringClass, "getBytes", "(Ljava/lang/String;)[B");
        env->DeleteLocalRef(stringClass);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (!androidEditor || !editorText || !editorShown || !editableString || !encodeString) return;
    if (auto charset = env->NewStringUTF("UTF-8")) {
        utf8Charset = static_cast<jstring>(env->NewGlobalRef(charset));
        env->DeleteLocalRef(charset);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (!utf8Charset) return;
    stockAndroidText = reinterpret_cast<AndroidText>(gameBase + 0x181d7cc);
    stockAndroidKey = reinterpret_cast<AndroidKey>(gameBase + 0x181da1c);
    const std::array<JNINativeMethod, 2> hooks{{
        {"nativeOnInputText", "(Ljava/lang/String;)V", reinterpret_cast<void*>(androidText)},
        {"nativeOnKey", "(III)V", reinterpret_cast<void*>(androidKey)},
    }};
    if (env->RegisterNatives(activity, hooks.data(), static_cast<jint>(hooks.size())) != JNI_OK) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        __android_log_print(ANDROID_LOG_WARN, "ClassicHUD562", "Console submit bridge unavailable");
    } else {
        optionsKeyboardInstalled.store(true, std::memory_order_release);
    }
}

jclass systemBarActivity;
jfieldID currentActivityField, layoutField;

jmethodID optionalMethod(JNIEnv* env, jclass type, const char* name, const char* signature)
{
    const auto method = type ? env->GetMethodID(type, name, signature) : nullptr;
    if (env->ExceptionCheck()) env->ExceptionClear();
    return method;
}

void applyBlackSystemBars(JNIEnv* env)
{
    if (env->PushLocalFrame(32) != JNI_OK) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return;
    }
    const auto activity = env->GetStaticObjectField(systemBarActivity, currentActivityField);
    if (activity && !env->ExceptionCheck()) {
        constexpr jint black = static_cast<jint>(0xff000000u);
        const auto getWindow = optionalMethod(env, env->GetObjectClass(activity), "getWindow", "()Landroid/view/Window;");
        const auto window = getWindow ? env->CallObjectMethod(activity, getWindow) : nullptr;
        if (window && !env->ExceptionCheck()) {
            const auto type = env->GetObjectClass(window);
            const auto color = [&](const char* name) {
                if (const auto method = optionalMethod(env, type, name, "(I)V")) {
                    env->CallVoidMethod(window, method, black);
                }
            };
            color("setStatusBarColor");
            color("setNavigationBarColor");
            color("setNavigationBarDividerColor");
            for (const char* name : {"setNavigationBarContrastEnforced", "setStatusBarContrastEnforced"}) {
                if (const auto contrast = optionalMethod(env, type, name, "(Z)V")) {
                    env->CallVoidMethod(window, contrast, JNI_FALSE);
                }
            }
            // Extend the black window across the cutout. The client's existing
            // inset listener keeps game controls and chat inside the safe area.
            const auto getAttributes = optionalMethod(env, type, "getAttributes", "()Landroid/view/WindowManager$LayoutParams;");
            const auto attributes = getAttributes ? env->CallObjectMethod(window, getAttributes) : nullptr;
            if (attributes && !env->ExceptionCheck()) {
                const auto mode = env->GetFieldID(env->GetObjectClass(attributes), "layoutInDisplayCutoutMode", "I");
                if (env->ExceptionCheck()) env->ExceptionClear();
                constexpr jint alwaysAllowCutout = 3;
                if (mode && env->GetIntField(attributes, mode) != alwaysAllowCutout) {
                    if (const auto set = optionalMethod(env, type, "setAttributes", "(Landroid/view/WindowManager$LayoutParams;)V")) {
                        env->SetIntField(attributes, mode, alwaysAllowCutout);
                        env->CallVoidMethod(window, set, attributes);
                    }
                }
            }
            const auto colorDrawable = env->FindClass("android/graphics/drawable/ColorDrawable");
            if (colorDrawable && !env->ExceptionCheck()) {
                const auto constructor = optionalMethod(env, colorDrawable, "<init>", "(I)V");
                const auto setBackground = optionalMethod(env, type, "setBackgroundDrawable",
                    "(Landroid/graphics/drawable/Drawable;)V");
                if (constructor && setBackground) {
                    const auto backdrop = env->NewObject(colorDrawable, constructor, black);
                    if (backdrop && !env->ExceptionCheck()) env->CallVoidMethod(window, setBackground, backdrop);
                }
            }
            const auto getDecor = optionalMethod(env, type, "getDecorView", "()Landroid/view/View;");
            const auto decor = getDecor ? env->CallObjectMethod(window, getDecor) : nullptr;
            if (decor && !env->ExceptionCheck()) {
                const auto view = env->GetObjectClass(decor);
                const auto getFlags = optionalMethod(env, view, "getSystemUiVisibility", "()I");
                const auto setFlags = optionalMethod(env, view, "setSystemUiVisibility", "(I)V");
                if (getFlags && setFlags) {
                    const auto flags = env->CallIntMethod(decor, getFlags);
                    if (!env->ExceptionCheck()) env->CallVoidMethod(decor, setFlags, flags & ~(16 | 8192));
                }
                const auto getInsets = optionalMethod(env, view, "getWindowInsetsController",
                    "()Landroid/view/WindowInsetsController;");
                const auto insets = getInsets ? env->CallObjectMethod(decor, getInsets) : nullptr;
                if (insets && !env->ExceptionCheck()) {
                    const auto appearance = optionalMethod(env, env->GetObjectClass(insets),
                        "setSystemBarsAppearance", "(II)V");
                    if (appearance) env->CallVoidMethod(insets, appearance, 0, 8 | 16);
                }
            }
        }
        if (!env->ExceptionCheck()) {
            // Android edge-to-edge can force transparent bars. The padded
            // parent supplies black behind those insets, including the cutout.
            const auto layout = env->GetObjectField(activity, layoutField);
            if (layout && !env->ExceptionCheck()) {
                if (const auto background = optionalMethod(env, env->GetObjectClass(layout), "setBackgroundColor", "(I)V")) {
                    env->CallVoidMethod(layout, background, black);
                }
            }
        }
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->PopLocalFrame(nullptr);
}

void androidSurfaceCreated(JNIEnv* env, jclass type, jobject surface)
{
    applyBlackSystemBars(env);
    reinterpret_cast<void (*)(JNIEnv*, jclass, jobject)>(gameBase + 0x181cbfc)(env, type, surface);
}

void androidSurfaceChanged(JNIEnv* env, jclass type, jint width, jint height, jint rotation)
{
    reinterpret_cast<void (*)(JNIEnv*, jclass, jint, jint, jint)>(gameBase + 0x181ccf4)(
        env, type, width, height, rotation);
    applyBlackSystemBars(env);
}

void androidActivityResumed(JNIEnv* env, jclass type)
{
    reinterpret_cast<void (*)(JNIEnv*, jclass)>(gameBase + 0x181bfcc)(env, type);
    applyBlackSystemBars(env);
}

void installBlackSystemBars(JNIEnv* env, jclass activity)
{
    currentActivityField = env->GetStaticFieldID(activity, "app", "Lcom/rtsoft/growtopia/SharedActivity;");
    layoutField = env->GetFieldID(activity, "mViewGroup", "Landroid/widget/RelativeLayout;");
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (!currentActivityField || !layoutField) return;
    systemBarActivity = static_cast<jclass>(env->NewGlobalRef(activity));
    if (!systemBarActivity) return;
    if (const auto surface = env->FindClass("com/rtsoft/growtopia/AppGLSurfaceView")) {
        const std::array<JNINativeMethod, 2> hooks{{
            {"nativeSurfaceCreated", "(Landroid/view/Surface;)V", reinterpret_cast<void*>(&androidSurfaceCreated)},
            {"nativeSurfaceChanged", "(III)V", reinterpret_cast<void*>(&androidSurfaceChanged)},
        }};
        if (env->RegisterNatives(surface, hooks.data(), hooks.size()) != JNI_OK) {
            if (env->ExceptionCheck()) env->ExceptionClear();
            __android_log_print(ANDROID_LOG_WARN, "ClassicHUD562", "Surface system-bar hooks unavailable");
        }
        env->DeleteLocalRef(surface);
    } else {
        env->ExceptionClear();
    }
    if (const auto main = env->FindClass("com/rtsoft/growtopia/Main")) {
        const JNINativeMethod hook{"nativeOnResume", "()V", reinterpret_cast<void*>(&androidActivityResumed)};
        if (env->RegisterNatives(main, &hook, 1) != JNI_OK) {
            if (env->ExceptionCheck()) env->ExceptionClear();
            __android_log_print(ANDROID_LOG_WARN, "ClassicHUD562", "Resume system-bar hook unavailable");
        }
        env->DeleteLocalRef(main);
    } else {
        env->ExceptionClear();
    }
}

void initVideoToastPreference(JavaVM* vm)
{
    javaVm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return;
    const jclass activity = env->FindClass("com/rtsoft/growtopia/SharedActivity");
    if (!activity) {
        env->ExceptionClear();
        return;
    }
    hideVideoToast = env->GetStaticFieldID(activity, "classic562HideUnavailableVideoToast", "Z");
    if (hideVideoToast) {
        sharedActivity = static_cast<jclass>(env->NewGlobalRef(activity));
    } else {
        env->ExceptionClear();
    }
    installAndroidKeyboard(env, activity);
    installBlackSystemBars(env, activity);
    env->DeleteLocalRef(activity);
}

void syncVideoToastPreference(bool hide)
{
    static bool applied = false;
    if (!sharedActivity || applied == hide) return;
    JNIEnv* env = nullptr;
    const jint status = javaVm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status != JNI_OK && status != JNI_EDETACHED) return;
    if (status == JNI_EDETACHED && javaVm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
    env->SetStaticBooleanField(sharedActivity, hideVideoToast, hide ? JNI_TRUE : JNI_FALSE);
    if (status == JNI_EDETACHED) javaVm->DetachCurrentThread();
    applied = hide;
}

using ContextUpdate = bool (*)(void*);
ContextUpdate originalContextUpdate;

using FindEntity = void* (*)(void*, const std::string&);

template<class Function>
Function native(uintptr_t offset)
{
    return reinterpret_cast<Function>(gameBase + offset);
}

using hud_layout::Vec2;
constexpr size_t kEntityVariables = 0xc8;
constexpr size_t kVariantValue = 0x10;

void* variable(void* owner, size_t dbOffset, const std::string& name)
{
    return native<void* (*)(void*, const std::string&)>(0x1ec1484)(
        static_cast<unsigned char*>(owner) + dbOffset, name);
}

template<class Value>
Value readValue(void* variant)
{
    Value value{};
    if (variant && *static_cast<uint32_t*>(variant)) {
        std::memcpy(&value, static_cast<unsigned char*>(variant) + kVariantValue, sizeof(value));
    }
    return value;
}

Vec2 entityVector(void* entity, const std::string& name)
{
    return entity ? readValue<Vec2>(variable(entity, kEntityVariables, name)) : Vec2{};
}

float screenWidth()
{
    return native<float (*)()>(0x1ee3b54)();
}

float screenHeight()
{
    return native<float (*)()>(0x1ee3c5c)();
}

struct HudOption {
    const char* key;
    const char* label;
    bool enabled;
};

enum HudOptionIndex {
    HideTabs, WebChat, WebHandles, ExactGems, HideChatIcons, StockHudButtons, ModernChat,
    HideChatPrefixes, HideUnavailableVideoToast, FilterChatSpam, HideMutedPlayers,
    HideBackpackFilters, PrivateName, ShowFrameRate, HudOptionCount,
};

std::array<HudOption, HudOptionCount> options = {{
    {"classic562HideTabs", "Hide chat tabs", false},
    {"classic562WebChat", "Old chat size and position", false},
    {"classic562WebHandles", "Old chat and backpack handles", false},
    {"classic562ExactGems", "Show exact gem amount", false},
    {"classic562HideChatIcons", "Hide chat message icons", false},
    {"classic562StockHudButtons", "Show original HUD buttons", false},
    {"classic562ModernChat", "Use modern 5.62 chat", false},
    {"classic562HideChatPrefixes", "Hide chat message types", false},
    {"classic562HideVideoToast", "Hide unavailable video toast", false},
    {"classic562FilterChatSpam", "Filter spam locally", false},
    {"classic562HideMutedPlayers", "Hide muted players locally", false},
    {"classic562HideBackpackFilters", "Hide backpack search and filters", false},
    {"classic562PrivateName", "Use local name", false},
    {"classic562ShowFrameRate", "Show FPS", false},
}};

bool avatarDrawHooksInstalled;

// The native content bounds function returns this rectangle through x8.
struct NativeRect {
    float left, top, right, bottom;
    ~NativeRect() {}
};

void refreshOptionsScroll(void* scroll)
{
    constexpr size_t variantSize = 0x48;
    alignas(8) unsigned char entityArg[variantSize]{};
    alignas(8) unsigned char arguments[7 * variantSize]{};
    native<void (*)(void*, void*)>(0x1eea268)(entityArg, scroll);
    native<void (*)(void*, const void*)>(0x132d00c)(arguments, entityArg);
    native<void (*)(void*)>(0x1e3c1c4)(arguments);

    const auto destroy = native<void (*)(void*)>(0x1ee9f7c);
    for (size_t index = 0; index < 7; ++index) destroy(arguments + index * variantSize);
    destroy(entityArg);
}

uint32_t optionValue(void* app, const std::string& key)
{
    const auto appVariable = native<void* (*)(void*, const std::string&)>(0x109d338);
    return readValue<uint32_t>(appVariable(app, key));
}

const std::string spamWordsKey = "classic562SpamWords";
std::string spamWordsText;
std::vector<std::string> spamWords;

const std::string* variantText(const void* value)
{
    if (!value || *static_cast<const uint32_t*>(value) != 2u) return nullptr;
    return reinterpret_cast<const std::string*>(static_cast<const unsigned char*>(value) + 0x20);
}

void setSpamWords(const std::string& words)
{
    spamWordsText = words.substr(0, 1344);
    spamWords = classic_chat::spamKeywords(spamWordsText);
}

std::string joinSpamWords(const std::vector<std::string>& words)
{
    std::string text;
    for (const auto& word : words) {
        if (!text.empty()) text += ", ";
        text += word;
    }
    return text;
}

const std::string localAliasKey = "classic562NameAlias";
const std::string localFlagKey = "classic562LocalFlag";
std::string localAlias, localFlag;

std::string sanitizeAlias(std::string_view value)
{
    if (value.size() > 24) return {};
    for (const char ch : value) {
        if (!(classic_chat::chatIdentifier(ch) || (ch >= 'a' && ch <= 'z') || ch == ' ' || ch == '-' || ch == '_')) return {};
    }
    return std::string(value);
}

std::string sanitizeFlag(std::string_view value)
{
    if (value.size() != 2) return {};
    std::string result(value);
    for (char& ch : result) {
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (ch < 'a' || ch > 'z') return {};
    }
    return kLocalFlagCodes.find("|" + result + "|") != std::string_view::npos ? result : std::string{};
}

void resetOptionsDraft()
{
    const std::lock_guard lock(optionsDraft.mutex);
    optionsDraft.field = nullptr;
    optionsDraft.keyboardOpen = false;
    optionsDraft.text.reset();
    optionsDraft.committed.clear();
    ++optionsDraft.generation;
}

std::vector<void*> optionActions;

void queueOptionAction(void* button, void*)
{
    optionActions.push_back(button);
}

void connectOptionButton(void* button)
{
    // Same native signal and bound-slot layout as the Options buttons.
    static const std::string selected = "OnButtonSelected";
    auto* function = native<void* (*)(void*, const std::string&)>(0x1ec1684)(
        static_cast<unsigned char*>(button) + kEntityVariables, selected);
    struct Binding { void (*method)(void*, void*); uintptr_t adjustment; void* object; };
    const Binding binding{queueOptionAction, 0, button};
    alignas(8) unsigned char slot[56]{};
    native<void (*)(void*, const Binding*)>(0x1e5ee1c)(slot, &binding);
    struct Connection {
        void* connection;
        void* weakCount;
        ~Connection()
        {
            if (!weakCount) return;
            auto* count = reinterpret_cast<int32_t*>(static_cast<unsigned char*>(weakCount) + 0xc);
            if (__atomic_fetch_sub(count, 1, __ATOMIC_ACQ_REL) == 1) {
                auto** vtable = *static_cast<void***>(weakCount);
                reinterpret_cast<void (*)(void*)>(vtable[3])(weakCount);
            }
        }
    };
    const int group = 1;
    native<Connection (*)(void*, const int*, void*, bool)>(0xf84e0c)(pointerAt(function, 8), &group, slot, false);
    native<void (*)(void*)>(0xf87774)(slot + 24);
    native<void (*)(void*)>(0xef1dcc)(slot);
}

void optionsInputBinding(void* callback, void* arguments)
{
    struct Binding { uintptr_t method; uintptr_t adjustment; void* component; };
    Binding binding;
    std::memcpy(&binding, callback, sizeof(binding));
    if (binding.method == gameBase + 0x1e5f9f8 && !binding.adjustment && binding.component) {
        auto* entity = pointerAt(binding.component, 0x20);
        if (entity) {
            const auto& key = *reinterpret_cast<const std::string*>(static_cast<const unsigned char*>(entity) + 0x30);
            if (key == localAliasKey || key == localFlagKey || key == spamWordsKey) {
                const std::lock_guard lock(optionsDraft.mutex);
                if (optionsDraft.field != entity || !optionsDraft.keyboardOpen) {
                    optionsDraft.field = entity;
                    optionsDraft.keyboardOpen = true;
                    optionsDraft.text.reset();
                    ++optionsDraft.generation;
                }
            }
        }
    }
    native<void (*)(void*, void*)>(0x1e61910)(callback, arguments);
}

void setEntityVisible(void* entity, bool visible);
void setEntityVector(void* entity, const std::string& name, Vec2 target);

void* createOptionsRect(void* parent, const std::string& name, Vec2 origin, Vec2 size, uint32_t color)
{
    using CreateRect = void* (*)(void*, const Vec2&, const Vec2&, uint32_t, bool);
    void* rect = native<CreateRect>(0x1e3a128)(parent, origin, size, color, false);
    if (rect) native<void (*)(void*, const std::string&)>(0x1e2ed44)(rect, name);
    return rect;
}

float optionsFieldInset()
{
    return std::clamp(screenHeight() * .0035f, 1.f, 3.f);
}

void createOptionsFieldBox(void* parent, const std::string& name, Vec2 origin, Vec2 size)
{
    const float edge = optionsFieldInset() * .5f;
    createOptionsRect(parent, name + "Border", origin, size, 0xcfa781ff);
    createOptionsRect(parent, name, {origin.x + edge, origin.y + edge},
        {size.x - 2 * edge, size.y - 2 * edge}, 0x64451dff);
}

using CreateOptionsLabel = void* (*)(void*, const std::string&, const std::string&, float, float);

void drawOptionsDraftPanel(void* menu, FindEntity findEntity, const std::string_view title,
                           std::string_view draft, CreateOptionsLabel createLabel)
{
    static const std::string panelName = "classic562KeyboardDraftPanel", titleName = "classic562DraftCaption";
    static const std::array<std::string, 3> lineNames{"DraftLine1", "DraftLine2", "DraftLine3"};
    static const std::string textComponent = "TextRender", text = "text";
    void* panel = findEntity(menu, panelName);
    if (title.empty()) {
        if (!panel) return;
        const auto destroy = native<void (*)(void*)>(0x1e30308);
        destroy(panel);
        if (auto* border = findEntity(menu, panelName + "Border")) destroy(border);
        if (auto* caption = findEntity(menu, titleName)) destroy(caption);
        for (const auto& key : lineNames) {
            if (auto* line = findEntity(menu, key)) destroy(line);
        }
        return;
    }
    if (!panel) {
        const float width = screenWidth(), height = screenHeight();
        const float left = width * .05f + optionsFieldInset() * 2.f;
        createOptionsFieldBox(menu, panelName, {width * .05f, height * .018f},
            {width * .90f, height * .185f});
        createLabel(menu, titleName, std::string(title), left, height * .031f);
        for (size_t i = 0; i < lineNames.size(); ++i) {
            void* line = createLabel(menu, lineNames[i], "", left, height * (.075f + .037f * i));
            if (line) native<void (*)(void*, uint32_t, float)>(0x1e36418)(line, 1, .81f);
        }
    }
    const auto setLabel = [&](const std::string& key, const std::string& caption) {
        auto* entity = findEntity(menu, key);
        if (!entity) return;
        auto* component = native<void* (*)(void*, const std::string&, bool)>(0x1e2fda0)(
            entity, textComponent, false);
        if (component) {
            auto* value = variable(component, 0x28, text);
            const auto* previous = variantText(value);
            if (!previous || *previous != caption) native<void (*)(void*, const std::string&)>(0x1eea0e0)(value, caption);
        }
    };
    setLabel(titleName, std::string(title));
    for (const auto& key : lineNames) {
        size_t end = 0;
        unsigned characters = 0;
        while (end < draft.size()) {
            if ((static_cast<unsigned char>(draft[end]) & 0xc0) != 0x80 && characters++ == 40) break;
            ++end;
        }
        setLabel(key, std::string(draft.substr(0, end)));
        draft.remove_prefix(end);
    }
}

void updateOptions(void* menu, void* app, FindEntity findEntity)
{
    static const std::string scrollChild = "scroll_child";
    static const std::string checked = "checked";
    static const std::string position = "pos2d";
    static const std::string empty;
    static const std::string scrollComponent = "Scroll";
    static const std::string leftOffset = "left_uis_offset", rightOffset = "right_uis_offset";
    static const std::string saveAlias = "classic562SaveNameAlias", saveFlag = "classic562SaveLocalFlag";
    using CreateCheckbox = void* (*)(void*, const std::string&, const std::string&,
        float, float, bool, uint32_t, float, bool, const std::string&, bool,
        const std::string&, const Vec2&, bool);
    const auto createCheckbox = native<CreateCheckbox>(0x1e437bc);
    const auto appVariable = native<void* (*)(void*, const std::string&)>(0x109d338);
    const auto setUInt = native<void (*)(void*, uint32_t)>(0x1eea2b8);
    const auto getComponent = native<void* (*)(void*, const std::string&, bool)>(0x1e2fda0);

    void* content = findEntity(menu, scrollChild);
    if (!content) return resetOptionsDraft();
    // The native content entity's parent owns clipping and touch scrolling.
    void* scroll;
    std::memcpy(&scroll, static_cast<unsigned char*>(content) + 0x128, sizeof(scroll));
    if (!scroll || !getComponent(scroll, scrollComponent, false)) return resetOptionsDraft();

    bool changed = false;
    bool added = false;
    float nextY = 0;
    float rowX = 0;
    float rowStep = 0;
    const auto startAddedRows = [&] {
        if (rowStep > 0) return true;
        const auto bounds = native<NativeRect (*)(void*, void*, bool)>(0x1e3aff0)(content, nullptr, true);
        const Vec2 left = entityVector(findEntity(content, leftOffset), position);
        const Vec2 right = entityVector(findEntity(content, rightOffset), position);
        rowX = left.x > 0 ? left.x : screenWidth() * .025f;
        rowStep = right.y > left.y ? right.y - left.y : screenHeight() * .13f;
        nextY = bounds.bottom + rowStep * .45f;
        return std::isfinite(nextY) && rowStep > 0;
    };
    const auto addCheckbox = [&](const std::string& key, const std::string& label, float x, float y,
                                 bool checkedInitially = false) {
        return createCheckbox(content, key, label, x, y, checkedInitially, 0, 1.0f,
            false, empty, false, empty, Vec2{}, false);
    };
    static const std::string inputComponent = "InputTextRender", text = "text";
    static const std::string placeholder = "placeHolderText", maxLength = "inputLengthMax";
    static const std::string filtering = "filtering", addName = "classic562AddSpamWord";
    static const std::string size = "size2d";
    static void* previousField = nullptr;
    static std::vector<std::string> removeKeys;
    static unsigned generation = 0;
    static float tagRowStep = 0.f;
    const auto setString = native<void (*)(void*, const std::string&)>(0x1eea0e0);
    const float width = screenWidth();
    const auto createLabel = native<CreateOptionsLabel>(0x1e36160);
    const auto addButton = [&](const std::string& key, const std::string& label, float x, float y,
                               bool destructive = false) {
        using CreateButton = void* (*)(void*, const std::string&, const std::string&, float, float,
            bool, uint32_t, const std::string&, bool, const std::string&, bool, bool);
        auto* button = native<CreateButton>(0x1e3a294)(
            content, key, label, x, y, false, 0, empty, false, empty, true, false);
        if (!button) return;
        constexpr uint32_t font = 1;
        constexpr float scale = .85f;
        const float buttonWidth = width * .18f, buttonHeight = screenHeight() * .062f;
        static const std::string alignment = "alignment", touchPadding = "touchPadding";
        setUInt(variable(button, kEntityVariables, alignment), 0);
        native<void (*)(void*, uint32_t, float)>(0x1e36418)(button, font, scale);
        native<void (*)(void*, uint32_t)>(0x1e3b30c)(button, 150);
        const Vec2 labelSize = entityVector(button, size);
        const float insetX = std::max(0.f, (buttonWidth - labelSize.x) * .5f);
        const float insetY = std::max(0.f, buttonHeight * .5f - labelSize.y * .6f);
        setEntityVector(button, position, {x + insetX, y + insetY});
        const uint32_t color = destructive ? 0x3535c4ffu : 0xccb887ffu;
        using AddBackground = void* (*)(void*, uint32_t, uint32_t, float, bool, float, uint32_t, bool);
        if (auto* background = native<AddBackground>(0x17556ac)(button, color, color,
            screenHeight() * .008f, true, scale, font, false)) {
            setEntityVector(background, position, {x, y});
            setEntityVector(background, size, {buttonWidth, buttonHeight});
        }
        const NativeRect hitPadding{insetX, insetY, insetX,
            std::max(0.f, buttonHeight - insetY - labelSize.y)};
        native<void (*)(void*, const NativeRect&)>(0x1eea20c)(
            variable(button, kEntityVariables, touchPadding), hitPadding);
        connectOptionButton(button);
    };
    const auto actions = std::exchange(optionActions, {});
    const auto pressed = [&](const std::string& key) {
        if (auto* button = findEntity(content, key)) return std::find(actions.begin(), actions.end(), button) != actions.end();
        return false;
    };
    const auto addLabel = [&](const std::string& key, const std::string& label, float leading, float height) {
        if (findEntity(content, key) || !startAddedRows()) return;
        nextY += rowStep * leading;
        added |= createLabel(content, key, label, rowX, nextY) != nullptr;
        nextY += rowStep * height;
    };
    const auto section = [&](const std::string& key, const std::string& title,
                             std::initializer_list<HudOptionIndex> toggles) {
        addLabel(key, title, .29f, .85f);
        for (const auto index : toggles) {
            if (index == HideUnavailableVideoToast && !sharedActivity) continue;
            auto& option = options[index];
            if (void* checkbox = findEntity(content, option.key)) {
                const bool checkedNow = readValue<uint32_t>(variable(checkbox, kEntityVariables, checked)) != 0;
                if (checkedNow != option.enabled) {
                    option.enabled = checkedNow;
                    if (void* storage = appVariable(app, option.key)) setUInt(storage, checkedNow ? 1u : 0u);
                    changed = true;
                }
            } else if (startAddedRows()) {
                added |= addCheckbox(option.key, option.label, rowX, nextY, option.enabled) != nullptr;
                nextY += rowStep * .8f;
            }
        }
    };
    section("classic562ChatHeading", "Chat and layout",
        {ModernChat, HideTabs, HideChatIcons, HideChatPrefixes, WebChat, WebHandles});
    section("classic562HudHeading", "HUD and performance",
        {StockHudButtons, ExactGems, HideBackpackFilters, HideUnavailableVideoToast, ShowFrameRate});

    const auto createEditor = [&](const std::string& key, const std::string& initial,
                                  const std::string& hint, uint32_t limit) {
        using CreateInput = void* (*)(void*, const std::string&, float, float, const std::string&, float, float);
        const float fieldHeight = screenHeight() * .062f;
        createOptionsFieldBox(content, key + "Surface", {rowX, nextY}, {width * .52f, fieldHeight});
        void* editor = native<CreateInput>(0x1e39b14)(content, key, rowX, nextY,
            initial, width * .52f, fieldHeight);
        if (editor) {
            if (void* input = getComponent(editor, inputComponent, false)) {
                setUInt(variable(input, 0x28, maxLength), limit);
                setUInt(variable(input, 0x28, filtering), 1);
                setString(variable(input, 0x28, placeholder), hint);
                static const std::string borderColor = "borderColor", textOffset = "textOffsetPos2d";
                setUInt(variable(input, 0x28, borderColor), 0);
                const float inset = optionsFieldInset();
                native<void (*)(void*, const Vec2&)>(0x1eea1d8)(
                    variable(input, 0x28, textOffset), Vec2{inset * 2.f, inset});
            }
            if (optionsKeyboardInstalled.load(std::memory_order_acquire)) {
                const std::lock_guard lock(optionsDraft.mutex);
                optionsDraft.committed.insert_or_assign(editor, initial);
            }
            added = true;
        }
        return editor;
    };

    // The getter returns the entity currently owning native text focus, as
    // used by InputTextRender itself when it opens the Android editor.
    void* focused = native<void* (*)()>(0x1ee3e20)();
    if (focused && focused != findEntity(content, localAliasKey) &&
        focused != findEntity(content, localFlagKey) && focused != findEntity(content, spamWordsKey)) focused = nullptr;
    std::optional<std::string> liveDraft;
    bool keyboardOpen;
    std::string draftPanelText;
    std::unordered_map<void*, std::string> finishedDrafts;
    {
        const std::lock_guard lock(optionsDraft.mutex);
        if (focused != optionsDraft.field) {
            optionsDraft.field = focused;
            optionsDraft.keyboardOpen = focused && optionsKeyboardInstalled.load(std::memory_order_acquire);
            optionsDraft.text.reset();
            ++optionsDraft.generation;
        }
        keyboardOpen = focused && optionsDraft.keyboardOpen;
        if (keyboardOpen) liveDraft = optionsDraft.text;
        for (const auto& [editor, draft] : optionsDraft.committed) {
            if (editor == focused && keyboardOpen) draftPanelText = draft;
            else finishedDrafts.emplace(editor, draft);
        }
    }
    if (liveDraft) {
        draftPanelText = *liveDraft;
        if (void* input = getComponent(focused, inputComponent, false)) {
            void* value = variable(input, 0x28, text);
            const auto* previous = variantText(value);
            if (!previous || *previous != *liveDraft) setString(value, *liveDraft);
            // A focused InputTextRender draws the engine keyboard string.
            // Its entity text supplies the saved value after focus leaves.
            const auto& keyboard = *reinterpret_cast<const std::string*>(gameBase + 0x2a407b0);
            if (keyboard != *liveDraft) native<void (*)(const std::string&)>(0x14409c0)(*liveDraft);
        }
    }
    if (keyboardOpen && !liveDraft) {
        const auto& keyboard = *reinterpret_cast<const std::string*>(gameBase + 0x2a407b0);
        if (!keyboard.empty() && keyboard.size() <= 480) draftPanelText = keyboard;
    }
    const std::string_view draftTitle = !keyboardOpen ? "" :
        focused == findEntity(content, spamWordsKey) ? "Custom spam words" :
        focused == findEntity(content, localAliasKey) ? "Local name" : "Local flag";
    drawOptionsDraftPanel(menu, findEntity, draftTitle, draftPanelText, createLabel);
    for (const auto& [editor, draft] : finishedDrafts) {
        if (editor != findEntity(content, localAliasKey) && editor != findEntity(content, localFlagKey) &&
            editor != findEntity(content, spamWordsKey)) continue;
        if (void* input = getComponent(editor, inputComponent, false)) {
            void* value = variable(input, 0x28, text);
            const auto* previous = variantText(value);
            if (!previous || *previous != draft) setString(value, draft);
        }
    }
    const auto setEditorValue = [&](void* editor, void* value, const std::string& result) {
        if (optionsKeyboardInstalled.load(std::memory_order_acquire)) {
            const std::lock_guard lock(optionsDraft.mutex);
            optionsDraft.committed.insert_or_assign(editor, result);
        }
        setString(value, result);
    };

    if (avatarDrawHooksInstalled) {
        section("classic562IdentityHeading", "Local identity", {PrivateName});
        const auto editPreference = [&](const std::string& key, const std::string& save,
                                        const char* title, const char* hint, const char* actionLabel, uint32_t limit,
                                        std::string& current, auto sanitize) {
            void* editor = findEntity(content, key);
            if (!editor && startAddedRows()) {
                addLabel(key + "Label", title, 0.f, .53f);
                editor = createEditor(key, current, hint, limit);
                if (editor) {
                    addButton(save, actionLabel, rowX + width * .55f, nextY);
                    nextY += rowStep;
                }
            }
            if (!editor || !pressed(save)) return;
            if (void* input = getComponent(editor, inputComponent, false)) {
                void* value = variable(input, 0x28, text);
                if (const auto* draft = variantText(value)) {
                    auto candidate = sanitize(*draft);
                    if ((candidate.empty() && !draft->empty()) || candidate == current) {
                        setEditorValue(editor, value, current);
                        return;
                    }
                    current = std::move(candidate);
                    setEditorValue(editor, value, current);
                    if (void* storage = appVariable(app, key)) setString(storage, current);
                    changed = true;
                }
            }
        };
        editPreference(localAliasKey, saveAlias, "Local name (blank hides it)", "", "Save name",
            24, localAlias, sanitizeAlias);
        editPreference(localFlagKey, saveFlag, "Local flag (two-letter country code)", "", "Save flag",
            2, localFlag, sanitizeFlag);
    }
    section("classic562SpamHeading", "Spam filter", {FilterChatSpam, HideMutedPlayers});
    void* field = findEntity(content, spamWordsKey);
    bool rebuildTags = false;
    if (!field && startAddedRows()) {
        addLabel("classic562SpamWordsLabel", "Custom spam words", 0.f, .53f);
        field = createEditor(spamWordsKey, empty, "Words or phrases (separate with commas)", 120);
        if (field) {
            tagRowStep = rowStep * .68f;
            addButton(addName, "Add words", rowX + width * .55f, nextY);
            added = rebuildTags = true;
        }
    }
    if (field && (rebuildTags || field != previousField)) {
        previousField = field;
        removeKeys.clear();
        rebuildTags = true;
    }
    if (field) {
        auto next = spamWords;
        if (pressed(addName)) {
            if (void* input = getComponent(field, inputComponent, false)) {
                void* value = variable(input, 0x28, text);
                if (const auto* draft = variantText(value); draft && !draft->empty()) {
                    auto additions = classic_chat::spamKeywords(*draft);
                    if (!additions.empty() && next.size() < 32) {
                        for (auto& word : additions) {
                            if (next.size() < 32 && std::find(next.begin(), next.end(), word) == next.end()) {
                                next.push_back(std::move(word));
                            }
                        }
                        setEditorValue(field, value, empty);
                    }
                }
            }
        }
        for (size_t index = removeKeys.size(); index > 0 && index <= spamWords.size(); --index) {
            if (pressed(removeKeys[index - 1])) next.erase(next.begin() + (index - 1));
        }
        if (next != spamWords) {
            setSpamWords(joinSpamWords(next));
            if (void* storage = appVariable(app, spamWordsKey)) setString(storage, spamWordsText);
            rebuildTags = changed = true;
        }
    }
    if (field && rebuildTags) {
        const auto destroyEntity = native<void (*)(void*)>(0x1e30308);
        static const std::string listLabel = "classic562SavedWordsLabel";
        if (void* label = findEntity(content, listLabel)) destroyEntity(label);
        for (const auto& key : removeKeys) {
            if (void* button = findEntity(content, key)) destroyEntity(button);
            if (void* background = findEntity(content, "BGRect" + key)) destroyEntity(background);
            if (void* label = findEntity(content, key + "Label")) destroyEntity(label);
        }
        removeKeys.clear();
        ++generation;
        const auto origin = entityVector(field, position);
        const float step = std::max(tagRowStep, screenHeight() * .085f);
        float y = origin.y + std::max(step, entityVector(field, size).y) + step * .35f;
        createLabel(content, listLabel, spamWords.empty() ? "No custom words saved" : "Saved words",
            origin.x, y);
        y += step * .85f;
        for (size_t index = 0; index < spamWords.size(); ++index) {
            auto key = "classic562SpamTag" + std::to_string(generation) + "_" + std::to_string(index);
            createLabel(content, key + "Label", spamWords[index], origin.x, y);
            addButton(key, "Remove", origin.x + width * .55f, y, true);
            removeKeys.push_back(std::move(key));
            y += step;
        }
        added = true;
    }
    if (added) refreshOptionsScroll(scroll);
    if (changed) native<void (*)(void*)>(0x109eb20)(app);
}

void syncScreenOffsets(void* root, void* app, FindEntity findEntity)
{
    static const std::string controls = "TouchControlsBG";
    static const std::string rightOffset = "right_uis_offset", leftOffset = "left_uis_offset";
    static bool initialLayoutApplied = false;
    if (!findEntity(root, controls)) return;

    const uint32_t right = optionValue(app, rightOffset) != 0;
    const uint32_t left = optionValue(app, leftOffset) != 0;
    auto* runtime = static_cast<unsigned char*>(app);
    uint32_t applied[2];
    std::memcpy(applied, runtime + 0xc8c, sizeof(applied));
    if (initialLayoutApplied && applied[0] == right && applied[1] == left) return;

    // Match the saved checkbox values and refresh the stock geometry together.
    const uint32_t offsets[] = {right, left};
    std::memcpy(runtime + 0xc8c, offsets, sizeof(offsets));
    native<void (*)(void*)>(0x10a32e4)(app);
    initialLayoutApplied = true;
}

void setEntityVisible(void* entity, bool visible)
{
    static const std::string visibleKey = "visible";
    void* state = variable(entity, kEntityVariables, visibleKey);
    if (!state || !*static_cast<uint32_t*>(state)
        || readValue<uint32_t>(state) != uint32_t(visible)) {
        native<void (*)(void*, bool, bool)>(0x1e443b4)(entity, visible, true);
    }
}

void setEntityVector(void* entity, const std::string& name, Vec2 target);

void* directChild(void* entity, const std::string& name)
{
    if (!entity) return nullptr;
    struct Node { Node* previous; Node* next; unsigned char* child; };
    auto* end = reinterpret_cast<Node*>(static_cast<unsigned char*>(entity) + 0x48);
    for (auto* node = end->next; node && node != end; node = node->next) {
        if (node->child && *reinterpret_cast<const std::string*>(node->child + 0x30) == name) {
            return node->child;
        }
    }
    return nullptr;
}

void updateBackpackFilters(void* root, FindEntity findEntity)
{
    struct Position {
        void* entity = nullptr;
        Vec2 stock{}, applied{};
    };
    static std::unordered_map<std::string, Position> positions;
    static void* activePanel = nullptr;
    static const std::string inventoryName = "InventoryBGMenu", sideName = "InventoryButtonBGMenu";
    static const std::string searchName = "SearchSwitcher", position = "pos2d";
    static const std::array<std::string, 5> actions{"TRASH", "STORE", "DROP", "INFO", "FAV"};
    const bool hide = options[HideBackpackFilters].enabled;
    if (!hide && !activePanel) return;
    static std::chrono::steady_clock::time_point nextUpdate{};
    const auto now = std::chrono::steady_clock::now();
    if (hide && activePanel && now < nextUpdate) return;
    nextUpdate = now + std::chrono::milliseconds(33);
    void* inventory = root ? findEntity(root, inventoryName) : nullptr;
    void* panel = root ? findEntity(root, sideName) : nullptr;
    if (panel != activePanel || !inventory) {
        positions.clear();
        activePanel = panel;
    }
    if (!panel || !inventory) return;

    const auto samePosition = [](Vec2 a, Vec2 b) {
        return std::abs(a.x - b.x) < .5f && std::abs(a.y - b.y) < .5f;
    };
    const auto stockPosition = [&](void* entity, const std::string& key) -> Vec2 {
        const auto current = entityVector(entity, position);
        auto& state = positions[key];
        if (state.entity != entity || !samePosition(state.applied, current)) {
            state = {entity, current, current};
        }
        return state.stock;
    };
    const auto offset = [&](void* entity, const std::string& key, Vec2 delta) {
        if (!entity) return;
        const auto stock = stockPosition(entity, key);
        auto& state = positions[key];
        state.applied = {stock.x + delta.x, stock.y + delta.y};
        setEntityVector(entity, position, state.applied);
    };
    const Vec2 offscreen{hide ? -2.f * screenWidth() : 0.f, 0.f};
    void* search = native<void* (*)()>(0x172a414)();
    if (hide && search && *reinterpret_cast<const uint8_t*>(gameBase + 0x2a50188)) {
        native<void (*)()>(0x1717ac4)();
    }
    const Vec2 searchPos = search ? stockPosition(search, searchName) : Vec2{};
    offset(search, searchName, offscreen);
    // SearchSwitcher owns its icon. Its optional rectangle is a sibling.
    static const std::string searchBackground = "BGRectSearchSwitcher";
    offset(directChild(panel, searchBackground), searchBackground, offscreen);
    static const std::string searchTextBackground = "BGRectTEXT_SearchSwitcher";
    offset(directChild(panel, searchTextBackground), searchTextBackground, offscreen);
    static const std::string searchBox = "InventorySearchBoxBG", searchIcon = "InventorySearchIconBG";
    offset(native<void* (*)()>(0x1728554)(), searchBox, offscreen);
    offset(native<void* (*)()>(0x1728668)(), searchIcon, offscreen);

    // The category artwork, icon children and selected overlay share this
    // native column. The regular tab targets are siblings keyed by the game.
    static const std::string tabColumn = "TabsShadowBG";
    auto* shadow = native<void* (*)()>(0x17262bc)();
    offset(shadow, tabColumn, offscreen);
    struct Keys { const std::string* begin; const std::string* end; } keys;
    std::memcpy(&keys, reinterpret_cast<const void*>(gameBase + 0x2a50140), sizeof(keys));
    const uintptr_t first = reinterpret_cast<uintptr_t>(keys.begin), last = reinterpret_cast<uintptr_t>(keys.end);
    if (first && last >= first && (last - first) % sizeof(std::string) == 0 &&
        (last - first) / sizeof(std::string) <= 16) {
        for (auto* key = keys.begin; key != keys.end; ++key) {
            if (key->empty() || key->size() > 24) continue;
            if (void* tab = directChild(inventory, *key)) offset(tab, *key, offscreen);
        }
    }

    // Native action buttons use separate TEXT_ labels and renamed BGRect
    // hit targets. Move a whole pair by the same delta and restore both.
    if (search) {
        void* firstLabel = directChild(panel, "TEXT_" + actions.front());
        const float row = firstLabel ? stockPosition(firstLabel, "TEXT_" + actions.front()).y - searchPos.y : 0.f;
        void* firstButton = directChild(panel, actions.front());
        const float top = firstButton ? stockPosition(firstButton, actions.front()).y : 0.f;
        const float inset = std::max(2.f, screenWidth() / 290.f);
        const Vec2 shift{0.f, hide && row > 0 && row < screenHeight() * .2f
            ? -std::min(row, std::max(0.f, top - inset)) : 0.f};
        for (const auto& action : actions) {
            const auto labelName = "TEXT_" + action;
            void* label = directChild(panel, labelName);
            void* button = directChild(panel, action);
            if (label && button) {
                offset(label, labelName, shift);
                offset(button, action, shift);
            }
        }
    }
    if (!hide) {
        activePanel = nullptr;
        positions.clear();
    }
}

void resizeToWidth(void* entity, float width)
{
    static const std::string sizeKey = "size2d";
    const Vec2 current = entityVector(entity, sizeKey);
    if (current.x > 0 && current.y > 0 && width > 2 && std::abs(current.x - width) > .75f) {
        Vec2 target{width, current.y * width / current.x};
        native<void (*)(void*, const Vec2&, bool, bool)>(0x1e35f4c)(entity, target, true, true);
    }
}

void updateControlSizes(void* root, FindEntity findEntity)
{
    static const std::string names[] = {"TouchLeft", "TouchRight", "JumpButton", "PunchButton"};
    static const std::string barName = "ToolSelectMenu";
    static const std::string alpha = "alpha";
    static const std::string position = "pos2d", size = "size2d";
    const float width = screenWidth();
    void* bar = findEntity(root, barName);
    if (width <= 0) return;
    const Vec2 controls = hud_layout::controlWidths(width,
        entityVector(bar, position).x, entityVector(bar, size).x);
    for (size_t index = 0; index < 4; ++index) {
        if (void* entity = findEntity(root, names[index])) {
            // The stock arcade input uses alpha .9 and a 1.15 scale while held.
            const bool pressed = readValue<float>(variable(entity, kEntityVariables, alpha)) > .85f;
            const float width = index < 2 ? controls.x : controls.y;
            resizeToWidth(entity, width * (pressed ? 1.15f : 1.f));
        }
    }
}

void setEntityVector(void* entity, const std::string& name, Vec2 target)
{
    void* value = variable(entity, kEntityVariables, name);
    const Vec2 current = readValue<Vec2>(value);
    if (std::abs(current.x - target.x) > .25f || std::abs(current.y - target.y) > .25f) {
        native<void (*)(void*, const Vec2&)>(0x1eea1d8)(value, target);
    }
}

struct HandleStyle {
    void* renderer = nullptr;
    bool web = false;
    Vec2 originalSize{};
    void* originalSurface = nullptr;
};

void updateHandle(void* entity, HandleStyle& state, bool web)
{
    if (!entity) {
        state = {};
        return;
    }
    static const std::string rendererName = "OverlayRender";
    static const std::string sizeName = "size2d";
    static const std::string webArt = "interface/handle_horizontal.rttex";
    const auto getComponent = native<void* (*)(void*, const std::string&, bool)>(0x1e2fda0);
    void* renderer = getComponent(entity, rendererName, false);
    if (!renderer) return;

    void* currentSurface;
    std::memcpy(&currentSurface, static_cast<unsigned char*>(renderer) + 0xb8, sizeof(currentSurface));
    if (!currentSurface) return;
    if (renderer != state.renderer) state = {renderer, false, entityVector(entity, sizeName), currentSurface};
    if (!web && !state.web) return;

    static void* horizontal = nullptr;
    if (!horizontal && web) {
        const auto resources = native<void* (*)()>(0x183897c);
        horizontal = native<void* (*)(void*, const std::string&, bool)>(0x1eb89e0)(resources(), webArt, true);
    }
    void* desired = web ? horizontal : state.originalSurface;
    if (!desired) return;
    if (currentSurface != desired) native<void (*)(void*, void*, bool)>(0x1e6d7d4)(renderer, desired, false);

    const float width = screenWidth() * (88.f / 1156.f);
    Vec2 target = web ? Vec2{width, width * (25.f / 88.f)} : state.originalSize;
    const Vec2 actual = entityVector(entity, sizeName);
    if (std::abs(actual.x - target.x) > .75f || std::abs(actual.y - target.y) > .75f) {
        native<void (*)(void*, Vec2&, bool, bool)>(0x1e35f4c)(entity, target, false, false);
    }
    state.web = web;
}

void updateHandleDragSpacing(bool useSlim, const HandleStyle& chat, const HandleStyle& backpack)
{
    // The native collision checks use this cached handle height twice.
    auto& contactHeight = *reinterpret_cast<float*>(gameBase + 0x2a50084);
    static float stockHeight = 0.f;
    static float appliedHeight = 0.f;
    if (!useSlim) {
        if (appliedHeight > 0.f && contactHeight == appliedHeight) contactHeight = stockHeight;
        appliedHeight = 0.f;
        return;
    }
    if (!chat.web || !backpack.web || contactHeight <= 0.f) return;
    if (contactHeight != appliedHeight) stockHeight = contactHeight;
    appliedHeight = screenWidth() * (25.f / 1156.f);
    contactHeight = appliedHeight;
}

void updateLegacyLayout(void* root, FindEntity findEntity, bool restoreStock, bool restoreTabs)
{
    static const std::string parentName = "ConsoleLogParent", rectName = "LogRectBG";
    static const std::string logName = "ConsoleLog", tabsName = "TabContainer";
    static const std::string inputName = "ConsoleInputBG", pos = "pos2d", size = "size2d";
    void* parent = findEntity(root, parentName);
    if (!parent) return;
    void* rect = findEntity(parent, rectName);
    void* log = findEntity(parent, logName);
    if (!rect || !log) return;
    void* tabs = findEntity(parent, tabsName);
    if (!tabs) tabs = findEntity(root, tabsName);
    if (tabs && (options[HideTabs].enabled || restoreTabs)) {
        setEntityVisible(tabs, !options[HideTabs].enabled);
    }

    Vec2 backgroundSize = entityVector(rect, size);
    if (backgroundSize.x <= 0 || backgroundSize.y <= 0) return;
    bool resized = false;
    if (options[WebChat].enabled || restoreStock) {
        Vec2 wantedPos{}, wantedSize{};
        if (restoreStock) {
            void* app = native<void* (*)()>(0x109b760)();
            if (!app) return;
            native<void (*)(void*, Vec2&, Vec2&)>(0x10a45cc)(app, wantedPos, wantedSize);
        } else {
            wantedSize.x = hud_layout::chatWidth(screenWidth());
        }
        Vec2 backgroundPos = entityVector(rect, pos);
        if (wantedSize.x > 0 && (std::abs(backgroundPos.x - wantedPos.x) > .25f ||
            std::abs(backgroundSize.x - wantedSize.x) > .25f)) {
            const float horizontalShift = wantedPos.x - backgroundPos.x;
            const auto setSize = native<void (*)(void*, const Vec2&)>(0x1e42ac0);
            backgroundPos.x = wantedPos.x;
            backgroundSize.x = wantedSize.x;
            setEntityVector(rect, pos, backgroundPos);
            setSize(rect, backgroundSize);
            native<void (*)(float)>(0x171ef84)(backgroundSize.x);
            if (void* input = findEntity(parent, inputName)) {
                Vec2 inputPos = entityVector(input, pos);
                Vec2 inputSize = entityVector(input, size);
                inputPos.x = wantedPos.x;
                inputSize.x = wantedSize.x;
                setEntityVector(input, pos, inputPos);
                setSize(input, inputSize);
            }
            if (tabs) {
                Vec2 tabPos = entityVector(tabs, pos);
                tabPos.x += horizontalShift;
                setEntityVector(tabs, pos, tabPos);
            }
            resized = true;
        }
    }

    if ((resized || restoreTabs) && !options[HideTabs].enabled) {
        native<void (*)(float)>(0x17344c8)(backgroundSize.y);
    }
    Vec2 logSize = entityVector(log, size);
    Vec2 logPos = entityVector(log, pos);
    if (options[WebChat].enabled || resized) {
        logPos.x = entityVector(rect, pos).x + 10.f;
        logSize.x = backgroundSize.x - 20.f;
    }
    if (options[HideTabs].enabled) {
        logPos.y = 10.f;
        logSize.y = std::max(1.f, backgroundSize.y - 20.f);
    }
    setEntityVector(log, pos, logPos);
    setEntityVector(log, size, logSize);
}

std::string avatarChatName(const void* avatar);

classic_chat::SpamMutes spamMutes;
std::atomic<bool> drawMuteEnabled{false};

struct NativeLogRows {
    static constexpr size_t blockSize = 170;
    alignas(8) std::array<unsigned char, 0x58> bytes{};
    std::vector<std::string> rows;
    std::vector<std::string*> blocks;

    void prepare()
    {
        blocks.clear();
        for (size_t index = 0; index < rows.size(); index += blockSize) {
            blocks.push_back(rows.data() + index);
        }
        auto* blockMap = blocks.data();
        const size_t count = rows.size();
        std::memcpy(bytes.data() + 0x30, &blockMap, sizeof(blockMap));
        std::memcpy(bytes.data() + 0x50, &count, sizeof(count));
    }
};

using classic_chat::ConsoleScene;
ConsoleScene consoleScene = ConsoleScene::Other;

bool isMainConsole(const void* entity)
{
    for (unsigned depth = 0; entity && depth < 5; ++depth, entity = pointerAt(entity, 0x128)) {
        const auto& name = *reinterpret_cast<const std::string*>(static_cast<const unsigned char*>(entity) + 0x30);
        if (name == "ConsoleLogParent") return true;
    }
    return false;
}

struct ClassicLogView {
    using Clock = classic_chat::SpamMutes::Clock;
    struct Entry { std::string text, sender; Clock::time_point accepted; };
    void* display = nullptr;
    void* cache = nullptr;
    float width = 0.f;
    ConsoleScene scene = ConsoleScene::Other;
    bool prefixes = false, icons = false, filtering = false, wrappedSpam = false;
    bool sourcePriming = true;
    std::string keywords;
    std::string privateAccount, displayAlias;
    std::vector<classic_chat::SourceRow> tail;
    std::vector<Entry> history;
    classic_chat::SourceReplayGuard sourceReplay;
    NativeLogRows visible;
    float scroll = 0.f;
    bool following = true;
    Clock::time_point nextRead{};
    uint64_t muteRevision = 0;
};

ClassicLogView classicLog, otherLog;
thread_local const void* compactLogDisplay = nullptr;

void drawClassicLog(void* callback, void* arguments)
{
    constexpr uintptr_t nativeDraw = 0x1e67670, nativeUpdate = 0x1e67be4, refreshScrollbar = 0x1e67e98;
    const auto stockInvoke = native<void (*)(void*, void*)>(0x1e68fd0);
    struct Binding { uintptr_t method; uintptr_t adjustment; unsigned char* display; };
    Binding binding;
    std::memcpy(&binding, callback, sizeof(binding));
    const auto method = binding.method - gameBase;
    if ((method == nativeDraw || method == nativeUpdate) && binding.display &&
        binding.display == compactLogDisplay) return;
    const bool prefixes = options[HideChatPrefixes].enabled;
    const bool icons = options[HideChatIcons].enabled;
    const bool filtering = options[FilterChatSpam].enabled;
    const bool privateName = options[PrivateName].enabled;
    if ((method != nativeDraw && method != nativeUpdate) || binding.adjustment || !binding.display ||
        (!prefixes && !icons && !filtering && !privateName && options[ModernChat].enabled)) {
        stockInvoke(callback, arguments);
        return;
    }
    auto* display = binding.display;
    const unsigned char* entity;
    std::memcpy(&entity, display + 0x20, sizeof(entity));
    if (!entity || *reinterpret_cast<const std::string*>(entity + 0x30) != "LogDisplayEntity") {
        stockInvoke(callback, arguments);
        return;
    }
    unsigned char* cache;
    std::memcpy(&cache, display + 0xe0, sizeof(cache));
    const bool mainConsole = !options[ModernChat].enabled && isMainConsole(entity);
    if (!mainConsole && !prefixes && !icons && !filtering && !privateName) {
        stockInvoke(callback, arguments);
        return;
    }

    using Clock = ClassicLogView::Clock;
    using Milliseconds = std::chrono::milliseconds;
    auto& view = mainConsole ? classicLog : otherLog;
    const auto now = Clock::now();
    const auto runWithVisibleRows = [&](uintptr_t function, bool receiveScroll) {
        const auto* compact = view.visible.bytes.data();
        float nativeScroll;
        std::memcpy(&nativeScroll, display + 0xfc, sizeof(nativeScroll));
        std::memcpy(display + 0xe0, &compact, sizeof(compact));
        std::memcpy(display + 0xfc, &view.scroll, sizeof(view.scroll));
        const auto* previousDisplay = std::exchange(compactLogDisplay, display);
        if (function == refreshScrollbar) native<void (*)(void*)>(function)(display);
        else native<void (*)(void*, void*)>(function)(display, arguments);
        compactLogDisplay = previousDisplay;
        if (receiveScroll) {
            std::memcpy(&view.scroll, display + 0xfc, sizeof(view.scroll));
            const float end = static_cast<float>(view.visible.rows.size());
            view.scroll = std::clamp(std::isfinite(view.scroll) ? view.scroll : end, 0.f, end);
            view.following = view.scroll >= end - .05f;
        }
        std::memcpy(display + 0xe0, &cache, sizeof(cache));
        std::memcpy(display + 0xfc, &nativeScroll, sizeof(nativeScroll));
    };
    if (method == nativeUpdate) {
        if (!cache) return;
        // The stock drag path uses the cache count and returns before it
        // touches the pending message queue. Let it move through visible rows.
        if (view.display == display && view.cache == cache && (display[0xf8] & 1)) {
            runWithVisibleRows(nativeUpdate, true);
        } else {
            stockInvoke(callback, arguments);
            if (view.display == display && view.cache == cache && !view.visible.rows.empty()) {
                runWithVisibleRows(refreshScrollbar, false);
            }
        }
        return;
    }

    const Vec2* dimensions;
    std::memcpy(&dimensions, display + 0x90, sizeof(dimensions));
    const float width = dimensions ? dimensions->x : 0.f;
    const ConsoleScene scene = mainConsole
        ? (consoleScene == ConsoleScene::Other ? view.scene : consoleScene)
        : ConsoleScene::Other;
    const bool sceneChanged = scene != view.scene;
    const bool settingsChanged = view.filtering != filtering || view.keywords != spamWordsText;
    const bool sourceChanged = cache && view.cache != cache;
    const bool rebound = view.display != display || sourceChanged || std::abs(width - view.width) >= .5f;
    const bool reset = !mainConsole && (view.display != display || sourceChanged);
    std::string account;
    if (privateName) {
        if (void* logic = native<void* (*)()>(0x13928f8)()) {
            if (void* local = native<void* (*)(void*)>(0x1392c2c)(logic)) account = avatarChatName(local);
        }
    }
    const std::string_view alias = privateName ? (localAlias.empty() ? "Player" : std::string_view(localAlias)) : "";
    if (privateName && !reset && account.empty() && mainConsole) account = view.privateAccount;
    const bool decorate = view.prefixes != prefixes || view.icons != icons ||
        view.privateAccount != account || view.displayAlias != alias;
    if (reset) view = {};
    if (reset || rebound || sceneChanged || settingsChanged) {
        view.display = display;
        if (cache) view.cache = cache;
        view.width = width;
        view.scene = scene;
        view.filtering = filtering;
        view.keywords = spamWordsText;
        view.nextRead = {};
    }
    if (sourceChanged || sceneChanged) {
        view.sourcePriming = true;
        view.wrappedSpam = false;
    }
    view.prefixes = prefixes;
    view.icons = icons;
    view.privateAccount = std::move(account);
    if (view.displayAlias != alias) view.displayAlias.assign(alias);

    bool rebuild = reset || decorate || sceneChanged || rebound || settingsChanged;
    if (cache && now >= view.nextRead) {
        view.nextRead = now + Milliseconds(65);
        constexpr size_t blockSize = NativeLogRows::blockSize;
        constexpr size_t remember = 24;
        auto* mutex = reinterpret_cast<pthread_mutex_t*>(cache + 0x58);
        std::vector<classic_chat::SourceRow> incoming;
        const bool initial = view.sourcePriming;
        if (pthread_mutex_trylock(mutex) == 0) {
            struct SplitBuffer { std::string** begin; std::string** end; } blocks;
            size_t start, count;
            std::memcpy(&blocks, cache + 0x30, sizeof(blocks));
            std::memcpy(&start, cache + 0x48, sizeof(start));
            std::memcpy(&count, cache + 0x50, sizeof(count));
            if (blocks.begin && blocks.end && blocks.end >= blocks.begin && count && count <= 4096 &&
                start <= blockSize * 2 && (start + count - 1) / blockSize < size_t(blocks.end - blocks.begin)) {
                view.sourcePriming = false;
                const auto rowAt = [&](size_t index) {
                    index += start;
                    return blocks.begin[index / blockSize] + index % blockSize;
                };
                size_t first = classic_chat::newRowsBegin(count, view.tail, rowAt);
                if (!first) {
                    first = classic_chat::reformattedTailEnd(count, view.tail, rowAt, classic_chat::chatReplayKey);
                }
                if (first < count) {
                    first = std::max(first, count > 512 ? count - 512 : 0);
                    incoming.reserve(count - first);
                    for (size_t index = first; index < count; ++index) {
                        const auto* row = rowAt(index);
                        incoming.push_back({row, *row});
                    }
                    view.tail.clear();
                    for (size_t index = count > remember ? count - remember : 0; index < count; ++index) {
                        const auto* row = rowAt(index);
                        view.tail.push_back({row, *row});
                    }
                }
            }
            pthread_mutex_unlock(mutex);
        }
        if (!incoming.empty()) {
            std::string localName;
            if (filtering && !initial) {
                void* logic = native<void* (*)()>(0x13928f8)();
                const void* local = logic ? native<void* (*)(void*)>(0x1392c2c)(logic) : nullptr;
                if (local) localName = avatarChatName(local);
            }
            for (auto& row : incoming) {
                if (row.text.empty()) continue;
                const auto replayKey = classic_chat::chatReplayKey(row.text);
                const bool fresh = view.sourceReplay.accept(replayKey.empty() ? row.text : replayKey, now);
                const auto clean = classic_chat::plainChat(row.text);
                const auto message = classic_chat::splitChatSender(clean);
                std::string sender(message.name);
                if (filtering) {
                    const bool continuation = message.name.empty() && !clean.empty() &&
                        std::isspace(static_cast<unsigned char>(row.text.front())) && !clean.starts_with('[');
                    if (view.wrappedSpam && continuation) continue;
                    const auto signals = classic_chat::classifyChat(message.body, spamWords);
                    if (!initial && !sender.empty() && sender != localName) {
                        spamMutes.observe(sender, signals.suspicious, classic_chat::SpamMutes::Feed::Log, now);
                    }
                    view.wrappedSpam = sender != localName &&
                        (signals.definite || (!sender.empty() && spamMutes.muted(sender, now)));
                    if ((signals.definite && (sender.empty() || sender != localName)) || view.wrappedSpam) {
                        view.wrappedSpam = true;
                        continue;
                    }
                }
                if (!fresh) continue;
                if (!view.history.empty() &&
                    now - view.history.back().accepted <= std::chrono::seconds(2) &&
                    classic_chat::repeatedSystemLine(view.history.back().text, row.text)) {
                    view.history.back().accepted = now;
                    continue;
                }
                view.history.push_back({std::move(row.text), std::move(sender), now});
                rebuild = true;
            }
            if (view.history.size() > 512) {
                const size_t excess = view.history.size() - 512;
                view.history.erase(view.history.begin(), view.history.begin() + excess);
                if (!view.following) view.scroll = std::max(0.f, view.scroll - static_cast<float>(excess));
            }
        }
    }
    if (filtering && view.muteRevision != spamMutes.revision()) {
        view.muteRevision = spamMutes.revision();
        rebuild = true;
    }
    if (rebuild) {
        view.visible.rows.clear();
        for (const auto& entry : view.history) {
            if (filtering && !entry.sender.empty() && spamMutes.muted(entry.sender, now)) continue;
            auto& row = view.visible.rows.emplace_back(entry.text);
            classic_chat::stripChatDecoration(row, prefixes, icons);
            classic_chat::replaceDisplayedAccount(row, view.privateAccount, view.displayAlias);
        }
        view.visible.prepare();
        const float end = static_cast<float>(view.visible.rows.size());
        view.scroll = view.following ? end : std::clamp(view.scroll, 0.f, end);
        runWithVisibleRows(refreshScrollbar, false);
    }
    if (!view.visible.rows.empty()) runWithVisibleRows(nativeDraw, false);
}

std::string avatarChatName(const void* avatar)
{
    // DrawPlayerNameLabel reads the native display name at this offset.
    const auto& displayName = *reinterpret_cast<const std::string*>(
        static_cast<const unsigned char*>(avatar) + 0x28);
    if (displayName.size() > 128) return {};
    auto name = classic_chat::plainChat(displayName);
    if (name.starts_with('@')) name.erase(0, 1);
    const size_t suffix = name.find(' ');
    if (suffix != name.npos) name.resize(suffix);
    if (name.size() > 24 || !std::all_of(name.begin(), name.end(), classic_chat::chatIdentifier)) return {};
    return name;
}

struct MutedAvatar {
    int32_t netId;
    std::string name;
};

void* mutedAvatarWorld = nullptr;
std::unordered_map<const void*, MutedAvatar> mutedAvatars;

void clearMutedAvatarBindings(void* world)
{
    if (world && mutedAvatarWorld == world) return;
    mutedAvatars.clear();
    mutedAvatarWorld = world;
}

void* findSpeechAvatar(int32_t netId)
{
    auto* players = native<void* (*)()>(0x1362340)();
    return players && netId > 0 ? native<void* (*)(void*, int32_t)>(0x1361db0)(players, netId) : nullptr;
}

bool isSpeechAvatarMuted(void* world, const void* avatar, int32_t netId,
                         std::string name, classic_chat::SpamMutes::Time now)
{
    clearMutedAvatarBindings(world);
    if (auto it = mutedAvatars.find(avatar); it != mutedAvatars.end()) {
        if (it->second.netId == netId && (name.empty() || name == it->second.name) &&
            spamMutes.muted(it->second.name, now)) return true;
        mutedAvatars.erase(it);
    }
    if (name.empty() || !spamMutes.muted(name, now)) return false;
    if (mutedAvatars.size() < 512) mutedAvatars.emplace(avatar, MutedAvatar{netId, std::move(name)});
    return true;
}

bool hideMutedAvatar(const void* avatar)
{
    if (!drawMuteEnabled.load(std::memory_order_relaxed)) return false;
    void* logic = native<void* (*)()>(0x13928f8)();
    if (!logic || avatar == native<void* (*)(void*)>(0x1392c2c)(logic)) return false;
    clearMutedAvatarBindings(logic);
    const auto now = classic_chat::SpamMutes::Clock::now();
    const auto name = avatarChatName(avatar);
    if (auto it = mutedAvatars.find(avatar); it != mutedAvatars.end()) {
        if ((name.empty() || name == it->second.name) && spamMutes.muted(it->second.name, now) &&
            findSpeechAvatar(it->second.netId) == avatar) return true;
        mutedAvatars.erase(it);
    }
    return !name.empty() && spamMutes.muted(name, now);
}

void renderMutedAvatarShadow(void* avatar)
{
    if (!hideMutedAvatar(avatar)) native<void (*)(void*)>(0x131d770)(avatar);
}

void renderMutedAvatarBody(void* avatar)
{
    if (!hideMutedAvatar(avatar)) {
        native<void (*)(void*)>(0x131da10)(avatar);
    } else {
        const uint64_t emptyBounds = 0;
        std::memcpy(static_cast<unsigned char*>(avatar) + 0x28c, &emptyBounds, sizeof(emptyBounds));
    }
}

void renderMutedAvatarLabel(void* avatar)
{
    if (hideMutedAvatar(avatar)) return;
    const auto stockDraw = native<void (*)(void*)>(0x131dd64);
    const bool privateName = options[PrivateName].enabled;
    if (!privateName && localFlag.empty()) {
        stockDraw(avatar);
        return;
    }
    void* logic = native<void* (*)()>(0x13928f8)();
    if (!logic || avatar != native<void* (*)(void*)>(0x1392c2c)(logic)) {
        stockDraw(avatar);
        return;
    }

    // The stock draw copies this display string and reads this flag texture.
    // Restore both fields on exit and leave account and spawn data alone.
    auto* bytes = static_cast<unsigned char*>(avatar);
    struct DrawOverride {
        std::string& label;
        std::string before;
        void*& flag;
        void* previousFlag;
        bool restoreName;
        ~DrawOverride() {
            if (restoreName) label.swap(before);
            flag = previousFlag;
        }
    };
    auto& label = *reinterpret_cast<std::string*>(bytes + 0x28);
    auto& flag = *reinterpret_cast<void**>(bytes + 0x160);
    DrawOverride overrides{label, privateName ? localAlias : std::string{}, flag, flag, privateName};
    if (privateName) label.swap(overrides.before);
    if (!localFlag.empty()) {
        static std::string lastCode;
        static void* lastResources = nullptr;
        static void* customTexture = nullptr;
        void* resources = native<void* (*)()>(0x183897c)();
        if (resources && (lastCode != localFlag || lastResources != resources)) {
            lastCode = localFlag;
            lastResources = resources;
            const auto path = "interface/flags/" + localFlag + ".rttex";
            customTexture = native<void* (*)(void*, const std::string&, bool)>(0x1eb89e0)(resources, path, false);
            if (customTexture) native<void (*)(void*, bool)>(0x1ea9308)(customTexture, false);
        }
        if (resources && customTexture) flag = customTexture;
    }
    stockDraw(avatar);
}

void expireSpamBubbles(int32_t changedSpeaker = 0)
{
    struct SeenBubble {
        const void* item = nullptr;
        uint32_t start = 0;
        std::string raw;
        classic_chat::SpamSignals signals;
    };
    struct Speaker {
        const void* avatar = nullptr;
        std::string name;
        std::array<SeenBubble, 4> bubbles;
    };
    struct Node { Node* previous; Node* next; };
    static std::unordered_map<int32_t, Speaker> recent;
    static void* previousWorld = nullptr;
    static std::string previousKeywords;
    static classic_chat::SpamMutes::Time nextScan{};
    const auto wallTime = classic_chat::SpamMutes::Clock::now();
    if (!changedSpeaker) {
        if (wallTime < nextScan) return;
        nextScan = wallTime + std::chrono::milliseconds(50);
    }

    auto* logic = static_cast<unsigned char*>(native<void* (*)()>(0x13928f8)());
    if (!logic) return;
    if (logic != previousWorld || previousKeywords != spamWordsText || recent.size() > 256) {
        previousWorld = logic;
        previousKeywords = spamWordsText;
        recent.clear();
    }
    void* players = native<void* (*)()>(0x1362340)();
    if (!players) return;
    void* localPlayer = native<void* (*)(void*)>(0x1392c2c)(logic);
    auto* sentinel = reinterpret_cast<Node*>(logic + 0x1b0 + 0x18);
    const uint32_t now = native<uint32_t (*)(uint32_t)>(0x1838948)(0);
    size_t budget = 128;
    for (auto* next = sentinel->next; next && next != sentinel && budget--;) {
        auto* bubble = next;
        next = next->next;
        auto* bytes = reinterpret_cast<unsigned char*>(bubble);
        int32_t speaker;
        std::memcpy(&speaker, bytes + 0x28, sizeof(speaker));
        if (speaker <= 0 || (changedSpeaker && changedSpeaker != speaker)) continue;
        auto* items = reinterpret_cast<Node*>(bytes + 0x10);
        if (!items->next || items->next == items) continue;
        void* avatar = native<void* (*)(void*, int32_t)>(0x1361db0)(players, speaker);
        if (!avatar || avatar == localPlayer) continue;
        auto& seen = recent[speaker];
        if (seen.avatar != avatar) seen = {avatar, avatarChatName(avatar), {}};
        if (seen.name.empty()) seen.name = avatarChatName(avatar);
        bool muted = isSpeechAvatarMuted(logic, avatar, speaker, seen.name, wallTime);

        // Work backward so a third qualifying message expires older bubbles
        // during this same scan. Ignore already expired display entries.
        size_t itemBudget = seen.bubbles.size();
        for (auto* item = items->previous; item && item != items && itemBudget--; item = item->previous) {
            if (muted) break;
            auto* payload = reinterpret_cast<unsigned char*>(item);
            uint32_t start, expiry;
            std::memcpy(&start, payload + 0x28, sizeof(start));
            std::memcpy(&expiry, payload + 0x2c, sizeof(expiry));
            if (static_cast<int32_t>(expiry - now) <= 0) continue;
            const auto& raw = *reinterpret_cast<const std::string*>(payload + 0x10);
            if (raw.empty() || raw.size() > 512) continue;
            auto match = std::find_if(seen.bubbles.begin(), seen.bubbles.end(), [&](const SeenBubble& entry) {
                return entry.item == item && entry.start == start && entry.raw == raw;
            });
            if (match == seen.bubbles.end()) {
                match = std::min_element(seen.bubbles.begin(), seen.bubbles.end(),
                    [](const SeenBubble& left, const SeenBubble& right) { return left.start < right.start; });
                *match = {item, start, raw, classic_chat::classifyChat(classic_chat::plainChat(raw), spamWords)};
                if (item->next == items) {
                    spamMutes.observe(seen.name, match->signals.suspicious, classic_chat::SpamMutes::Feed::Bubble, wallTime);
                    muted = isSpeechAvatarMuted(logic, avatar, speaker, seen.name, wallTime);
                }
            }
            if (match->signals.definite) {
                const uint32_t expired = now - 1;
                std::memcpy(payload + 0x2c, &expired, sizeof(expired));
            }
        }
        // Expiry alone leaves the already-composed speech bubble around until
        // its next stock update. Erase the muted speaker's whole bubble with
        // the same list operation the game uses for empty bubbles.
        if (muted) native<void (*)(void*, void*)>(0x11a0c8c)(sentinel, bubble);
    }
}

void handleTalkBubble(void* callback, void* arguments)
{
    struct Binding { uintptr_t method, adjustment; void* object; };
    Binding binding;
    std::memcpy(&binding, callback, sizeof(binding));
    const auto stock = native<void (*)(void*, void*)>(0x13a3a8c);
    if (!options[FilterChatSpam].enabled || !arguments || binding.adjustment ||
        binding.method != gameBase + 0x138bdf8) {
        stock(callback, arguments);
        return;
    }
    void* world = native<void* (*)()>(0x13928f8)();
    const int32_t netId = readValue<int32_t>(arguments);
    auto* avatar = world && binding.object == world ? findSpeechAvatar(netId) : nullptr;
    if (!avatar || avatar == native<void* (*)(void*)>(0x1392c2c)(world)) {
        stock(callback, arguments);
        return;
    }
    // Preserve the game's talk event handling. Remove any muted speaker's
    // newly composed bubble before this display callback returns to the frame.
    isSpeechAvatarMuted(world, avatar, netId, avatarChatName(avatar), classic_chat::SpamMutes::Clock::now());
    stock(callback, arguments);
    expireSpamBubbles(netId);
}

constexpr uintptr_t kTutorialFingerTexture = 0x2a27ac8;
std::string originalFingerTexture;

void updateTutorialFinger(bool stock)
{
    auto& texture = *reinterpret_cast<std::string*>(gameBase + kTutorialFingerTexture);
    const std::string_view desired = stock ? std::string_view(originalFingerTexture) : "interface/ftue_buttons.rttex";
    if (texture != desired) texture.assign(desired);
}

// Stock Android keyboard events move the console grab to the available bottom
// edge. Keep the Rml input and the native log in separate parts of that space.
void updateClassicComposer(void* context, void* root, FindEntity findEntity, void* chat, void* editor, void* input, void* counter, bool typing)
{
    struct Dimensions { int width, height; };
    struct Composer {
        void* field = nullptr;
        void* background = nullptr;
        float fullHeight = 0.f;
        float clippedHeight = 0.f;
        std::array<int, 4> geometry{};
    };
    static Composer state;
    static const std::array<std::string, 8> properties{
        "left", "top", "width", "height", "min-width", "max-width", "min-height", "max-height",
    };
    static const std::string lineHeight = "line-height";
    static const std::string position = "pos2d", size = "size2d";
    static const std::string rectName = "LogRectBG", parentName = "ConsoleLogParent", grabName = "ConsoleGrab";
    const auto remove = native<void (*)(void*, const std::string&)>(0x2126ad8);
    const auto resize = native<void (*)(void*, const Vec2&)>(0x1e42ac0);
    const auto set = native<bool (*)(void*, const std::string&, const std::string&)>(0x21268c4);
    void* parent = root ? findEntity(root, parentName) : nullptr;
    void* rect = parent ? findEntity(parent, rectName) : nullptr;
    if (!typing || !rect || !editor) {
        if (!editor || state.field != editor) return;
        if (state.background == rect && rect) {
            Vec2 rectSize = entityVector(rect, size);
            if (std::abs(rectSize.y - state.clippedHeight) < .75f) {
                rectSize.y = state.fullHeight;
                resize(rect, rectSize);
                native<void (*)(float)>(0x17344c8)(rectSize.y);
            }
        }
        for (const auto& property : properties) remove(editor, property);
        if (counter) remove(counter, lineHeight);
        if (input) remove(input, lineHeight);
        state = {};
        return;
    }

    Vec2 rectSize = entityVector(rect, size);
    const Vec2 origin = entityVector(rect, position);
    const float width = screenWidth(), height = screenHeight();
    const auto contextSize = native<Dimensions (*)(void*)>(0x20b2c98)(context);
    if (width <= 0 || height <= 0 || contextSize.width <= 0 || contextSize.height <= 0 || rectSize.x <= 0) return;
    if (state.field != editor || state.background != rect) {
        state = {editor, rect, rectSize.y, -1.f, {}};
    } else if (std::abs(rectSize.y - state.clippedHeight) >= .75f) {
        state.fullHeight = rectSize.y;
    }

    const float fieldHeight = std::clamp(width * (29.f / 1156.f), 18.f, 56.f);
    const float fieldGap = std::max(2.f, width / 580.f);
    float availableHeight = state.fullHeight;
    if (void* grab = findEntity(parent, grabName)) {
        const float grabY = entityVector(grab, position).y;
        if (grabY > origin.y + fieldHeight + 8.f) {
            availableHeight = std::min(availableHeight, grabY - origin.y);
        }
    }
    const float logHeight = std::max(1.f, availableHeight - fieldHeight - fieldGap);
    if (std::abs(rectSize.y - logHeight) >= .75f) {
        rectSize.y = logHeight;
        resize(rect, rectSize);
        native<void (*)(float)>(0x17344c8)(logHeight);
    }
    state.clippedHeight = logHeight;
    const float scaleX = contextSize.width / width, scaleY = contextSize.height / height;
    const float parentLeft = native<float (*)(void*)>(0x2128848)(chat);
    const float parentTop = native<float (*)(void*)>(0x212887c)(chat);
    const std::array<int, 4> geometry{
        static_cast<int>(std::lround(origin.x * scaleX - parentLeft)),
        static_cast<int>(std::lround((origin.y + logHeight + fieldGap) * scaleY - parentTop)),
        static_cast<int>(std::lround(rectSize.x * scaleX)),
        static_cast<int>(std::lround(fieldHeight * scaleY)),
    };
    if (state.geometry != geometry) {
        constexpr std::array<size_t, 8> valueIndex{0, 1, 2, 3, 2, 2, 3, 3};
        for (size_t index = 0; index < properties.size(); ++index) {
            set(editor, properties[index], std::to_string(geometry[valueIndex[index]]) + "px");
        }
        const int interior = std::max(1, geometry[3] - 2);
        if (counter) set(counter, lineHeight, std::to_string(interior) + "px");
        if (input) set(input, lineHeight, std::to_string(std::max(1, interior - 2)) + "px");
        state.geometry = geometry;
    }
}

bool nativeDialogVisible(void* root, FindEntity findEntity)
{
    if (!root) return false;
    // Rml modal state does not cover the legacy dialogs built in the entity tree.
    static const std::string names[] = {
        "GenericDialog", "GenericDialogClosing", "PauseMenu", "OptionsMenu", "StoreMenu",
    };
    for (const auto& name : names) {
        if (findEntity(root, name)) return true;
    }
    return false;
}

bool showWorldSelectionConsole(void* context, void* world, void* root, FindEntity findEntity)
{
    static void* activeContext = nullptr;
    static void* activeWorld = nullptr;
    static void* createdConsole = nullptr;
    static bool consoleReady = false;
    static bool appliedWebLayout = false;
    static bool appliedHideTabs = false;
    static const std::string worldSelection = "WorldSelectMenu";
    static const std::string gameLogic = "GameLogic";
    static const std::string consoleGrab = "ConsoleGrab";
    static const std::string consoleParent = "ConsoleLogParent";
    static HandleStyle chatHandle, backpackHandle;
    if (!world || !root || findEntity(root, worldSelection) || !findEntity(root, gameLogic)) {
        if (context == activeContext) {
            updateHandleDragSpacing(false, chatHandle, backpackHandle);
            activeContext = nullptr;
            activeWorld = nullptr;
            consoleReady = false;
        }
        if (root) {
            updateHandle(findEntity(root, consoleGrab), chatHandle, options[WebHandles].enabled);
        }
        return false;
    }
    static const std::string inventoryGrab = "InventoryGrab";
    updateHandle(findEntity(root, inventoryGrab), backpackHandle, options[WebHandles].enabled);
    updateControlSizes(root, findEntity);
    if (options[ModernChat].enabled) {
        if (createdConsole && findEntity(root, consoleParent) == createdConsole) {
            native<void (*)(void*, const std::string&, bool)>(0x1e30138)(root, consoleParent, true);
        }
        createdConsole = nullptr;
        updateHandleDragSpacing(false, chatHandle, backpackHandle);
        consoleReady = false;
        activeWorld = nullptr;
        chatHandle = {};
        return false;
    }
    if (activeContext != context || activeWorld != world) {
        activeContext = context;
        activeWorld = world;
        appliedWebLayout = false;
        appliedHideTabs = false;
        // The stock setup owns the filters, log and drag lifecycle.
        native<void (*)(void*)>(0x173702c)(nullptr);
        createdConsole = findEntity(root, consoleParent);
        chatHandle = {};
        consoleReady = findEntity(root, consoleGrab) != nullptr;
        if (consoleReady) reinterpret_cast<void (*)(bool)>(gameBase + 0x171c8d4)(true);
    }
    if (consoleReady) {
        const bool web = options[WebChat].enabled;
        const bool hideTabs = options[HideTabs].enabled;
        updateLegacyLayout(root, findEntity, appliedWebLayout && !web, appliedHideTabs && !hideTabs);
        appliedWebLayout = web;
        appliedHideTabs = hideTabs;
        updateHandle(findEntity(root, consoleGrab), chatHandle, options[WebHandles].enabled);
        updateHandleDragSpacing(options[WebHandles].enabled, chatHandle, backpackHandle);
    }
    return consoleReady;
}

void updateGemAmount(void* context, void* world, void* exactLabel)
{
    struct DataAddressEntry { std::string name; int index; };
    struct DataVariable { const void* definition; const void* value; };
    static_assert(sizeof(DataAddressEntry) == 32);
    static const std::string modelName = "PlayerInfoModel", exactClass = "classic-exact-gems";
    static const std::vector<DataAddressEntry> address{{"PlayerInfo", -1}};
    static void* lastLabel = nullptr;
    static int64_t lastAmount = -1;
    bool displayExact = false;
    if (exactLabel && options[ExactGems].enabled) {
        const auto getModel = native<void* (*)(void*, const std::string&)>(0x20b9ca8);
        if (void* model = getModel(context, modelName)) {
            const auto getVariable = native<DataVariable (*)(void*, const std::vector<DataAddressEntry>&)>(0x20ea380);
            const auto player = getVariable(model, address);
            if (player.definition && player.value) {
                // The stock gemsCount formatter reads this 64-bit model member.
                int64_t amount;
                std::memcpy(&amount, static_cast<const unsigned char*>(player.value) + 0x30, sizeof(amount));
                displayExact = amount >= 0;
                if (displayExact && (exactLabel != lastLabel || amount != lastAmount)) {
                    auto digits = std::to_string(amount);
                    for (size_t split = digits.size(); split > 3;) {
                        split -= 3;
                        digits.insert(split, 1, ',');
                    }
                    native<void (*)(void*, const std::string&)>(0x21298b8)(exactLabel, digits);
                    lastLabel = exactLabel;
                    lastAmount = amount;
                }
            }
        }
    }
    if (!displayExact) lastLabel = nullptr;
    if (native<bool (*)(const void*, const std::string&)>(0x2124620)(world, exactClass) != displayExact) {
        native<void (*)(void*, const std::string&, bool)>(0x2124530)(world, exactClass, displayExact);
    }
}

void submitAndroidChat(void* context)
{
    void* resolved = native<void* (*)(void*)>(0x20b534c)(context);
    unsigned char* console;
    std::string message;
    bool ready;
    {
        const std::lock_guard lock(chatSubmit.mutex);
        if (!chatSubmit.commitRequested || !resolved || resolved != chatSubmit.input) return;
        console = static_cast<unsigned char*>(chatSubmit.console);
        if (!console || pointerAt(pointerAt(console, 0x3a8), 8) != resolved) return;
        // The native composer can still be opening during the first UI tick.
        ready = console[0x3dc] && console[0x455];
        if (!ready && std::chrono::steady_clock::now() - chatSubmit.queuedAt < std::chrono::milliseconds(300)) return;
        message = std::move(chatSubmit.pending);
        chatSubmit.commitRequested = false;
    }

    // Normal chat and slash commands share the stock console submit handler.
    // Populate the backing value it reads before handing it this submission.
    auto* owner = pointerAt(console, 0x398);
    auto* model = owner && pointerAt(owner, 0x18) ?
        native<unsigned char* (*)(void*)>(0x1c2c2e8)(owner) : nullptr;
    if (!model || message.empty()) return;
    native<void (*)(void*, const std::string&)>(0x22f9b08)(resolved, message);
    *reinterpret_cast<std::string*>(model + 8) = message;
    // The stock keyboard handler closes the composer even when submit fails.
    // This entry point preserves stock validation and closes it on success.
    if (ready && !native<bool (*)()>(0x143f674)()) {
        // Stock blur posts UpdateEditBoxInView(false), whose synthetic Back
        // can arrive after the next composer opens.
        chatCloseUntil.store(monotonicMilliseconds() + 1200, std::memory_order_release);
        if (!native<bool (*)(void*)>(0x1c542a8)(console)) {
            chatCloseUntil.store(0, std::memory_order_release);
        }
    }
}

bool frameSamplingInstalled;
std::atomic<bool> sampleFrames{false};
std::atomic<uint32_t> slowestFrameMicros{0};

uint32_t sampleBgfxFrame(bool capture)
{
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono;
    // Exclude the extra bgfx frames emitted during Android surface resets.
    const auto caller = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    if (caller == gameBase + 0x127694c) {
        static Clock::time_point previous{}, windowStart{};
        static uint32_t worst = 0;
        if (!sampleFrames.load(std::memory_order_relaxed)) {
            previous = {};
        } else {
            const auto now = Clock::now();
            if (previous == Clock::time_point{} || now - previous > seconds(2)) {
                windowStart = now;
                worst = 0;
                slowestFrameMicros.store(0, std::memory_order_relaxed);
            } else {
                const auto micros = duration_cast<microseconds>(now - previous).count();
                worst = std::max(worst, static_cast<uint32_t>(micros));
                if (now - windowStart >= seconds(1)) {
                    slowestFrameMicros.store(worst, std::memory_order_relaxed);
                    windowStart = now;
                    worst = 0;
                }
            }
            previous = now;
        }
    }
    return native<uint32_t (*)(bool)>(0x277f624)(capture);
}

void updateScreenshotAndTiming(void* world)
{
    static const std::string privateClass = "classic-private-name", privateId = "classic_screenshot_name";
    static const std::string timingClass = "classic-frame-diagnostics", timingId = "classic_frame_time";
    const auto find = native<void* (*)(void*, const std::string&)>(0x212b1d4);
    const auto hasClass = native<bool (*)(void*, const std::string&)>(0x2124620);
    const auto setClass = native<void (*)(void*, const std::string&, bool)>(0x2124530);
    const auto setMarkup = native<void (*)(void*, const std::string&)>(0x21298b8);

    static void* lastName = nullptr;
    static std::string lastAlias;
    static void* lastTiming = nullptr;
    static uint32_t lastMicros = 0;
    const bool showTiming = frameSamplingInstalled && world && options[ShowFrameRate].enabled;
    sampleFrames.store(showTiming, std::memory_order_relaxed);
    if (!world) {
        lastName = lastTiming = nullptr;
        return;
    }
    const bool privateName = options[PrivateName].enabled;
    const bool privacyChanged = hasClass(world, privateClass) != privateName;
    if (privacyChanged) setClass(world, privateClass, privateName);
    if (privateName) {
        if (void* label = find(world, privateId); label &&
            (privacyChanged || lastName != label || lastAlias != localAlias)) {
            setMarkup(label, localAlias);
            lastName = label;
            lastAlias = localAlias;
        }
    } else {
        lastName = nullptr;
    }

    const bool timingChanged = hasClass(world, timingClass) != showTiming;
    if (timingChanged) setClass(world, timingClass, showTiming);
    if (showTiming) {
        if (void* label = find(world, timingId)) {
            const auto micros = slowestFrameMicros.load(std::memory_order_relaxed);
            if (timingChanged || lastTiming != label || lastMicros != micros) {
                const std::string caption = micros
                    ? "Slowest frame (1s)  " + std::to_string((micros + 500) / 1000) + " ms"
                    : "Measuring frame times";
                setMarkup(label, caption);
                lastTiming = label;
                lastMicros = micros;
            }
        }
    } else {
        lastTiming = nullptr;
    }
}

void updateRenderingOptions()
{
    // The game's own FPS label reads this field on its render pass.
    static unsigned char* applied = nullptr;
    static unsigned char original = 0;
    const bool show = options[ShowFrameRate].enabled;
    if (!show && !applied) return;
    auto* renderer = native<unsigned char* (*)()>(0x109b6bc)();
    if (!renderer) return;
    auto* flag = renderer + 0x219;
    if (show) {
        if (applied != flag) original = *flag;
        applied = flag;
        *flag = 1;
    } else {
        if (applied == flag) *flag = original;
        applied = nullptr;
    }
}

bool updateHudContext(void* context)
{
    using GetUiRoot = void* (*)();
    using CountDocuments = int (*)(const void*);
    using GetDocument = void* (*)(void*, int);
    using FindElement = void* (*)(void*, const std::string&);
    using IsModal = bool (*)(const void*);
    using IsVisible = bool (*)(const void*, bool);
    using SetClass = void (*)(void*, const std::string&, bool);
    using IsClassSet = bool (*)(const void*, const std::string&);
    const auto countDocuments = reinterpret_cast<CountDocuments>(gameBase + 0x20b5300);
    const auto getDocument = reinterpret_cast<GetDocument>(gameBase + 0x20b52a0);
    const auto findElement = reinterpret_cast<FindElement>(gameBase + 0x212b1d4);
    const auto isModal = reinterpret_cast<IsModal>(gameBase + 0x2160e50);
    const auto isVisible = reinterpret_cast<IsVisible>(gameBase + 0x2122bc8);
    const auto setClass = reinterpret_cast<SetClass>(gameBase + 0x2124530);
    const auto isClassSet = reinterpret_cast<IsClassSet>(gameBase + 0x2124620);
    const auto getUiRoot = reinterpret_cast<GetUiRoot>(gameBase + 0x1836048);
    const auto findEntity = reinterpret_cast<FindEntity>(gameBase + 0x1e2ef58);
    static const std::string worldMarker = "classic_world_marker";
    static const std::string legacyClass = "classic-world-console";
    static const std::string gemPanelId = "classic_gems";
    static const std::string exactGemId = "classic_gems_exact", stockExactGemId = "classic_stock_gems_exact";
    static const std::string hideStockClass = "classic-hide-stock";
    static const std::string chatWindowId = "chat_window", typingClass = "classic-typing";
    static const std::string chatInput = "input-text", composerPanel = "classic_composer_panel";
    static const std::string composerCounter = "input-info";
    static const std::string dialogClass = "classic-dialog";
    void* world = nullptr;
    void* gemPanel = nullptr;
    bool modalVisible = false;
    bool startScreenVisible = false;
    const auto documentSource = native<const std::string& (*)(const void*)>(0x215feac);
    const int documentCount = countDocuments(context);
    for (int index = 0; index < documentCount; ++index) {
        void* document = getDocument(context, index);
        if (!document) continue;
        if (!world && findElement(document, worldMarker)) {
            if (isVisible(document, true)) {
                world = document;
                gemPanel = findElement(document, gemPanelId);
            }
        }
        if (!modalVisible) modalVisible = isModal(document) && isVisible(document, true);
        if (!world && documentSource(document).ends_with("StartScreen.rml")) {
            startScreenVisible = isVisible(document, true);
        }
    }
    void* root = getUiRoot();
    static const std::string optionsMenu = "OptionsMenu", consoleParent = "ConsoleLogParent";
    static const std::string worldSelection = "WorldSelectMenu";
    static bool optionsLoaded = false;
    static bool optionsWereOpen = false;
    bool optionsOpen = false;
    if (root) {
        void* menu = findEntity(root, optionsMenu);
        if (void* app = native<void* (*)()>(0x109b760)(); app &&
            (menu || world || findEntity(root, consoleParent))) {
            if (!optionsLoaded) {
                for (auto& option : options) option.enabled = optionValue(app, option.key) != 0;
                const auto appVariable = native<void* (*)(void*, const std::string&)>(0x109d338);
                if (const auto* words = variantText(appVariable(app, spamWordsKey))) setSpamWords(*words);
                if (const auto* value = variantText(appVariable(app, localAliasKey))) localAlias = sanitizeAlias(*value);
                if (const auto* value = variantText(appVariable(app, localFlagKey))) localFlag = sanitizeFlag(*value);
                optionsLoaded = true;
            }
            if (menu) {
                optionsOpen = true;
                updateOptions(menu, app, findEntity);
            }
            if (world && !menu) syncScreenOffsets(root, app, findEntity);
        }
    }
    if (optionsWereOpen && !optionsOpen) {
        resetOptionsDraft();
        optionActions.clear();
    }
    optionsWereOpen = optionsOpen;
    const ConsoleScene nextScene = [&] {
        if (options[ModernChat].enabled) return ConsoleScene::Other;
        if (root && findEntity(root, worldSelection)) return ConsoleScene::WorldSelection;
        if (world) return ConsoleScene::World;
        return startScreenVisible ? ConsoleScene::Other : consoleScene;
    }();
    consoleScene = nextScene;
    const bool legacyShown = showWorldSelectionConsole(context, world, root, findEntity);
    updateRenderingOptions();
    static void* timingContext = nullptr;
    if (world) timingContext = context;
    if (timingContext == context) {
        updateScreenshotAndTiming(world);
        if (!world) timingContext = nullptr;
    }
    const bool filterSpam = options[FilterChatSpam].enabled;
    static bool wasFiltering = false;
    if (wasFiltering && !filterSpam) {
        spamMutes.clear();
        clearMutedAvatarBindings(nullptr);
    }
    wasFiltering = filterSpam;
    drawMuteEnabled.store(filterSpam && options[HideMutedPlayers].enabled, std::memory_order_relaxed);
    if (world && filterSpam) expireSpamBubbles();
    updateBackpackFilters(root, findEntity);
    if (optionsLoaded) {
        updateTutorialFinger(options[StockHudButtons].enabled);
        syncVideoToastPreference(options[HideUnavailableVideoToast].enabled);
    }
    static void* worldChatContext = nullptr;
    if (world) {
        worldChatContext = context;
        classicChatActive.store(legacyShown, std::memory_order_release);
    } else if (worldChatContext == context) {
        worldChatContext = nullptr;
        clearMutedAvatarBindings(nullptr);
        classicChatActive.store(false, std::memory_order_release);
    }
    if (world && isClassSet(world, legacyClass) != legacyShown) {
        setClass(world, legacyClass, legacyShown);
    }
    if (world) {
        if (void* chat = findElement(world, chatWindowId)) {
            void* input = findElement(chat, chatInput);
            const bool editorFocused = input && input == native<void* (*)(void*)>(0x20b534c)(context);
            const bool typing = legacyShown && editorFocused;
            if (isClassSet(chat, typingClass) != typing) setClass(chat, typingClass, typing);
            updateClassicComposer(context, root, findEntity, chat, findElement(chat, composerPanel),
                input, findElement(chat, composerCounter), typing);
            if (typing && options[HideTabs].enabled) {
                updateLegacyLayout(root, findEntity, false, false);
            }
        }
    }
    if (world) {
        const bool stockHud = options[StockHudButtons].enabled;
        if (isClassSet(world, hideStockClass) == stockHud) setClass(world, hideStockClass, !stockHud);
        updateGemAmount(context, world, findElement(world, stockHud ? stockExactGemId : exactGemId));
    }
    if (gemPanel) {
        const bool hideGems = modalVisible || nativeDialogVisible(root, findEntity);
        if (isClassSet(gemPanel, dialogClass) != hideGems) {
            setClass(gemPanel, dialogClass, hideGems);
        }
    }
    if (legacyShown) submitAndroidChat(context);
    return originalContextUpdate(context);
}


// Rml's platform file interface is owned by the game and lives through each UI context.
FileInterface* getHudFiles()
{
    FileInterface* original = getOriginalFiles();
    if (!original) {
        return nullptr;
    }
    static std::mutex mutex;
    static std::unordered_map<FileInterface*, HudFiles*> adapters;
    std::lock_guard lock(mutex);
    auto entry = adapters.find(original);
    if (entry != adapters.end()) {
        return entry->second;
    }
    auto* adapter = new HudFiles(*original);
    adapters.emplace(original, adapter);
    return adapter;
}

// 5.62 ARM64, version code 428.
constexpr uintptr_t kGetFilesSlot = 0x29f80a0;
constexpr uintptr_t kGetFilesSymbol = 0x20d15e8;
constexpr uintptr_t kContextUpdateSlot = 0x29f88a0;
constexpr uintptr_t kContextUpdateSymbol = 0x20b2ddc;
constexpr unsigned char kEditionId[] = {
    0xc1, 0x56, 0x13, 0x83, 0x05, 0x49, 0xc9, 0x17, 0x04, 0xfc,
    0x16, 0xc4, 0x85, 0x1e, 0xcb, 0x58, 0xe6, 0x8e, 0x4c, 0xa3,
};

bool expectedBuild(const dl_phdr_info& module)
{
    for (ElfW(Half) index = 0; index < module.dlpi_phnum; ++index) {
        const auto& header = module.dlpi_phdr[index];
        if (header.p_type != PT_NOTE) {
            continue;
        }
        auto* bytes = reinterpret_cast<const uint8_t*>(module.dlpi_addr + header.p_vaddr);
        size_t offset = 0;
        while (offset + sizeof(ElfW(Nhdr)) <= header.p_filesz) {
            ElfW(Nhdr) note;
            std::memcpy(&note, bytes + offset, sizeof(note));
            offset += sizeof(note);
            const auto names = (static_cast<size_t>(note.n_namesz) + 3) & ~size_t{3};
            const auto values = (static_cast<size_t>(note.n_descsz) + 3) & ~size_t{3};
            if (names + values > header.p_filesz - offset) {
                break;
            }
            if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 &&
                std::memcmp(bytes + offset, "GNU", 4) == 0 &&
                note.n_descsz == sizeof(kEditionId) &&
                std::memcmp(bytes + offset + names, kEditionId, sizeof(kEditionId)) == 0) {
                return true;
            }
            offset += names + values;
        }
    }
    return false;
}

bool replaceImport(uintptr_t base, uintptr_t slotOffset, uintptr_t functionOffset, void* hook)
{
    auto** slot = reinterpret_cast<void**>(base + slotOffset);
    if (*slot != reinterpret_cast<void*>(base + functionOffset)) return false;
    const long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) return false;
    auto* page = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(slot) & ~(pageSize - 1));
    if (mprotect(page, static_cast<size_t>(pageSize), PROT_READ | PROT_WRITE) != 0) return false;
    __atomic_store_n(slot, hook, __ATOMIC_RELEASE);
    mprotect(page, static_cast<size_t>(pageSize), PROT_READ);
    return true;
}

bool installAvatarDrawFilter()
{
    using Draw = void (*)(void*);
    // NetAvatar shadow, body and nameplate. All three entries share a RELRO page.
    auto* table = reinterpret_cast<Draw*>(gameBase + 0x29770a8);
    const std::array<Draw, 3> original{
        native<Draw>(0x131d770), native<Draw>(0x131da10), native<Draw>(0x131dd64),
    };
    if (!std::equal(original.begin(), original.end(), table)) return false;
    const long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) return false;
    const auto address = reinterpret_cast<uintptr_t>(table);
    const auto page = address & ~(static_cast<uintptr_t>(pageSize) - 1);
    if (address + sizeof(original) > page + static_cast<uintptr_t>(pageSize)) return false;
    auto* writable = reinterpret_cast<void*>(page);
    if (mprotect(writable, static_cast<size_t>(pageSize), PROT_READ | PROT_WRITE) != 0) return false;
    table[0] = renderMutedAvatarShadow;
    table[1] = renderMutedAvatarBody;
    table[2] = renderMutedAvatarLabel;
    mprotect(writable, static_cast<size_t>(pageSize), PROT_READ);
    return true;
}

int install(dl_phdr_info* module, size_t, void* state)
{
    const std::string_view name = module->dlpi_name;
    if (!name.ends_with("/libgrowtopia.so") || !expectedBuild(*module)) return 0;

    gameBase = module->dlpi_addr;
    getOriginalFiles = reinterpret_cast<GetFiles>(gameBase + kGetFilesSymbol);
    if (!replaceImport(gameBase, kGetFilesSlot, kGetFilesSymbol,
                       reinterpret_cast<void*>(&getHudFiles))) return 1;

    originalContextUpdate = reinterpret_cast<ContextUpdate>(gameBase + kContextUpdateSymbol);
    const bool contextInstalled = replaceImport(gameBase, kContextUpdateSlot, kContextUpdateSymbol,
        reinterpret_cast<void*>(&updateHudContext));
    if (!contextInstalled) {
        __android_log_print(ANDROID_LOG_WARN, "ClassicHUD562", "HUD context handling unavailable");
    }
    consoleSubmitAvailable = contextInstalled &&
        replaceImport(gameBase, 0x2996158, 0x1c56bc4, reinterpret_cast<void*>(&chatFocusBegin)) &&
        replaceImport(gameBase, 0x29961d8, 0x1c56c94, reinterpret_cast<void*>(&chatFocusEnd));
    replaceImport(gameBase, 0x29a5488, 0x1e61910, reinterpret_cast<void*>(&optionsInputBinding));
    if (!replaceImport(gameBase, 0x29a55d8, 0x1e68fd0, reinterpret_cast<void*>(&drawClassicLog))) {
        __android_log_print(ANDROID_LOG_WARN, "ClassicHUD562", "Compact chat filtering unavailable");
    }
    if (!replaceImport(gameBase, 0x29789e8, 0x13a3a8c, reinterpret_cast<void*>(&handleTalkBubble))) {
        __android_log_print(ANDROID_LOG_WARN, "ClassicHUD562", "Immediate speech bubble filtering unavailable");
    }
    frameSamplingInstalled = replaceImport(gameBase, 0x29f7f68, 0x277f624,
        reinterpret_cast<void*>(&sampleBgfxFrame));
    avatarDrawHooksInstalled = installAvatarDrawFilter();
    if (!avatarDrawHooksInstalled) {
        __android_log_print(ANDROID_LOG_WARN, "ClassicHUD562", "Muted player drawing filter unavailable");
    }
    // All tutorial finger targets look up this texture at draw setup. The
    // supplied 5.62 APK includes a fully transparent FTUE sheet at this path.
    static_assert(sizeof(std::string) == 24);
    auto& fingerTexture = *reinterpret_cast<std::string*>(gameBase + kTutorialFingerTexture);
    originalFingerTexture = fingerTexture;
    updateTutorialFinger(false);
    *static_cast<bool*>(state) = true;
    return 1;
}

#endif
}  // namespace

#if defined(__ANDROID__)
extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*)
{
    bool installed = false;
    dl_iterate_phdr(install, &installed);
    if (installed) initVideoToastPreference(vm);
    __android_log_print(installed ? ANDROID_LOG_INFO : ANDROID_LOG_WARN,
                        "ClassicHUD562", "%s", installed ? "UI assets ready" :
                        "Exact game build or UI import unavailable. Using stock UI.");
    return JNI_VERSION_1_6;
}
#endif
