# Platforms

How to build for each system and add one. The code is shared but for two layers: the system layer (`include/os.h`, `src/base`) and the window layer (`plat_*` in `src/shell/shell.h`, `drv_*` in `drive.h`). `make lint` rejects system headers elsewhere.

| System | ARCH | System layer | Window layer | OpenSSL |
|---|---|---|---|---|
| mac | arm64 | `os_mac.c`, `os_posix.c` | `cocoa.c` | `make openssl` |
| linux | arm64, x86_64 | `os_linux.c`, `os_posix.c` | `linux_*.c` | `make openssl` |
| android | arm64 | as Linux | `linux_*.c`, `linux_android.c`, `java_android.c` | `make OS=android openssl` |
| windows | x86_64, arm64 | `os_win.c`, `tz_win.c`, `libc_win.[ch]` | `win32.c`, `*_win32.c` | `make OS=windows openssl` |

## Build

    make                                  # for this system
    make OS=linux ARCH=x86_64             # ARCH defaults to this machine's
    make OS=windows ARCH=x86_64 build/windows-x86_64/release/browser.exe
    make OS=android ARCH=arm64 apk        # build/dist/*.apk
    make PLAT=null BUILD=build/null       # macOS without a window

- Output is in `build/<os>-<arch>/<cfg>` (macOS: `build/<cfg>`). `OS` counts only on the command line.
- `make clean` drops the macOS output only; `make prune` also takes other systems' `release` and `debug`.
- Compilers and OpenSSL are looked for in `DL` (`../../dl` or `build/dl`); `MINGW=`, `NDK=`, `SSL_SRC=`, `SSL=` name others. Check published checksums. Windows: `llvm-mingw` (ucrt). Android: NDK r30 was used, API 29.
- Linux needs `clang`, `lld`, `llvm`, `make`, `perl`. GNU ld does not work. Another ARCH needs a sysroot: `CC="clang --target=x86_64-linux-gnu --sysroot=DIR"`.
- Windows needs version 1809 or later. All builds use `-fsigned-char`; x86-64 builds need x86-64-v2.
- macOS: Apple silicon, macOS 14 or later, Xcode command line tools.

## Test

    make test
    make OS=windows ARCH=x86_64 tests                  # build only
    make OS=windows ARCH=x86_64 RUN=wine test-css
    make CFG=debug SANITIZE=address,undefined,float-cast-overflow test-js

- `tests/base/os_test.c` holds a system to `os.h`; make it pass first. Tests need `third_party`.
- Left out on Windows (`POSIX` in the Makefile): tests that replace C library functions or rely on POSIX.
- Wine: unset `DISPLAY` and `WAYLAND_DISPLAY`, use its own `HOME` and `WINEPREFIX`, `LC_ALL=C.UTF-8`, and copy fonts to `drive_c/windows/Fonts`. It proves nothing about snapping, shadows, dark menus, input methods, Narrator, several screens or app containers. To see pictures there only, compile `sandbox_win.c` with `-DSANDBOX_INCOMPLETE`.
- `make suite` runs on macOS and Linux; `tool-t262` and `tool-wptrun` too.
- A static Android program can run in a `chroot` on Linux to check bionic (not Android itself).

## Without a window

`plat_null.c` keeps windows in memory, on any system:

    browser --profile=/tmp/p --drive=x.drv     # --drive=- reads stdin

Script commands include `nav`, `idle`, `rest`, `shot`, `size`, `dark`, `key`, `type`, `ax`, `state`, `pick`, `unmenu`, `field`, `button` (`drive.c`, `drive_ask.c`). With no answer the program ends with status 124 after a minute.

## Linux

`PLAT=linux`, the default there. It links the C library only; everything else is loaded at run time.

| File | Does |
|---|---|
| `linux_app.c`, `linux_input.c` | loop, windows, input queue |
| `linux_deco.c`, `linux_ask.c`, `linux_shadow.c` | resizing, menus, dialogs, shadow |
| `linux_wire.c`, `linux_wayland.c`, `linux_wldata.c`, `linux_cursor.c` | Wayland |
| `linux_x11.c`, `linux_xclip.c`, `linux_xim.c` | X11 |
| `linux_xkb.c` | keyboard layouts (`libxkbcommon`; else US) |
| `linux_bus.c`, `linux_portal.c` | D-Bus and desktop portal |
| `linux_ax.c` | AT-SPI for screen readers, including menus and dialogs |
| `linux_secret.c` | passwords in the Secret Service |
| `linux_quick.c`, `linux_open.c`, `release_linux.c` | quick window key (X11 and the Wayland portal), second start, default browser and crash places |
| `media_linux.c`, `encode_linux.c`, `services_linux.c` | video and sound; coding of pictures and sound when libx264 and libopus are there; notifications, camera, microphone, and location when GeoClue2 is there |
| `nowplaying_linux.c` | media keys and the desktop player, as MPRIS on the session bus |
| `spell_linux.c`, `printer_linux.c` | spelling with Enchant or Hunspell; printers through CUPS, when those libraries are present |

