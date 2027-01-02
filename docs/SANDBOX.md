# The sandbox

Bytes from the web should be handled by processes that can only compute. Whoever takes one over holds one channel to the browser process, which checks every message against what that process may own.

The design is ahead of the browser, and no outside party has reviewed it.

## In use today

| Part | State |
|---|---|
| Pictures (also inside SVG and web fonts) | confined processes, every page |
| Video and audio files | taken apart in a confined process per file; system decoders are called from the browser process |
| VP8, and AV1 without a hardware decoder | confined process per video |
| PDF files | confined process per file |
| Pages | a renderer per site on macOS, Linux and Android; `BROWSER_PROCESSES=0` turns it off. Where a renderer cannot start, pages stay in the browser process. Windows: off, not tried |
| Frames of other sites | a renderer per site on macOS, Linux and Android when a renderer can start; `BROWSER_FRAMES=0` keeps them in the page's process (not reviewed) |
| Connections (HTTP, TLS, WebSockets, WebTransport, DNS, decompression) | network process on macOS and Linux, `BROWSER_NETWORK_PROCESS=0` turns it off. Linux without namespaces and Landlock, Windows: browser process. Android: network process, without a limit on files where the kernel has no Landlock |
| "Connect a Phone" (TLS, packets, codes in messages) | confined process without network on macOS and Linux; where Linux cannot confine it, the feature stays off |
| Proxy scripts | confined process with the interpreter only |
| Native messaging programs | **not confined**; they are your own apps, started after a yes |
| Web fonts, SVG, picture headers | where the page is |
| Calls | packets of strangers are read in the renderer (macOS); system codecs run from the browser process |

A missing child program is reported on stderr and the browser does the work itself.

So on macOS and Linux a hole in the script engine, layout or file readers ends in a process without rights that holds one site. A hole in HTTP, TLS or QUIC ends in the network process. A hole in what the browser reads from either, or from a cookie or header, ends in the browser process with your rights.

## Child processes

| Kind | May | One per |
|---|---|---|
| decoder | read messages, write pixels into given memory | top-level address; ends after 256 pictures, 5 s idle or a damaged file |
| renderer | the same, threads | site |
| renderer that compiles | the same, make memory it wrote executable | sites allowed to compile; the only program signed for it |
| media, PDF | as decoder (PDF with threads) | open file |
| video decoder | as decoder, no processor limit | playing video, 64 at most |
| gpu | threads, graphics driver, system shader compiler | page using WebGL; three lost contexts and the page gets no more |
| webgpu | on macOS as gpu; on Linux fewer calls than gpu, see below | page using WebGPU; three lost devices and the page gets no more |
| phone, proxy script | as decoder (script with threads) | browser; cookie jar |
| network | internet sockets, names, root certificates, no directory | cookie jar (usual, private, each space with own sign-ins) |

A child starts without environment, arguments or open files beside its channel. It enters the sandbox, reports the layers that hold, and is refused if one is missing. Nothing from the web is sent before that. Code: `include/sandbox.h`, `src/sandbox/`.

## Messages (`include/ipc.h`)

- Each message is a struct described by a table: type, limits, and which side may send it. A frame must be used to its last byte.
- Text is UTF-8 without NUL; no pointers, nesting or lists.
- A frame is at most 1 MB, 8 MB may wait, 20,000 messages a second. One bad byte ends the child.
- Large data goes through shared memory that the browser makes; it is copied once and only the copy is checked.
- Handles from a child are never accepted.

## Renderers (`src/engine/far*.c`)

The browser process keeps windows, tabs, history, network caches, cookies, stored data, databases, permissions, passwords, downloads and clipboard. A renderer has documents, scripts, workers, layout and painting.

- The browser picks the process from the address of the answer. Tabs of one site share it. No header or policy a site sends brings its documents into the browser process (`tests/suite/processes.c`). Internal pages and frames around PDF and video files are drawn in the browser process. Typed `data:` and `file:` addresses have renderers too: those of `data:` share one, which owns no cookies or storage.
- A window opened by script stays in its opener's process while one holds the other, also across sites. Where frames of other sites are separate, it moves to the process of each site it visits; messages, `close` and `location` go through the browser (`far_ties.c`).
- "The user just did something" is noted by the browser, never told by the renderer.
- Painting goes through shared memory; the browser checks a copy of the description (`far_scene.c`, `tests/engine/scene_test.c`).
- Files chosen by the user reach a page as bytes, not paths.
- Cameras, microphones and screens are opened by the browser after a yes. Call sockets too; a page can send only STUN to an address until it has answered.
- Developer tools talk to the browser process; answers and events of a renderer count only for its own tab.
- A renderer that ends or breaks a rule takes down the tabs of its site only, which offer Reload.

## Frames in processes of their own

