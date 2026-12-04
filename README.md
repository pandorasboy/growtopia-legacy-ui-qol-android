# Growtopia Legacy UI QoL for Android

An unofficial Android mod for Growtopia 5.62 that brings back the compact chat and HUD and adds local spam filtering. **GrowSlop** is the patcher. **`libclassic562.so`** is the mod it installs into your own game copy.

**Experimental mod. Use it at your own risk.**

## 1. Installation

**Before you start:** You need **Android 11 or newer**, an **ARM64 device**, and a supported **Growtopia 5.62** installation or APK. The patcher checks the game library before making changes. The game APK may have its own Android version requirement.

**Sign-in.** The maintainer confirmed **legacy login**. **Google sign-in does not work** in the patched build because its signing certificate does not match the registered Android OAuth client. **Apple ID sign-in was not tested.** The maintainer only confirmed that the browser page opens and had no Apple ID account available for testing.

1. Get **GrowSlop-562-1.0.apk** and **libclassic562.so** from [Releases](https://github.com/pandorasboy/growtopia-legacy-ui-qol-android/releases). Install GrowSlop and leave Growtopia installed until the patch is ready.
2. Open GrowSlop, tap **Select .so**, and choose `libclassic562.so`. GrowSlop can patch an installed Growtopia 5.62 and its splits. If you have a supported standalone APK, open **APK file options → Choose a local APK**. Use **Name and icon** if you want to change how the game appears in your launcher.
3. Tap **Patch and install**. If Android asks, allow GrowSlop to install apps, then return and tap the button again. If you selected a local APK, tap **Patch APK** instead. The patched game uses Growtopia’s original package ID with a different signing certificate, so Android requires you to uninstall the official game before installing the patched copy. **Uninstalling can erase local data.**
4. After the patch is ready and you have uninstalled the official game, return to GrowSlop, tap **Install patched APK**, and approve Android’s prompt. Open the patched game and scroll to the bottom of **Options**.

Later patches signed with the same on-device GrowSlop key can update the patched game in place.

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

The [patcher source](patcher/) and [HUD source](classic_hud.cpp) are here for inspection. GrowSlop reads the game copy on your device, adds the loader and mod, and signs the resulting APKs with its Android Keystore key. Each release lists SHA-256 fingerprints for verifying the downloads. The maintainer previously saw a Play Protect block on one device. The project has no independent security audit.

The repository does not include a Growtopia game APK. For a local build, see [Build from source](docs/build.md). This project is independent of the game's publisher. See [third-party notices](docs/notices.md) for the loader and build dependencies.
