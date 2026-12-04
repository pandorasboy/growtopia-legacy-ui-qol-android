# Build from source

## HUD library

Use Python 3, Android NDK r27c, and your own Growtopia 5.62 base APK. Generate the UI payload from the base APK, then build the ARM64 library from the repository root.

```sh
mkdir -p build
python3 make_payload.py /path/to/base.apk build/payload.inc

NDK_BIN=/path/to/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/bin
"$NDK_BIN/aarch64-linux-android32-clang++" -std=c++20 -O2 -fPIC -Ibuild \
  -shared -static-libstdc++ -fvisibility=hidden \
  -Wl,-soname,libclassic562.so -Wl,-z,max-page-size=16384 \
  classic_hud.cpp -o build/libclassic562.so -ldl -llog
"$NDK_BIN/llvm-strip" --strip-unneeded build/libclassic562.so
```

The base APK supplies the stock UI resources. The HUD checks the ARM64 game library build ID before applying its hooks.

## GrowSlop patcher

Use Java 21, Android SDK Platform 35, Android SDK Build-Tools 35.0.0, and [APKEditor 1.4.9](https://github.com/REAndroid/APKEditor/releases/tag/V1.4.9), which supplies dexlib2. Use your own signing keystore. The signing tool prompts for its password.

```sh
mkdir -p build
bash patcher/build.sh /path/to/jdk-21 /path/to/android-sdk \
  /path/to/APKEditor-1.4.9.jar /path/to/your-signing.jks \
  your-key-alias build/GrowSlop-562-1.0.apk
```

The patcher's build key signs the GrowSlop app. GrowSlop uses a separate on-device Android Keystore key to sign each patched game. Updates over a prior install require the matching key.

## Verify downloads

In the directory containing both downloads, run `sha256sum GrowSlop-562-1.0.apk libclassic562.so` on Linux or `shasum -a 256 GrowSlop-562-1.0.apk libclassic562.so` on macOS. Compare the results with the fingerprints in the release notes.