The browser compares the site of the answer with the renderer's sites and sends another site's document to its own process; no renderer has a say. Each process gets only its frame's pixels, input and typed text. `postMessage` origins are checked by the browser. No two sites share a process. A tab gets 64 frame processes at most, a `Browser` 200; a frame beyond that shows an error. A window finds its opener's frames only when its process already has a frame in that tab, and the `parent` of such a frame is not `===` its `opener`.

Cost on macOS, medians of 5: 30 frames of 30 sites take 493 MB and 135 ms, against 148 MB and 46 ms in one process.

Frames stay with the page when they are same site, `about:blank`, `srcdoc`, or `data:` or `blob:` addresses that the page made, while developer tools are attached, on Windows, when a renderer cannot start, or with `BROWSER_PROCESSES=0` or `BROWSER_FRAMES=0`. A frame of another site that sends itself to a `data:` address shows nothing.

## Network process

The browser decides what is asked (CORS, redirects, cookies, cache, extension rules, local network); the network process only sends it and returns bytes. It has no directory, gets no descriptors and names no site, cookie or file.

- What it says is checked (unknown request numbers, bad heads, wrong lengths end it).
- A taken-over network process can read and change what passes through it, TLS keys included. It cannot read other cookies, history or files.
- If it ends it is restarted (after a wait when it ends often). `GET`, `HEAD`, `OPTIONS` without an answer are sent again; other requests fail; WebSockets close with 1006 and WebTransport sessions fail.
- If the app's files are replaced while it runs, later children still start from the old version: on Linux from the open file, on macOS from a copy in the temporary folder, up to 33 MB, which a crash leaves behind.
- On Linux, changed name settings (`resolv.conf`, `hosts`) start a new process. Local names (`.local`, `.lan`) are looked up in the browser process.

## The broker (`src/sandbox/broker.c`)

A renderer has no message for files, processes, sockets, the screen, clipboard contents or other renderers. Requests are checked against the site the browser gave it.

| It asks | Allowed when | Else |
|---|---|---|
| fetch | origin of its site, headers a page may set; never documents | ended |
| cookies, storage | its own site; HttpOnly cookies stay in the browser | ended |
| navigate | http, https, mailto, about:blank, blob of its site, judged after parsing | refused |
| download, clipboard write | recent click or key; plain file name | refused |
| post a message | as an origin of its site | ended |
| show a picture | change lies inside it | ended |

Cross-origin answers without CORS are passed only as pictures, sound, fonts, scripts and sheets. PDF, archive, office, table, markup and JSON answers stop in the broker. Other private plain text of another site could get in.

## Per system

**macOS.** A deny-by-default profile (`sandbox_mac.c`) applied by the child, with system calls, Mach traps and kernel routines listed; about forty operations are denied by name (`tests/sandbox/test_profile.c`). Children have the hardened runtime and library validation. `libsandbox` has no public header for this, may change, and the App Store would not take it.

**Linux.** Namespaces (user, pid, network, mount, ipc, uts, cgroup), empty read-only root, no capabilities, `no_new_privs`, Landlock and seccomp (20 calls for a decoder). Where mounts are not allowed (Ubuntu without the AppArmor profile), Landlock and seccomp hold alone. A kernel with neither is refused. The GPU process may make no executable memory, so Mesa is told (`gl_linux.c`) to draw in software with softpipe and, on x86, to write no SSE code of its own. Neither needs a call beyond the list.

The `.deb` installs `/etc/apparmor.d/gigabrowse` and its `postinst` (`tools/postinst.c`) loads it; the tar and AppDir carry the same profile, loaded at the next start of the system or by `sudo apparmor_parser -r /etc/apparmor.d/gigabrowse`. It is there to allow user namespaces and is not a second wall.

The main program has `sys_admin`, which it needs to set up its children's sandbox. It may read and write in the home folder, `/tmp`, `/media` and `/mnt`, and use D-Bus, sound, cameras, security keys, dictionaries and CUPS. It may not write shell start files, autostart and user service folders, desktop entries, `~/bin`, `~/.local/bin`, `~/.ssh` or `~/.gnupg`, nor read private SSH keys under their usual names, GnuPG's folder or shell histories. From the home folder it runs only programs in `~/bin` and `~/.local/bin`, under the browser's profile unless they have one of their own; a native messaging host elsewhere needs a line in `/etc/apparmor.d/local/gigabrowse`. `xdg-open`, `xdg-mime` and `xdg-settings` run unconfined, and D-Bus is not narrowed, so a program that has taken over the browser can still get out. `~/.local` and `~/.local/share` can be moved aside, as a new account may still have to make them.

The children may make user namespaces and the mounts of their empty root, and have the capabilities `sys_admin` and `setpcap`: what narrows a child is the program's own sandbox.