- `BROWSER_DISPLAY=wayland|x11` chooses the server.
- In tests set `DBUS_SESSION_BUS_ADDRESS` to a private or missing bus.
- `tests/shell/linux_services` records from the real camera and microphone only with `GIGABROWSE_CAPTURE` set.
- Passwords need GNOME Keyring, KWallet or KeePassXC, else none are kept. Own passkeys and space locks ask polkit for the user's password. The `.deb` installs the action under `/usr/share/polkit-1/actions`. The tar holds `share/polkit-1/actions/` under its prefix; the AppDir holds `usr/share/polkit-1/actions/`. Both also keep a copy in `lib/gigabrowse/` beside the children. Copy the file to `/usr/share/polkit-1/actions`. Without polkit, a desktop authentication agent, or the action, they stay off.
- Media keys need a session bus and a desktop that speaks MPRIS. Without the bus the browser leaves the keys alone.
- AAC, MP3, Opus and FLAC need the matching system library; the browser uses those libraries when they are present and ships none of them. H.264, HEVC and VP9 need a VA-API driver that decodes them; HEVC is claimed only when the driver has both Main and Main 10. Pages and frames of other sites have processes of their own unless `BROWSER_PROCESSES=0` or `BROWSER_FRAMES=0`; where a renderer cannot be confined they stay in the browser process.
- `make package` builds `.tar.gz`, `.deb` and AppDir (`tools/pack_linux.c`); build on the oldest C library you support. The `.deb` installs and loads `/etc/apparmor.d/gigabrowse`, an AppArmor profile for the browser and `browser-child`, `-jit`, `-gpu` and `-net` that allows user namespaces and says what each may touch ([SANDBOX.md](SANDBOX.md)). The tar holds `etc/apparmor.d/gigabrowse` under its prefix; the AppDir holds that path at its root. Both also keep a copy in `lib/gigabrowse/apparmor`. Copy the profile to `/etc/apparmor.d` and load it with `sudo apparmor_parser -r /etc/apparmor.d/gigabrowse`. The profile allows Enchant, Hunspell and Aspell dictionaries, and the CUPS sockets. WebGL uses EGL and OpenGL ES 3 from the system; without those libraries a canvas has no WebGL context. WebGPU uses the system's `libvulkan` (`src/gpu/vk_*linux.c`), loaded at run time; without a usable device there is no adapter.

## Android

Android 11 (API 30) or later, arm64, all in C (`NativeActivity` and JNI), window layer as on Linux.

| File | Does |
|---|---|
| `linux_android.c` | activity, surface, input |
| `java_android.c` | clipboard, sharing, keyboard, system bars, file chooser, opening a download |
| `fingers.c`, `softtext.c` | gestures; on-screen keyboard text |
| `phone.c`, `src/engine/touch.c` | narrow windows, touch actions, selection handles |
| `media_android.c`, `encode_android.c`, `services_android.c`, `ax_android.c` | video and sound; coding when MediaCodec can; camera, microphone, location, notifications; TalkBack. Built, untested on a phone |
| `pip_android.c`, `nowplaying_android.c` | picture-in-picture; media session, lock-screen seek and headset keys. Built, untested on a phone |
| `spell_linux.c`, `printer_linux.c` | spelling with the system checker when JNI can reach one; printers refused without CUPS |
| `tools/pack_apk.c` | package and signature, no SDK tool |

- VP9 uses MediaCodec (`video/x-vnd.on2.vp9`). If that decoder cannot start, the system
  software VP9 decoder is tried; if neither starts, playback is refused. Untested on a phone.
- Activity callbacks only leave notes; the browser has its own thread.
- The package is signed with `build/android.pem` (made if missing, `APK_KEY=`); updates need the same key.
- Passwords stay in the profile, sealed with a key of the Android Keystore.
- Without the SDK license, an NDK can be built from AOSP sources (`DL/port-ndk/android-ndk-aosp`: sysroot headers of bionic, frameworks/native, libnativehelper, liblog; system image libraries; clang, lld).
- The package holds `libbrowser_child.so`, `libbrowser_child-jit.so`, `libbrowser_child-gpu.so` and `libbrowser_child-net.so`. Pages of each site and frames of other sites run in a renderer unless `BROWSER_PROCESSES=0` or `BROWSER_FRAMES=0`. Where a renderer cannot start, they stay with the page. Connections have a process of their own, held by Landlock where the kernel has it and otherwise by the limits on its calls alone, which leave it the files of the app; `BROWSER_NETWORK_PROCESS=0` keeps connections in the browser. WebGL uses the system's EGL and OpenGL ES 3.
- Built as an APK; not tried on a real phone. Earlier container runs had no SELinux, no syscall filter, no graphics chip.
- Spelling uses the system spell checker when TextServicesManager has one; otherwise it stays refused. Printers stay refused: the phone has no CUPS.

## Windows

