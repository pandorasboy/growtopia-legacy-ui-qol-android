# GrowSlop Runtime (Magisk / Zygisk)

GrowSlop Runtime is an advanced installation method for loading the existing `libclassic562.so` into the **original Growtopia app process**. It does not rebuild, patch, or re-sign the Growtopia APK.

The runtime module contains the existing HUD library and a small Zygisk loader. It does not require a Growtopia APK as a build input.

## Tested setup: Virtual Master – Android Clone

[Virtual Master – Android Clone on Google Play](https://play.google.com/store/apps/details?id=com.clone.android.dual.space) runs a separate Android system inside the host phone. In this guide, that separate guest system is called the **Virtual Master guest**. The reported successful test used an **Android 11 ARM64 guest**.

### Requirements

- [Virtual Master – Android Clone from Google Play](https://play.google.com/store/apps/details?id=com.clone.android.dual.space).
- An Android 11 or newer ARM64 guest (`arm64-v8a`).
- Working Magisk root installed **inside the guest**, with Zygisk enabled.
- The original supported Growtopia 5.62 ARM64 app installed inside the guest under package name `com.rtsoft.growtopia`.
- Magisk 24.3 or newer.

**Host root is not guest root.** Root on the physical phone that runs Virtual Master does not automatically give root to the Android guest. Magisk must work inside the guest itself. Installing the Magisk APK alone is not sufficient to root the guest.

### Installation steps

1. Install [Virtual Master – Android Clone](https://play.google.com/store/apps/details?id=com.clone.android.dual.space) from Google Play and start an Android 11 ARM64 guest. The reported test used Android 11.
2. Inside the guest, verify that Magisk root is already working. In Magisk Settings, enable **Zygisk**, then reboot the guest.
3. Install or import the original supported Growtopia 5.62 ARM64 app inside the guest. Keep the original package name, `com.rtsoft.growtopia`.
4. Open the [public runtime-v1.0 release](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/tag/runtime-v1.0) in the guest browser and download **GrowSlop-Runtime-v1.0.zip**. Do not extract the ZIP.
5. Open Magisk inside the guest → **Modules** → **Install from storage**. Select `GrowSlop-Runtime-v1.0.zip`.
6. Reboot the Virtual Master guest.
7. Launch the original Growtopia app inside the guest.

### Google sign-in result

**Google sign-in succeeded in the reported rooted Android 11 Virtual Master guest test.** The runtime method leaves the original Growtopia APK, package name, and signing certificate unchanged. It loads the HUD library into the original app process rather than installing a re-signed APK. This preserves the Android app identity used by the existing Google OAuth configuration; root itself does not bypass OAuth.

This is a result reported for the tested guest configuration, not a guarantee for every Android guest, ROM, Google Play services version, or game build.

## Advanced alternative: physical rooted Android device

The physical-device procedure uses the **same `GrowSlop-Runtime-v1.0.zip`**. There is no separate ZIP for physical devices.

### Requirements

- Android 11 or newer.
- ARM64 userspace (`arm64-v8a`).
- Magisk root installed on the physical device, with Zygisk enabled.
- The original supported Growtopia 5.62 ARM64 app installed under `com.rtsoft.growtopia`.

### Installation steps

1. Confirm Magisk root is working on the physical phone.
2. In Magisk Settings, enable **Zygisk** and reboot the phone.
3. Download **GrowSlop-Runtime-v1.0.zip** from the [public runtime-v1.0 release](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/tag/runtime-v1.0). Do not extract it.
4. Open Magisk → **Modules** → **Install from storage** and select the ZIP.
5. Reboot the phone and launch the original Growtopia app.

**Testing status:** the reported successful test was in the Virtual Master Android 11 guest. The physical-device procedure is documented as the corresponding installation path, but it has not yet been independently tested. Compatibility may vary with the device, ROM, Android version, ABI, Magisk version, and Growtopia build.

## How the runtime loader works

1. Magisk/Zygisk loads the module into the target app process.
2. The loader stages the bundled `libclassic562.so` in the app's private files directory.
3. It waits for the game's `libgrowtopia.so` to load.
4. It opens the HUD library and calls its existing `JNI_OnLoad`.
5. The HUD library performs its own supported-build/import checks and installs its existing native hooks.

The module targets the original package name `com.rtsoft.growtopia`. It does not replace the APK, change its signing certificate, or need the original game APK during the CI build.

## Current limitations

- **Hide unavailable video toast** is not currently available as a checkbox in the runtime-only method. The HUD library contains the native option logic, but it expects the Java field `SharedActivity.classic562HideUnavailableVideoToast`. The standard APK patcher adds that field and patches `SharedActivity.makeToastUI()`; the runtime method leaves the APK's DEX files untouched. This is a Java/Dex integration gap, not a different or stripped HUD library.
- Java-dependent helpers such as the keyboard bridge and system-bar integration still need class-loader-aware initialization and separate testing.
- A successful ZIP installation does not prove that Zygisk loaded the module. Check Magisk's module status and logs if the HUD does not appear.

## Verify and troubleshoot

If ADB is available, capture:

```sh
adb logcat -s GrowSlopZygisk ClassicHUD562
```

Expected loader messages include:

- `Prepared runtime loading for com.rtsoft.growtopia`
- `Staged the existing libclassic562.so`
- `Waiting for the game's native library`
- `Calling the existing HUD library JNI_OnLoad`

The HUD library should report:

```
ClassicHUD562: UI assets ready
```

If it reports `Exact game build or UI import unavailable. Using stock UI.`, the installed game build may not match the supported 5.62 ARM64 build, or a required import could not be hooked.

If Magisk reports **Zygisk module not loaded due to incompatibility**, check Magisk's logs. Confirm Zygisk is enabled, the environment is ARM64, and you installed the current release ZIP. A successful ZIP installation alone does not prove that the native Zygisk module loaded.

To disable the runtime loader, disable or remove **GrowSlop Runtime** in Magisk and reboot. The original Growtopia APK and its signing certificate remain unchanged.

## Credits and external links

- **Magisk** by John Wu (topjohnwu): [official GitHub repository](https://github.com/topjohnwu/Magisk).
- **Zygisk**: [Magisk Zygisk developer documentation](https://topjohnwu.github.io/Magisk/guides.html#zygisk) and [Zygisk module sample/API](https://github.com/topjohnwu/zygisk-module-sample). The included `zygisk.hpp` header retains its upstream copyright and license notice.
- **Virtual Master – Android Clone** by Eden Technology HongKong Limited: [Google Play listing](https://play.google.com/store/apps/details?id=com.clone.android.dual.space). This third-party app is used for the guest-based test, is not included in this module, and is not affiliated with GrowSlop.

## Build contents and binary verification

The public build workflow downloads `libclassic562.so` from this repository's standard [v1.0 release](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/tag/v1.0), verifies it against the pinned SHA-256 digest, and packages it with the Zygisk loader. The separate [runtime-v1.0 release](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/tag/runtime-v1.0) publishes both the complete module ZIP and the same `libclassic562.so` as a standalone asset, each with a SHA-256 checksum. The runtime release remains separate from the standard patcher `v1.0` release.

No Growtopia APK is downloaded or required by this workflow.