Tried under enforcement on Ubuntu 26.04 arm64, without a window: every kind of child starts with namespaces and an empty file system, also after its program was replaced; pages load over HTTP with WebGL, several at once, and print to and show a PDF. With a window on X11, installed from the `.deb`, downloads, uploads, the clipboard, notifications and saving a PDF work. Sound, cameras, security keys, printing on paper, dictionaries, a real GPU and `xdg-open` were not tried.

The WebGPU process on Linux loads Vulkan and makes the device before the sandbox closes; drivers that draw on the processor are refused, as they make code. Beside the calls of a child with threads it has three of its own: `ioctl`; `setpriority`, which is answered with an error (a thread of the driver lowers its own priority when it first runs, which can be after the sandbox closed); and `openat`, which is answered with "no such file" without opening anything (the shader compiler of Intel's driver asks for `/proc/stat` and processor facts under `/sys`). It then compiles a program and gives the chip work inside the sandbox; a driver that needs another call ends the process there, and the page is told that there is no adapter. The driver's own threads, started before (one on Intel), are held by the call list and the empty file system, not by Landlock. Tried with Mesa's Intel driver only. The shaders reach this process as SPIR-V that its renderer wrote, and nothing checks them: a renderer that has been taken over can have the driver's compiler read any bytes, in a process where `ioctl` is not filtered. The child checks the numbers that come beside a program, not the program, so a fault in the compiler is a way into this process and from there to the kernel driver. The `.deb` profile lets it read `/usr/share/vulkan` and `/etc/vulkan`; not tried under enforcement.

**Windows.** App container, asked for as a less privileged one (the child checks only that it is in a container), restricted token, untrusted integrity (not for the network process), job object and process mitigation policies. Windows starts processes only in registered containers, so each child running at once has a profile `GigaBrowse.<kind>.<n>` of its own, registered on first use and kept. **Only checked under Wine, which has no app containers and cannot show that anything holds or that children start on a real PC.**

**Android.** Pictures, media, PDF readers, page renderers and frames of other sites run in children held by the system call list, no new privileges and limits, under the app's user ID. The package holds `libbrowser_child.so`, `libbrowser_child-jit.so` and `libbrowser_child-net.so` beside the browser library. No namespaces. Landlock is tried for the network process, with the system certificates and `/dev/socket/dnsproxyd`; names are looked up through that socket. Without Landlock, as on the Android 14 emulator, the network process starts all the same, held as the others are: it may open what the app may, which is no more than network code in the browser process has. Where a renderer cannot start, pages and frames stay in the browser process. Tried only in a container on Android 14, without SELinux. Not tried on a phone.

## What is left open

The sandbox has had no attacks, long fuzzing or bug bounty against it. Also:

- With `BROWSER_FRAMES=0`, and on Windows, a renderer can, after a click in its page, open a window, lead it to any site and read the result with your cookies.
- Frames of other sites in their own processes: no service worker answers for the frame's document; nothing can be dragged between a frame and what is around it, and touch does not reach into frames; frames print as pictures; `CryptoKey`, `ImageBitmap` and streams do not cross processes.
- Kernel attacks through allowed calls (macOS exempts about twenty from filters).
- A child can use processor time and memory up to its limit (3 GB decoder, 8 GB renderer) and signal by timing.
- The network process can reach any address, the local network included.
- The graphics process knows the user name and talks to the kernel driver and system compiler.
- `ioctl` is not narrowed by number in the graphics processes on Linux: they reach all that the kernel driver offers to a program without rights.
- `file:` pages share one site.
- No separate processes for sound, video codecs or printing.

## Test it

    make sandbox-probe && build/release/sandbox-probe     # tries to get out from inside each kind of child
    make test-sandbox
    make suite                                            # far pages on macOS and Linux
    BROWSER_PROCESSES=0 make suite                        # pages in the browser process

Also `tests/sandbox/test_pages.c`, `test_frames.c`, `test_network.c`, `test_far_media.c`, and `tests/net/apart_test.c`. Recorded probe results:

| System | Tries | Work unconfined | Open in a child |
|---|---|---|---|
| macOS 26.7 arm64 | 76 | 72 | 0 |
| Arch Linux x86_64 | 76 | 67 | 0 (also with Landlock alone) |
| Ubuntu 26.04 arm64, VM | 76 | 67 | 0 (also without mounts) |
| Android 14 arm64, container | 76 | 62 | 0; network process: 1 (a user name) |
| Windows under Wine | 41 | 40 | 37 before the emulator crashed; proves nothing |

`build/release/tests/sandbox/test_decoder --measure` times decoder starts and pictures.

## Rules for changes

- A child that needs something new gets a message for it, not a hole. A new system call needs a reason and a probe.
- What a library reads at first use (time zones, locale) is read before the sandbox closes (`SbWork.before`, `renderer_before()`).
