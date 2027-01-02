<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/brand/png/gigabrowse-banner-dark@2x.png">
  <img src="assets/brand/png/gigabrowse-banner-light@2x.png" alt="GigaBrowse. A browser that keeps quiet. For Mac, with its own engine. Ads and trackers blocked." width="100%">
</picture>

<p align="center">
  <a href="LICENSE"><img alt="License: MPL 2.0" src="https://img.shields.io/badge/license-MPL_2.0-blue"></a>
  <img alt="Language: C17" src="https://img.shields.io/badge/language-C17-555555">
  <img alt="Platform: macOS" src="https://img.shields.io/badge/platform-macOS_arm64-lightgrey">
  <img alt="Status: early" src="https://img.shields.io/badge/status-early_v0.1-orange">
  <img alt="Dependencies: OpenSSL only" src="https://img.shields.io/badge/dependencies-OpenSSL_only-success">
  <a href="https://github.com/sponsors/jaywyawhare"><img alt="Gift me Claude" src="https://img.shields.io/badge/gift_me-Claude-d97757?logo=githubsponsors&logoColor=white"></a>
</p>

<p align="center"><sub>Gift me Claude: sponsorships pay for my Claude subscription.</sub></p>

GigaBrowse is a web browser written from scratch in C17: its own engine, JavaScript included, and its own interface, with OpenSSL as the only third-party library.

Website: [jaywyawhare.github.io/gigabrowse](https://jaywyawhare.github.io/gigabrowse/)

## Status

Version 0.1, early. No outside party has reviewed its security.

| System | State |
|---|---|
| macOS (Apple silicon, 14 or later; only run on 26) | usable |
| Linux (X11, Wayland) | partial: H.264, HEVC and VP9 need VA-API; media keys need a session bus |
| Windows | partial: video, sound and picture-in-picture are built, not tried on a real PC; on a real PC images do not load |
| Android 11 or later | partial: built, untested on a phone |

## Build and run

On macOS you need the Xcode command line tools (`xcode-select --install`).

    make openssl -j8      # once: downloads OpenSSL, checks its sum, builds it in build/dl
    make app -j8          # build/GigaBrowse.app
    open build/GigaBrowse.app

    make -j8              # the bare binary and all tools, in build/release/
    build/release/browser --profile=/tmp/try https://example.org
    build/release/browser --headless --screenshot=page.png --window-size=1280,800 https://example.org
    build/release/browser --help

Other systems: [docs/PLATFORMS.md](docs/PLATFORMS.md).

## Automation and MCP

Two ways for a program on this computer to drive the browser:

- `browser --mcp` connects an MCP client to the running browser on stdin and stdout. It stays off until you turn it on at `about:agents`; each right is asked for, and private windows, locked spaces and password and card fields are not reachable.
- `browser --remote-debugging-port=0 --profile=DIR` opens the DevTools protocol on this computer only, for automation tools and MCP servers that speak that protocol. It prints an address of the form `ws://127.0.0.1:PORT/devtools/browser/SECRET`; give the tool that exact address (as its CDP endpoint). The plain `/json/version` path is refused without the secret.

A driven browser reports `navigator.webdriver`. More in [docs/FEATURES.md](docs/FEATURES.md) and [docs/PRIVACY.md](docs/PRIVACY.md).

## Features

- Sidebar tabs with pinned tabs, folders, spaces (each may have its own sign-ins and a lock) and split views.
- A command bar (⌘K) that finds commands, tabs, history and settings.
- Blocks ads and trackers from a short built-in list (about 270 hosts), on by default. Larger filter lists and lists of dangerous sites are opt-in.
- Fingerprinting defences.
- Passwords, one-time codes, passkeys, cards and addresses, kept in the system keychain.
- A PDF reader, a reader view, printing to PDF, saved page copies with highlights.
- Video and audio on macOS and Linux. On Android they are built, untested on a phone. WebGL 1 and 2 on macOS, and on Linux and Android when EGL and OpenGL ES 3 are present; on Android it has not been run. Calls (WebRTC) and recording on macOS, Linux and Android; on Android they are untested on a phone, and on Linux they need libx264, libopus and VA-API H.264 decoding at run time.
- "Connect a Phone": pages, texts and one-time codes from a phone over your own network, without an account. Off by default.
- Extensions in the `.crx` format, and import of bookmarks and sign-ins from other browsers.
- Sync through a folder you choose, encrypted, without an account.
- Developer tools, a DevTools protocol port for automation, and a headless mode.

## Limits

- Many sites look or behave wrong. There is no protected video (DRM), no translation and no way to pay through Payment Request.
- **Security:** not reviewed by an outside party. Do not use it for banking or mail; use a scratch profile.
- On macOS, Linux and Android, each site's pages and frames of other sites run in processes of their own; where a renderer cannot start, they stay in the browser process. They are confined on macOS, and on Linux where the system allows the sandbox. On Android they are held only by seccomp and `no_new_privs`, untried on a phone. Network code is confined on macOS, on Linux where the system allows the sandbox, and on Android, where without Landlock only its system calls are limited, not its files. On Windows, pages run in the browser process.
- Scripts, layout and painting share one thread: a busy page stalls the interface until it is stopped.
- The interface translations are machine made and not checked by native speakers.
- The app is not notarized, and no update server exists.

The full list is in [docs/LIMITS.md](docs/LIMITS.md).

## Documentation

| File | For |
|---|---|
| [docs/FEATURES.md](docs/FEATURES.md) | what the browser does |
| [docs/SHORTCUTS.md](docs/SHORTCUTS.md) | keys and the command bar |
| [docs/LIMITS.md](docs/LIMITS.md) | what is missing or weak |
| [docs/PRIVACY.md](docs/PRIVACY.md) | what sites and servers learn |
| [docs/SANDBOX.md](docs/SANDBOX.md) | processes and confinement |
| [docs/PAIRING.md](docs/PAIRING.md) | how two of our browsers pair |
| [docs/SECURITY-PATTERNS.md](docs/SECURITY-PATTERNS.md) | known kinds of browser bugs, checked here |
| [docs/EXTENSIONS.md](docs/EXTENSIONS.md) | what extensions can do |
| [docs/SYNC.md](docs/SYNC.md) | how sync works |
| [CONTRIBUTING.md](CONTRIBUTING.md) | how to send a change |
| [docs/CONTRACT.md](docs/CONTRACT.md) | code rules, layout, tests |
| [docs/ENGINE.md](docs/ENGINE.md) | the engine |
| [docs/PLATFORMS.md](docs/PLATFORMS.md) | building and porting to each system |
| [docs/RELEASE.md](docs/RELEASE.md) | signing and shipping a release |
| [docs/WPT.md](docs/WPT.md), [docs/WPT-RESULTS.md](docs/WPT-RESULTS.md) | conformance tests and results |

## Licence

Mozilla Public License 2.0: see `LICENSE` and `NOTICE`. Third-party work is listed in `src/shell/credits.c`, and `about:credits` shows it.
