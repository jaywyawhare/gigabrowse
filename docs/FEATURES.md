# Features

What the browser does, mostly on macOS. Keys: [SHORTCUTS.md](SHORTCUTS.md). Gaps: [LIMITS.md](LIMITS.md).

## Tabs

- Sidebar or strip on top. Pinned tabs return to their address when closed; Tidy closes copies, empty tabs and those unused for a day, with Undo.
- Folders (16 deep), split views of up to four pages, up to 12 favorites, several tabs chosen at once.
- Unused tabs sleep after two hours (30 minutes or never in settings; sooner when memory is short). Tabs holding typed input or downloading stay awake.
- Closed tabs go to `about:archive` for 90 days by default. Open windows are copied at most every six hours, `about:backups`.
- Live folders fill from feeds (RSS, Atom, JSON Feed) or GitHub lists and searches, without cookies or sign-in.
- Quick windows hold one page; a global key can be set in `about:links`. Rules there send links to a space or window.

## Spaces and private windows

- A space shares sign-ins with another space or has its own cookies, storage, cache and connections.
- A space can have a lock (Touch ID or the Mac password). Its videos pause. With its own sign-ins, its site data is encrypted while locked.
- Private windows keep cookies, storage, history and permissions in memory only. They do not hide your IP address or your traffic from the network. Downloaded files stay.

## Privacy and safety

- Blocks ads and trackers from a short built-in list of about 270 hosts (`src/shell/block.c`), on by default. The larger, opt-in EasyList, EasyPrivacy and uBlock Origin lists, fetched only after you agree.
- Own rules remove ads from YouTube player answers; they are tested on copies of those answers only.
- Optional lists of phishing and malware sites (HaGeZi Threat Intelligence Feeds, Phishing.Database), looked up on your computer.
- Risky downloads wait for "Keep" or "Delete"; secure pages get no files over plain http.
- Strips tracking parameters, limits referrers, partitions third-party storage, sends `Sec-GPC`, tries https first. Optional https-only mode, encrypted DNS and proxy settings, proxy scripts included.
- The browser contacts no server of its own accord, unless you allowed a site to push (`tests/shell/test_quiet.c`).
- Site questions (location, camera and so on) are answered per visit, session or always, apart for each set of sign-ins; `about:permissions` takes answers back.
- A page of the internet asks before it loads from or sends to your local network or this computer; one that came over plain http is refused. Not asked about: see [LIMITS.md](LIMITS.md).
- Details: [PRIVACY.md](PRIVACY.md).

## Passwords and forms

- Passwords are filled only on the origin they were saved on, after you pick one. One keychain item per profile, unlocked by Touch ID or password.
- One-time codes (TOTP), CSV import and export, passkeys and USB security keys (CTAP 2).
- Addresses in a profile file, cards in the keychain without security code.

## Phone

- "Connect a Phone" (`about:phone`, off by default) brings pages, texts, the clipboard and one-time codes from a phone, and sends pages to it, over your own network. It uses the KDE Connect app, or our own browser on Android ([PAIRING.md](PAIRING.md)).
- Files, commands, remote control, contacts and SMS are refused. Nothing opens or fills by itself.
- A pasted message leaves only its code in a field for one-time codes.
- On macOS a page can be offered to your other Apple devices (Handoff). Off by default.

## Reading and media

- Pickers for date, time, month, week and color fields; spelling checked by macOS, or on Linux by Enchant or Hunspell when those libraries are present.
- PDF reader of our own, with search, forms and passwords. Scripts in PDF files never run.
- Reader view, print preview with PDF output, "Take Picture of Page", "Save Page as Markdown".
- Kept pages (⌘D) store a text copy, note and highlights, searchable and readable when the page is gone. Collections can fill themselves by a saved search; export as a bookmarks file or Markdown.
- AVIF. Video and audio on macOS and Linux. On Android they are built, untested on a phone. Web Audio on macOS and Linux; on Android it is built, untested on a phone. WebGL 1 and 2 on macOS. WebRTC calls and recording on macOS, Linux and Android, when a camera or microphone and an encoder of the system are there; on Android they are untested on a phone, and on Linux they need libx264, libopus and VA-API H.264 decoding at run time. On Linux and Android, WebGL 1 can create a context, clear, read pixels and draw a triangle when EGL and OpenGL ES are present. Media Source and HLS on macOS.
- Game controllers, Pointer Lock and full screen; Esc always gets out.

## Other

- Extensions: [EXTENSIONS.md](EXTENSIONS.md). Sync: [SYNC.md](SYNC.md).
- Import (`about:import`, `about:signins`): bookmarks, history and, if chosen, cookies from other browsers on this computer; also spaces, favorites and pinned tabs where the other browser has them. Exported bookmark and password files.
- AI agents on this computer can use pages over MCP (`browser --mcp`). Off until turned on at `about:agents`; each right is asked for; no access to private windows, locked spaces or password and card fields.
- Downloads of large files run in up to four parts at once, and can be paused and resumed.
- Interface in English, Hindi, Spanish, German, French, Portuguese, Japanese and Arabic.
- Screen reader support (VoiceOver; parts only on Linux and Windows), keyboard access, contrast held to WCAG 2.2 AA by tests.
- Crash reports and updates exist only in builds that name a server.

## Developer tools and automation

- Panels: Elements, Console, Sources, Device, Network, Performance, Storage.
- DevTools protocol for automation tools. Closed until "Let Other Developer Tools Connect" or `--remote-debugging-port=0 --profile=DIR`; listens on this computer only.
- `--headless` prints DOM, Markdown, a picture, PDF or links; `--eval`, `--wait-for`, `--jobs`, `--status`.

## Profile and app

- The profile is in `~/Library/Application Support/GigaBrowse` or where `--profile` says. One running copy per profile. Downloads go to `~/Downloads`.
- "Remove this browser" in settings trashes the app, optionally with profile and saved secrets.
