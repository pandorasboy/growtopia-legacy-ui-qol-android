# Growtopia Legacy UI QoL for Android

An unofficial Android mod for Growtopia 5.62 that brings back the compact chat and HUD and adds local spam filtering. **GrowSlop** is the patcher. **`libclassic562.so`** is the mod it installs into your own game copy or loads into the original game at runtime.

**Experimental mod. Use it at your own risk.**

## 1. Installation

There are two installation methods. Choose the one you want; the files and steps are different.

- **Standard GrowSlop Patcher:** patches the installed Growtopia app and installs the modified app. This changes the APK signing certificate.
- **Advanced runtime installation:** Magisk/Zygisk loads the HUD library into the original Growtopia process. The game APK is not patched or re-signed. The tested setup used **Virtual Master – Android Clone** with a rooted Android 11 guest. A separate physical-device procedure is included for rooted phones, but that route has not yet been independently tested.

**Before you start:** You need **Android 11 or newer**, an **ARM64 device**, and the supported **Growtopia 5.62** app installed. GrowSlop automatically uses the installed game and its splits. The game APK may have its own Android version requirement.

**Sign-in.** The maintainer confirmed **legacy login**. **Google sign-in does not work in the standard patched-app build** because its signing certificate does not match the registered Android OAuth client. **Google sign-in succeeded in the reported rooted Android 11 Virtual Master – Android Clone guest using the runtime method**: that method leaves the original app package and signing certificate unchanged. **Apple ID sign-in was not tested.** The maintainer only confirmed that the browser page opens and had no Apple ID account available for testing.

### 1A. Standard installation with GrowSlop Patcher

1. Get **GrowSlop-562-1.0.apk** and **libclassic562.so** from the [public v1.0 release](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/tag/v1.0). Install GrowSlop and leave the official Growtopia app installed until the patch is ready.
2. Open GrowSlop, tap **Select .so**, and choose `libclassic562.so`.
3. Tap **Patch and install**. If Android asks you to allow GrowSlop to install apps, enable that permission, return to GrowSlop, and tap **Patch and install** again.
4. GrowSlop patches the installed Growtopia 5.62 app and prepares the modified installation. Because the patched app is signed with GrowSlop's on-device signing key, Android cannot install it over the official app with its different signing certificate. When GrowSlop says the first-time replacement is required, uninstall the official Growtopia app only if you are ready to remove its local data. **Uninstalling can erase local data.**
5. Return to GrowSlop and tap **Install patched APK**. Approve Android's installer prompt. Open the patched game and scroll to the bottom of **Options**.

Later patches signed with the same on-device GrowSlop key can update the patched game in place.

### 1B. Advanced runtime installation in Virtual Master – Android Clone (tested setup)

