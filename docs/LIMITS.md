# Limits

What is missing or weak. Sandbox gaps: [SANDBOX.md](SANDBOX.md). Other systems: [PLATFORMS.md](PLATFORMS.md).

## Security

- Not reviewed by an outside party. Use a scratch profile, not for banking or mail.
- On macOS, Linux and Android, frames of other sites have processes of their own (`BROWSER_FRAMES=0` joins them to their page's); no outside review.
- `BROWSER_PROCESSES=0` turns page processes off, `BROWSER_NETWORK_PROCESS=0` the network process.
- On x86_64 only Linux and Android compile, JavaScript and WebAssembly. The x86_64 WebAssembly compiler is a simple one: every value stays in memory and vector instructions call C, so it is far from the arm64 one, and it has not been run on an x86_64 Android. There a tail call into another module takes stack, as a call does. Without FMA, a function that takes `%` of doubles stays interpreted.
- The script compiler needs executable memory. `JS_JIT=0` turns it off, `JS_WASM=0` for WebAssembly; `make JIT=0` never maps such memory. On Linux and Android each compiled function takes whole pages, so the 64 MB for scripts holds at most 16384 of them (4096 with 16 KB pages); the rest stay interpreted.
- A space lock that shares sign-ins with an unlocked space only hides. The lock does not protect against a program acting as this one. Downloads, bookmarks, favorites and earlier history stay visible.
- A locked space pauses its videos. Sound without a picture goes on, and so does a tab that uses a camera or microphone.
- After a yes to `document.requestStorageAccess()`, shared and service workers, and the WebSockets they open, still go without the cookies. A file that a frame saves is asked for without them too, even when the frame may ask.
- Typed `data:` and `file:` pages are drawn in the browser process, as are all pages on Windows: a crash in one closes the browser.
- "Connect a Phone" with the KDE Connect app can be attacked by somebody in the same network while pairing. Pair only where you trust everybody. It was never tried with real phones.
- The question before a page reaches your local network does not cover opening such an address in a tab (a link, a form, a redirect), nor the addresses a call is given: connection checks go to them without asking.
- The lists of dangerous sites are not signed by their makers: without a list server of your own they are trusted as they come over HTTPS. A list that is too short, more than a tenth nonsense, or under a third or over three times the size of a recent one is not taken.
- The lists of dangerous sites are off until asked for. Of archives only ZIP, tar, RAR and 7z are looked into.

## Platform features

- Windows: on a real PC images do not load. Video, sound and the small window are not tried on a real PC; under Wine only MP3 decoding and the window itself, without a display, were checked. Which of H.264, HEVC, VP9, AAC, Opus and FLAC play depends on the decoders of the PC. Calls, recording and media keys are absent.
- Linux: H.264 and VP9 need a VA-API driver that decodes them, and there is no other H.264 decoder: without one, H.264 video, the other side's pictures in a call and recorded video do not play. Interlaced H.264 is shown with its two fields woven into each other, not deinterlaced; a field without its partner is not shown. VP9 is decoded in profile 0 and, where the driver has it, in profile 2 at 10 bits (4:2:0), of which the top 8 are shown; 12 bits and 4:4:4 are not, and a `vp09.` codec string that names what is not decoded is answered no, as every VP9 string is where the driver has no VP9. HEVC needs a VA-API driver with Main and Main 10; other profiles (4:2:2, 4:4:4, 12 bits, Main Intra) are not decoded. HDR (PQ and HLG, HEVC and VP9) is tone mapped on the processor, which costs time at large sizes; only where the file's container says that it is HDR, not from the stream alone, and for an ordinary screen: there is no HDR output. Media keys need a session bus. AAC, MP3, Opus and FLAC need the matching system library. Calls and recording need libx264 and libopus when pictures or sound are sent. Where a renderer cannot be confined, pages stay in the browser process.
- Android: video, sound, camera, microphone, location, notifications, TalkBack, picture-in-picture, media keys, including lock-screen seek, calls and recording are built, untested on a phone. Pages of each site and frames of other sites run in a renderer unless `BROWSER_PROCESSES=0` or `BROWSER_FRAMES=0`. Where a renderer cannot start, frames stay with the page. Without Landlock the network process has no limit on the files of the app.
- Absent: protected video (DRM), translation, periodic background sync.
- Payment Request has no payment handler: `canMakePayment()` says no and `show()` rejects. There are no `PaymentResponse` or update events.
- Background Sync is one-off, and forgotten when the browser ends. It runs only while a page of the site is open. A lost network is not noticed in advance: a sync that fails is tried again after 30 seconds and after 5 minutes. The DevTools offline switch holds syncs back.
- Push messages are off: no server is set.
- A document's synchronous XMLHttpRequest that a service worker has not answered in a minute fails. A push message too long for a line of the push service is fetched from it as a file, up to 64 KB; tried with our own test service only.
- WebTransport: one HTTP/3 connection for each session. Not there: `serverCertificateHashes` (it throws `NotSupportedError`), statistics, keying material, send groups and send order, application protocols, request and response headers, transferring streams. A create call waits for the server to allow a stream. Developer tools do not show sessions. Tested only against our own test server, not against other servers.
- WebSockets and plain http stay on TCP. Behind a proxy there is no HTTP/3, no WebTransport and no calls. With a proxy script there are no calls, and HTTP/3 only to what it answers `DIRECT`. Digest, NTLM and Kerberos logins to proxies do not work.
- Encrypted DNS has no exceptions: private company or VPN names and hotel sign-in pages fail while it is on.
- WebGL: macOS, and on Linux and Android when the system has EGL and OpenGL ES 3; no ETC or ASTC textures. On Linux and Android, float targets, float blending and filtering, anisotropy and compressed textures are offered when the driver lists them. Without those libraries a canvas has no WebGL context. On Linux and Android: where the driver cannot mask each target by itself (neither OpenGL ES 3.2 nor `GL_EXT_draw_buffers_indexed`), draws into several targets use the colour mask of the first one; shaders go to the system's driver as the page wrote them, so indexes are kept in bounds by the driver (a context with robust access is asked for), not by GigaBrowse as on macOS. Without a graphics device Mesa draws in software with its interpreter, softpipe: llvmpipe makes machine code while it runs, which the sandbox does not allow. That is much slower, and there is no antialiasing, which the context attributes say. Where Mesa has no softpipe, there is no context. Android has not been run. WebGPU is off until it is turned on in Settings (`BROWSER_WEBGPU=1` or `0` overrides); a site that is already open may need a restart of the browser to get it. It runs on macOS (Metal) and on Linux and Android (Vulkan 1.3), without video textures, ASTC or subgroups. On Linux and Android also without ETC2, `shader-f16` and `bgra8unorm-storage`, and storage bindings end at 128 MB; a device that lacks anything WebGPU needs, or that draws on the processor, gives no adapter. Tried on Intel Iris Xe (Mesa); AMD, NVIDIA and phone drivers are untried, and Android has not been run.
- WebGL and WebGPU: 2^27 vertices or invocations in one draw or dispatch, 2^29 in one command buffer; more loses the context, and an indirect draw or dispatch over it does nothing. What each pixel or invocation costs is not counted. A WebGPU submission over 2 seconds loses the device; a single pass cannot be stopped, only given up: the chip ends it when the system's watchdog does. On Linux and Android, WebGL that the chip has not finished 2 seconds (14 where Mesa draws in software) after asking (asked after every 16 draws, clears or copies, before anything is read and at the end of a batch) loses the context; a draw that runs cannot be stopped. On macOS WebGL has no time limit.
- Without a compiler (Windows) WebAssembly and scripts are interpreted and much slower.
- A WebAssembly module with a 64-bit memory or with more than one memory is interpreted as a whole. A 64-bit memory holds at most 4 GB, 100 memories at most. No 64-bit tables, no WasmGC.
- Linux builds: with `x264.h` installed at build time, the build takes on the licence of x264 (GPL, version 2 or later); with `fdk-aac/aacenc_lib.h`, that of the FDK AAC library, which is not compatible with the GPL, so do not pass on a build made with both. Loaded at run time when present: libx264, libfdk-aac, libopus, libmpg123, libFLAC, libva, libva-drm; the others are listed in [NOTICE](../NOTICE).
- Calls use H.264, Opus and G.711 only. No simulcast. Shared screens have no sound. On Linux, pictures are coded when the build had `x264.h` and libx264 is there, sound when libopus is there. On Android, MediaCodec has to offer those encoders. Without them a call can still pass messages, and recording is refused; where nothing can be coded, pages have no `MediaRecorder`. On a system with no media at all they have no `RTCPeerConnection` either, so no data channels.
- Web Audio: 48 kHz. `setSinkId` and more than two channels (up to 8) work where devices that play are listed: macOS, and Linux with PulseAudio; elsewhere there are two channels and the system's choice. As for other devices, their names and ids are told only once the microphone is allowed. A device that cannot be opened is silent, without an error. Tried with made-up devices only. Media elements have no `setSinkId`.
- `hyphens: auto` covers 18 languages, not among them Swedish, Czech, Hungarian, Russian or Turkish.
- Pointer Lock: on Linux, X11 grabs the pointer and hides it with XFixes when that library is there; Wayland needs the compositor to offer pointer constraints and relative pointer, else the page is refused. Escape releases. Controllers: macOS only, no rumble, tried only with made-up input.

## Interface

- A split view holds four pages. Undo covers the last step with chosen tabs.
- Folders are for pinned tabs; folders of other browsers are not imported. A window holds up to 10,000.
- PDF: no scripts or signing, no saving of filled fields in files with a password; printed pages are pictures.
- A download from a POST form cannot resume. Downloads have no queue or speed limit.
- Passwords: no HOTP or Steam codes; only Basic for HTTP download logins; sign-ins sent by script without a form submit are not offered to be saved. Other browsers' password stores are not read.
- Cards and addresses are not filled into frames of other sites, except cards after a question.
- Passkeys stay on this computer; security keys work over USB only.
- Sign-ins are imported on macOS only, and not from every browser; `localStorage` does not come along.
- VoiceOver was tested by script, not by ear; no MathML, spelling marks or text in images.
- DevTools: finding in the document, copying a node and the bodies saved into a HAR file still drop what a slow page answers late.
- Quick windows have only been tried in hidden test runs.
- The date field shows and edits dates in a fixed width, and "Choose File" stays English, so pages cannot measure your language.
- Translations are machine made. The window is mirrored for right-to-left languages.
- Not notarized, no public update or crash server.