| File | Does |
|---|---|
| `win32.c`, `caption.c` | windows, frame, loop, own title bar buttons |
| `show_win32.c` | Direct3D 11 frames, GDI as fallback (`GIGA_GDI=1`) |
| `input_win32.c`, `ask_win32.c`, `drop_win32.c` | input, dialogs and menus, drag and drop |
| `look_win32.c`, `uia_win32.c`, `drive_win32.c` | colors, assistive technology, scripts |
| `media_win.c`, `pip_win.c` | video and sound through Media Foundation and WASAPI; the small window. Tried under Wine only |

- Passwords are in the profile, encrypted with DPAPI: any program running as you can decrypt them. Showing one asks Windows Hello or the account password.
- The default browser is registered only when you press the button.
- DLLs load from the system folder only.
- `make OS=windows ARCH=x86_64 package` makes an unsigned `.zip`; there is no installer.
- Mostly tried under Wine. On a real Windows PC images do not load; video, sound and the small window have not been tried there.
- Without a display, Wine makes windows for tests when `HKCU\Software\Wine\Drivers` has `Graphics` set to `null`.
- H.264, HEVC, VP9, AAC, Opus and FLAC need a decoder of Windows; which of them play depends on what the PC has. VP8 and AV1 are decoded by our own. Calls and recording are refused.
- Buttons and many texts stay English, even in right-to-left languages; the dialogs are still mirrored.

## Missing outside macOS

A `foo_none.c` stands in for a missing `foo_mac.c`. It must refuse; nothing may look as if it worked.

| | Linux and Windows | Where |
|---|---|---|
| Video and sound | Linux: PulseAudio or ALSA, software VP8 and AV1, VA-API for H.264, HEVC and VP9, when those system libraries are present. Android: MediaCodec, including VP9. Windows: Media Foundation and WASAPI, software VP8 and AV1, tried under Wine only | `media_linux.c`, `media_android.c`, `media_win.c` |
| Video small window | Linux: X11 or Wayland, when a desktop window is there. Android: activity picture-in-picture, untested on a phone. Windows: a topmost window, tried under Wine without a display only | `pip_linux.c`, `pip_android.c`, `pip_win.c` |
| Camera, microphone, location, notifications | Linux: V4L2, Pulse or ALSA, GeoClue2, desktop notifications. Windows: refused | `services_linux.c`, `services.c` |
| Spelling, printers | Linux: Enchant or Hunspell, and CUPS, when those libraries are present. Windows: none (PDF saving works) | `spell_linux.c`, `printer_linux.c`, `printer_none.c` |
| Media keys | Linux: MPRIS on the session bus. Android: media session callback, lock-screen seek and headset keys, untested on a phone. Windows: none | `nowplaying_linux.c`, `nowplaying_android.c`, `nowplaying_none.c` |
| Calls, recording | Linux: UDP and names of mDNS; pictures with libx264, sound with libopus, camera and microphone as for a page. Android: the same sockets and names; MediaCodec when it can code; untested on a phone. Windows: none | `sock_posix.c`, `names_linux.c`, `encode_linux.c`, `encode_android.c`, `names_none.c`, `sock_none.c` |
| Security keys (USB) | Linux: `hidraw`, untried with a real key. Windows: none | `hid_linux.c`, `hid_none.c` |
| Own passkeys, space locks | Windows: sealed file, Windows Hello. Linux: polkit, when the action and an authentication agent are there | `secret_proves()` |
| Script compiler | Linux and Android on arm64 and x86_64 compile JavaScript; Windows interprets. WebAssembly is compiled where JavaScript is | `os_code_reserve` |
| Updates | none | `update_stage_none.c` |

## Add a system

1. Write `src/base/os_<name>.c` with all of `os.h`; add the name to `OTHERS` and a Makefile branch with `MINE`. Run `test-base`, then the rest.
2. Write `src/shell/<plat>.c` with all of `plat_*` and `drv_*`; start from `plat_null.c`, set `PLAT`.
3. Write `keychain_<name>.c` (`vault.h`); until then `keychain_none.c` keeps no passwords.
4. `shell_main` calls `plat_run`, which calls `app_begin`, then `app_pump`; watch the application bell, call `app_ask_quit` before ending.

Shared helpers: `layers.h` (painting), `keydown.h` (keys and shortcuts), `drive_ax.c`, `menus.c`, `stuck_key`, `apps_bells`, `os_brand`.

## Differences

- Certificates: system store on each; Windows asks the system about unexplained chains (up to 4 s).
- Proxy: system settings (macOS, Windows); on Linux `https_proxy`, `all_proxy`, `no_proxy`, then KDE's settings, then the desktop portal ([PRIVACY.md](PRIVACY.md)).
- Time zones: Windows uses tables in `tz_win.c` (`tools/gen_tzdata.c`).
- Files: UTF-8 with `/`. Windows refuses UNC paths unless home is on one, and file modes mean nothing there. `os_safe_name` defuses reserved names.
- Folders: XDG on Linux, LocalAppData on Windows, `$HOME` on Android; `HOME` wins everywhere.
- Fonts: only system fonts are used; at least one must exist.
- JavaScript values keep 48 pointer bits; Android heap tagging is turned off.
- `gfx` vector code has twins with the same output (`-DGFX_NO_NEON`).