[Virtual Master – Android Clone on Google Play](https://play.google.com/store/apps/details?id=com.clone.android.dual.space) runs a separate Android system inside your phone. In the steps below, that separate system is called the **Virtual Master guest**. The reported successful runtime test used an **Android 11 ARM64 guest**.

**Requirements**

- Virtual Master – Android Clone installed from its [Google Play listing](https://play.google.com/store/apps/details?id=com.clone.android.dual.space).
- An Android 11 or newer ARM64 guest (`arm64-v8a`).
- Working Magisk root **inside the guest**, with Zygisk enabled. Root on the host phone alone is not enough.
- The original supported Growtopia 5.62 ARM64 app installed inside the guest under package name `com.rtsoft.growtopia`.
- Magisk 24.3 or newer.

**Steps**

1. Install [Virtual Master – Android Clone](https://play.google.com/store/apps/details?id=com.clone.android.dual.space) from Google Play and start an Android 11 ARM64 guest. The reported test used Android 11.
2. Inside the guest, confirm that Magisk root is already working. Open Magisk Settings, enable **Zygisk**, and reboot the guest. Installing the Magisk app alone does not root the guest.
3. Install the original supported Growtopia 5.62 ARM64 app inside the guest. Keep its original package name, `com.rtsoft.growtopia`.
4. Open the [public runtime-v1.0 release](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/tag/runtime-v1.0) from inside the guest and download **GrowSlop-Runtime-v1.0.zip**. Do not extract the ZIP.
5. Open Magisk **inside the guest** → **Modules** → **Install from storage**. Select `GrowSlop-Runtime-v1.0.zip`.
6. Reboot the Virtual Master guest.
7. Launch the original Growtopia app inside the guest.

**Google sign-in succeeded in the reported rooted Android 11 guest test.** The runtime module does not replace the game APK: it loads the HUD library into the original app process. The original package name and signing certificate therefore remain in place. Root does not bypass Google OAuth; this method avoids changing the app identity through APK re-signing. This result is specific to the reported test environment and is not a guarantee for every guest image or device.

**Important:** Virtual Master provides the separate Android environment; it does not automatically mean that the guest is rooted. The guest must have its own working Magisk/Zygisk setup. If Magisk root is available only on the host phone, this module will not load inside the guest.

### 1C. Advanced runtime installation on a physical rooted Android device

This procedure uses the **same `GrowSlop-Runtime-v1.0.zip`** as the Virtual Master method. It is a separate installation environment, not a separate module build.

**Requirements:** Android 11 or newer, ARM64 (`arm64-v8a`), Magisk root installed on the physical phone, Zygisk enabled, and the supported original Growtopia 5.62 ARM64 app.

1. Confirm that Magisk root is working on the physical phone. In Magisk Settings, enable **Zygisk** and reboot the phone.
2. Download **GrowSlop-Runtime-v1.0.zip** from the [public runtime-v1.0 release](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/tag/runtime-v1.0). Do not extract it.
3. Open Magisk → **Modules** → **Install from storage** and select the ZIP.
4. Reboot the phone and launch the original Growtopia app.

The ZIP and Magisk installation steps are the same, but the target root environment differs: Virtual Master installs the module into the guest's Magisk/Zygisk environment; a physical phone installs it into that phone's own Magisk/Zygisk environment. **The reported successful test was in Virtual Master. Physical-device compatibility has not yet been independently tested.** Compatibility can vary with the device, ROM, Android version, ABI, Magisk version, and Growtopia build.

### Runtime method: known limitations

- **Hide unavailable video toast** is not currently exposed as a checkbox in the runtime-only method. The HUD library contains the native option logic, but it expects the Java field `SharedActivity.classic562HideUnavailableVideoToast`. The standard APK patcher adds that field and patches `SharedActivity.makeToastUI()`; the runtime method leaves the APK's DEX files untouched. This is a Java/Dex integration gap, not a stripped or reduced `.so`.
- Java-dependent helpers such as the keyboard bridge and system-bar integration still need class-loader-aware initialization and separate testing.
- A successful Magisk ZIP installation does not by itself prove that Zygisk loaded the module. Check Magisk's module status and logs if the HUD does not appear.

For runtime logs, use ADB:

```sh
adb logcat -s GrowSlopZygisk ClassicHUD562
```

Expected loader messages include `Prepared runtime loading for com.rtsoft.growtopia`, `Staged the existing libclassic562.so`, and `Calling the existing HUD library JNI_OnLoad`. The HUD library should report `ClassicHUD562: UI assets ready`.

To disable the runtime method, disable or remove **GrowSlop Runtime** in Magisk and reboot. The original Growtopia APK remains unchanged.

## 2. UI

- **Chat and layout.** Switch between legacy and modern chat. Hide chat tabs, message icons, and channel labels. Restore the old chat position and the slimmer chat and backpack handles.
- **HUD and performance.** Use classic-size movement controls and a compact HUD, or restore the stock HUD buttons. Show the exact gem balance, hide backpack search and filters, suppress the unavailable-video notice, and display FPS and slowest-frame timing.
- **Local identity.** Set or hide your display name and choose a two-letter flag code. These changes are local to your screen. Some stock account dialogs can still show your account name.

<details>
<summary>Chat and layout</summary>

![Chat and layout settings with the legacy layout and slimmer handles enabled](docs/images/chat-and-layout.jpg)

</details>

<details>
<summary>HUD and performance</summary>

![HUD and performance settings with the exact gem balance enabled](docs/images/hud-and-performance.jpg)

</details>

<details>
<summary>Local identity</summary>

![Local identity settings with an example name and two-letter flag code](docs/images/local-identity.jpg)

</details>

## 3. Spam blocker

**Filter spam locally** hides recognized spam in classic chat and in-world speech bubbles. Three consecutive suspicious messages from the same sender within two minutes trigger a 60-minute local mute. **Hide muted players locally** also hides their avatar, name, and shadow during the mute. Add your own comma-separated words or phrases with **Add words** and manage them individually with **Remove**. Filtering affects your view of the world and has no effect on server moderation.

![Spam filter with local muting and a saved custom-word list](docs/images/spam-filter.jpg)

## Showcase

The showcase is from **NOOB**. The stock `/who` output lists other players in the world while muted bots are hidden from the local view. The legacy HUD, local name and flag, and full gem balance are visible.

![NOOB showcase with the /who output, legacy HUD, local name and flag, and exact gem balance](docs/images/noob-showcase.jpg)

## Source and verification

The [patcher source](patcher/), [HUD source](classic_hud.cpp), and [runtime loader source](runtime/zygisk/) are available for inspection. In the standard patcher method, GrowSlop reads the installed game on your device, adds the loader and mod, and signs the resulting APK with its Android Keystore key. The runtime method instead loads the existing HUD library into the original app process and does not modify or re-sign the APK.

The [public v1.0 release](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/tag/v1.0) contains the standard GrowSlop patcher APK and HUD library. The separate [public runtime-v1.0 release](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/tag/runtime-v1.0) contains the Magisk/Zygisk module ZIP, its SHA-256 checksum, and a standalone [libclassic562.so](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases/download/runtime-v1.0/libclassic562.so) with its own checksum. The standalone library is the same binary as the one in the standard v1.0 release. These are separate release tracks; the runtime ZIP is not part of the patcher v1.0 release. The maintainer previously saw a Play Protect block on one device. The project has no independent security audit.

The repository does not include a Growtopia game APK. For a local build, see [Build from source](docs/build.md). This project is independent of the game's publisher. See [third-party notices](docs/notices.md) for licenses and attributions.

## Credits and external links

- **Magisk** by John Wu (topjohnwu): [official GitHub repository](https://github.com/topjohnwu/Magisk). Magisk provides root management and the Zygisk module framework.
- **Zygisk**: see the [official Magisk Zygisk developer documentation](https://topjohnwu.github.io/Magisk/guides.html#zygisk) and [Zygisk module sample/API](https://github.com/topjohnwu/zygisk-module-sample). The included `zygisk.hpp` API header retains its original copyright and license notice.
- **Virtual Master – Android Clone** by Eden Technology HongKong Limited: [Google Play listing](https://play.google.com/store/apps/details?id=com.clone.android.dual.space). It is the separate Android environment used for the reported rooted guest test. It is optional, is not bundled with GrowSlop, and is not affiliated with this project.

This project is independent of Growtopia's publisher and the third-party projects listed above.
