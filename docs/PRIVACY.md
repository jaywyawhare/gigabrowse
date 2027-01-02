# Privacy

What sites, servers and the network learn from this browser. It does not make anybody anonymous.

## Looking like the common browser

We offer the TLS ClientHello that the common desktop browser named in our user agent string offers (JA4 `t13d1517h2_8daaf6152771_cb7bf5808d99`). Extension order, GREASE values and keys are new for each connection, as there.

- HTTP/2 settings, priorities, header names and order, and the first QUIC packets follow the same browser.
- The user agent is that browser on the same kind of system, with a fixed system version. It does not name this browser.

A server that looks closely can still tell us apart:

- `Accept` leaves out image formats we cannot decode.
- `Sec-GPC: 1` is sent unless turned off; the browser we name does not send it.
- Our `trust_anchors` list is empty.
- Over HTTP/3, `Accept` and `Sec-GPC` differ as above, and no address tokens are returned.
- A server that breaks off a large ClientHello is asked again without the post-quantum key, which is still named.

Six of the fifteen ciphers are old, because the browser we name offers them. Four of those six do not protect a recording if the server key leaks later. RC4, 3DES, finite field Diffie-Hellman, TLS 1.0 and 1.1 are not offered.

## Filter lists

The larger lists are fetched only after you turn on "Fetch filter lists and keep them up to date" in the settings, or press the button there. Only the lists that are on are asked for, each from its own address (easylist.to, ublockorigin.github.io, filters.adtidy.org, easylist-downloads.adblockplus.org), at most once a day by itself; "Update Now" asks at once. A request has no cookies, no referrer and a user agent that says only `Mozilla/5.0`, and asks for the list only if it has changed (`If-None-Match`, `If-Modified-Since`). If you turned on Global Privacy Control, it is sent too. A download that fails, is over 32 MB, does not read like a filter list, or is less than a third or more than four times (and 1 MB) the size of a recent one is dropped, and the old list stays.

## Translating pages

Nothing is sent anywhere until you choose "Translate Page". Then the text goes to one service, and the browser says which one first. You are asked once for each service, and every time in a private window. Settings takes the agreement back.

- The service is **MyMemory** (`api.mymemory.translated.net`, a company in Italy) unless you name a LibreTranslate compatible server of your own in Settings. We run no server.
- MyMemory says in its [terms](https://mymemory.translated.net/terms-and-conditions) that it stores every piece of text for a long time, counts it as public unless marked private (the request we use marks nothing), may license it to partners, and may record IP addresses and times. Do not translate anything confidential.
- Sent: the visible text on the screen, in pieces of at most 500 bytes, and text you scroll to or that appears there, until you choose "Show Original" or leave the page. Also the page's language and yours. The page's address and title are not sent.
- Not sent: what is in form fields, including passwords and rich text editors (`contenteditable`, `role=textbox`), lists of choices, code, text that is not displayed (`display: none`, `visibility: hidden`; text made see-through or clipped away still counts as displayed), text marked `translate="no"`, single addresses, and anything in frames, also of the same site.
- The browser cannot know that text a page shows is secret or yours. A mail, a bank statement, or a field that a page draws itself is text like any other.
- A request has no cookies and no referrer, is not cached, follows no redirect, and goes through the proxy of the tab. A server of your own needs https, except on this computer.

## Short links

Only the server of a short link (`t.co`, `bit.ly` and the others in `url_is_short`, `src/net/signals.c`) knows where it leads, so it is still visited. While trackers are blocked, a tab that opens one sends it no cookies and no referrer, and keeps no cookie it answers with. It still sees your IP address and which link. Short links loaded as parts of a page, and shorteners that are not in the list, are asked as any site.

## Names

- A site's name is hidden in the handshake only if its DNS publishes Encrypted Client Hello keys (RFC 9849). Few sites do. Without keys a random stand-in is sent, so real ones do not stand out.
  - With encrypted DNS the keys are there for the first connection, unless their answer fails or comes more than 2 seconds after the addresses. A later lookup that gets no answer about them keeps the known ones.
  - With the system's name server the lookup shows the name, and the first connection may show it too. On Windows the system is never asked for HTTPS records, so without encrypted DNS there are no keys, aliases or other ports from them, and site names stay readable.
  - A server with other keys sends new ones. A server that does not take part at all is refused, unless its certificate also covers the public name that the keys give: then it has turned the feature off, and the name is sent readable for up to an hour, as the standard says.
- Still readable with keys: the server's address, the public name, times and amounts. A server limited to TLS 1.2 is one that does not take part.
- HTTPS records are followed as RFC 9460 says: for another port than 443 the one at `_port._https.name` is asked for, an alias leads on (eight at most), and a record with keys or HTTP/3 that names another endpoint leads the connection there. The certificate is still checked for the site's name. A named endpoint with neither keys nor HTTP/3 is ignored.
- Where the named endpoint has no address, only a local name, or does not come to a working connection (within 8 seconds), the site's own addresses are used on the same port, for five minutes. Keys from the record are offered there too: a site that cannot use them does not open, as above. Where the endpoint's address is only late (encrypted DNS: 2 seconds after the site's), keys known before are kept instead.
- A readable name still shows:
  - behind a proxy (it is told the name) and in calls;
  - where the DNS publishes no keys, or the record with them asks for a port that browsers block;
  - with the system's name server, when the record comes after the addresses: the first connection then goes to the site's own addresses without keys;
  - to the encrypted name server: its own name;
  - in lookups at the system's name server, which now include the endpoint's name and `_port._https` names.
- **Encrypted DNS** is off until you choose a server: Quad9, Cloudflare, Google or your own. That server then learns your sites and IP address.
  - Questions carry only the name, padded to 128 bytes.
  - If the server does not answer, sites do not open. The browser does not fall back to the system.
  - Answers are kept in memory, per site in the address bar, one hour at most.
  - Local names (ending in `.local`, `.lan`, `.internal`, `.home.arpa` or `.localdomain`, or without a dot, like `printer`) and the chosen server's own name still go to the system.
  - STUN and TURN servers that a page names are left out while it is on.

## Coming back

- TLS tickets and open connections are kept per site in the address bar, in memory, one hour at most. Clearing cookies drops them.
- Keys for Encrypted Client Hello follow the same rules.
- Over HTTP/3, `GET` and `HEAD` without a body may go ahead of the handshake to a recently visited server. They can be replayed; a server may answer 425.
- `NEW_TOKEN` tokens are thrown away. `Alt-Svc` knowledge stays in memory, per site.
- A connection that moves to a new address takes a new ID; the server still knows it is you.

## Proxies

A proxy set in the system (HTTP or SOCKS 5; a script may also name an HTTPS proxy) is used for everything. Settings > Proxy or `--proxy-server` changes it.

- Nothing goes past it. If it fails, sites do not open. That covers pages, WebSockets, downloads, extensions, feeds, lists, updates and encrypted DNS.
- A certificate that a server left out is fetched through the proxy of that server's connection, without asking a script again. For a server that is reached directly, the settings decide by the host of the certificate, and a script is asked about it. Encrypted DNS takes the ways a script names for its server, in their order.
- The proxy looks up site names; only its own name is asked of the system.
- A WebTransport session sends no cookies and no credentials, and keeps none that the server sets.
- HTTP/3, WebTransport and calls do not work behind a proxy. With a script, HTTP/3 is used only for what it answers `DIRECT`.
- `localhost`, `127.0.0.0/8` and `[::1]` are reached without it, as are the exceptions set beside it.
- The proxy sees site names, amounts, times and all plain http. The connection to an HTTPS proxy is encrypted, and its certificate has to be good for its name, with no exceptions; to the other kinds it is not.
- A proxy login is kept in memory, can be saved with passwords, and is in no log.
- Behind a proxy, local network protection judges by name only.
- **A proxy that cannot be determined stops everything.** The page says so and offers to connect without one. Nothing goes direct by itself.
- **Proxy scripts (PAC)** are followed on macOS, Windows and KDE; other Linux desktops run them themselves. A script is fetched without proxy and cookies, every hour, and runs in a confined process without files or network (`src/sandbox/pac.c`), 2 seconds and 64 MB at most. It hears scheme, host and port, never the rest. The names it asks for go to the system's name server, unless encrypted DNS is on.
- **Linux:** environment variables count first, then KDE's settings, then the desktop portal, which hears scheme and host. No desktop or no portal means no proxy.
- **Windows:** automatic detection searches the network for a script for up to 10 seconds, again every 5 minutes. Finding none means no proxy.
- **HTTPS proxies** are used when a script says `HTTPS host:port`, or `--proxy-server` or the settings name `https://host:port`. One that cannot be reached is passed over for the script's next way; one with a bad certificate stops the request.
- **With a script, what it sends to a proxy goes only there**, and what it answers `DIRECT` goes direct. Calls are blocked while any script is set: their packets are UDP, to peers the script is never asked about, so they would pass by the proxy, whatever it answers. Calls over a relay through the proxy are not done. Where calls exist (macOS only), a page that tries gets `icecandidateerror` (701) for each of its servers, and a line in the console.
- Not supported: SOCKS 4 and other ways a script may name (the request then stops, also before a `DIRECT`), Digest, NTLM, Kerberos.

## Certificates

When a server leaves out an intermediate certificate, the browser fetches it from the address in the server's certificate (`src/net/issuer.c`). Its issuer sees your IP address (behind a proxy, the proxy's) and that somebody visits a site with that certificate. With a proxy script, the browser cannot check who signed a certificate whose issuer it lacks, so a site that presents one of its own making can have the script asked about a host and port that it names (rate limited).

## Phones in your network

"Connect a Phone" is off until you turn it on. While it is off, no socket is open for it.

- The browser speaks only in networks that you called your own, known by a hash of the router's addresses. Whoever knows those can imitate the network, and learns the name and id below.
- Everybody in that network can read the name you gave this computer and a random id.
- A phone is known by its whole certificate. Others are refused before TLS, except for three minutes while you look for a phone.
- Pairing with the KDE Connect app can be attacked from the same network. Two of our own browsers pair in a stronger way: [PAIRING.md](PAIRING.md).
- What a phone sends stays in memory: codes for two minutes, pages and texts for ten. Private windows take no part.

## "Find the Cause"

Nothing is sent before you press it. It reads the network interfaces, looks the name up again, and sends one `HEAD /` without cookies or referrer (over http as well if https fails, also in https-only mode). No other server is told.

## What scripts can read

Values are either the same for everybody, or drawn anew per site and run: SHA-256 of 32 random bytes kept only in memory, and the site name. Clearing history or site data draws the bytes again, and pages without typed input reload.

The switch "Block ads and trackers" (per site in the lock card, or for all in settings) turns off the lines marked *. It is on from the start. For files and empty windows the settings switch counts. Code: `src/engine/mask.c`, `src/web/mask.c`; test: `tests/engine/mask_test.c`.

| What is read | What a page gets | Why this way |
|---|---|---|
| Canvas (`getImageData`, `toDataURL`, `toBlob`, `convertToBlob`), when text, curves or an SVG picture went into it, also by way of other canvases, bitmaps and patterns * | the last bit of one color is made up in pixels on edges, new for each site and run | Reading twice gives the same. Flat areas stay exact, because pages tell by their color what was clicked |
| Canvas with straight shapes and photos only, or filled by `putImageData` | the exact pixels | There is nothing of the machine in it, and editors and games need it |
| Cores (`hardwareConcurrency`), also in workers * | 8, 10, 11, 12, 14, 15 or 16, new for each site and run | Usual for a Mac, and pages only use it to choose how many workers to start |
| Memory (`deviceMemory`) | 8 | Usual for a Mac. Drawing it did not change what the demo below made of us |
| Screen (`screen`, `device-width`) | the smallest of six common sizes on which the window fits, 24 bits of color | It says nothing that the window does not. Drawing it did not change what the demo made of us either, and would give pages another layout every day |
| Window (`outerWidth`, `screenX`, `screenX` of mouse events) | the page with a frame of 87 points above it, in the corner below the menu bar | Where the window is and how wide the sidebar is are nobody's business |
| Page (`innerWidth`, `devicePixelRatio`), so also its zoom and the text size of the settings | the truth; a window that nobody has resized has one of a few sizes, whatever the Dock leaves of the screen | Pages are laid out by it; see below |
| Fonts, by name, `local()` or fallback | those that come with macOS, never the ones you installed | Installed fonts are the best name of all. Web fonts are not touched |
| Clock (`performance.now`, times of events and requests) | steps of 0.1 ms | No fingerprint needs more than that, and games and tests of speed do |
| Shared memory (`SharedArrayBuffer`) | absent, unless the page sends the two headers that isolate it (then `crossOriginIsolated` is true, also in frames of the same origin and in those with `allow="cross-origin-isolated"`; pictures, scripts and frames of other origins then need their consent, or come without cookies; a frame of another origin without that `allow` can make such memory, but not share it with another thread) | Counting in it makes a clock a thousand times finer |
| User agent, `userAgentData` | the common browser on a Mac, with fixed versions of the system; the high entropy values are the same for all | See the first part: one of many |
| Languages, `Accept-Language`, `Intl` | `en-US`, `en` | It costs those who read other languages a click on many sites. We think it is right for now, and it needs a setting |
| Time zone | the truth | A wrong one breaks calendars, tickets and chats |
| Plugins, MIME types | the five names that the HTML standard gives to a built-in viewer for PDF files, and its two types | We show PDF files, and a browser that does and has no plugins would be the only one |
| Video formats (`canPlayType`, `isTypeSupported`, `mediaCapabilities`) | what macOS can play; VP9 and AV1 only where the chip decodes them | A page would show a black picture otherwise. AV1 tells the newer chips (M3 and later) from the older ones, and no more |
| Battery | full and plugged in | Some pages expect it |
| Connection | 4g, 10 Mbit/s, 50 ms | The same |
| Cameras, microphones | one of each, without a name, whatever there is; after your yes the real ones, under names that are new for each site, private window and run | A page has to know that it can ask |
| Place, notifications | nothing until you allow them, and then the place is rounded to about a kilometre unless you say "Exact" | The question at the address says who asks |
| Gamepads | after a button was pressed in the page that has the keyboard; all under one name, with the standard layout | The model tells users apart |
| Push messages | that the interface exists; subscribing fails, as in a browser whose push service is switched off, and nobody is contacted | Every push service learns the address of the user. It comes back when there is one of our own |
| Dark mode (`prefers-color-scheme`) | the truth | One bit, and a white page at night hurts |
| Less motion, more contrast (`prefers-reduced-motion`, `prefers-contrast`) | the truth, as set in macOS; "no preference" for all who left it alone | One bit each, and people who set them need them |
| Less transparency, inverted or forced colors | not wanted | Not passed on yet |
| Color range (`color-gamut`, `dynamic-range`) | sRGB, standard | Pictures are drawn in sRGB |
| Colors of the system, `accentcolor` | fixed ones | The accent color is a choice of yours |
| Free space (`storage.estimate`) | 1 GB for each site | The size of the disk is a detail of the machine |
| WebGL: maker and chip, limits, extensions, precision | the same for everybody: "WebKit WebGL", "Apple GPU" | Asking for a picture costs no permission |
| WebGL: pictures read back (`readPixels`, `toDataURL`) | small differences from `mask` in what is read from the canvas, 256 pixels and more | What a page draws into a texture of its own is read as it is, because pages calculate that way: a page that knows this can compare how chips round |
| Calls (`RTCPeerConnection`) | what is said of codecs and options is the same for all. Before your yes: no candidate, no packet, no question to a server. After it: a random name (`….local`) for the one address that leads to the page, new for each connection, and the public address if the page has a server that tells it | The address of a computer in its own network, and one behind a VPN, were read by this for years |
| Shared screens, recorded canvases | what you pick; a canvas has the pixels that are on the screen, encoded | A film is no good fingerprint: the encoder of macOS changes with the load |
| Web Audio | 48000 Hz, two channels, fixed latencies, whatever is connected; what is computed is the same to the last bit on every computer, as the engine has its own sine, logarithm and so on; no noise is needed | Tested by bits that are written down in `tests/audio/graph_test.c`. AAC and MP3 are decoded by macOS, so `decodeAudioData` may tell versions of macOS apart |
| WebGPU (off unless turned on in Settings or by `BROWSER_WEBGPU=1`): adapter, limits, features | the same on every Mac: "apple", "metal-3"; limits that all chips from the M1 on have. The same on every Linux and Android: no vendor, "vulkan", and one set of limits. No clock of the chip | Pictures of other canvases get their noise before they go to the chip; what a page computes itself is read as it is, as with WebGL |
| Speech, USB, Bluetooth, serial, HID, keyboard layout, list of fonts | absent | Not built. Whoever builds one adds a line here: the voices of the system stay out |

## What this does not do

- Tests against a commercial fingerprinting demo from one IP address showed that visits can still be linked, mainly by the address and the core count.
- Your IP address, time zone and habits are visible. Only a VPN or Tor changes the address.
- Window size is the truth.
- The canvas noise is one low bit; a page that ignores it can tell the macOS version and perhaps the processor.
- Timing and fonts show the chip and the macOS version.
- A page can find out that this is not the browser it names and that noise is added. Few users make that stand out.
- Cookies make a profile known after a restart. Session cookies are also written while "Restore Windows and Tabs" is on, and are reused only for a tab that comes back.
- A driven browser (`--headless`, `--drive`, `--remote-debugging-port`) reports `navigator.webdriver`.

## For maintainers

These belong together: `NET_UA_VERSION` and client hints in `include/net.h`, `src/net/offer.c`, header order in `src/net/fetch.c`, `src/net/quic_hello.c` with `tests/net/quic_test.c`, and the JA4 in `tests/net/hello_test.c`. When the named browser has a new version, compare on `https://tls.peet.ws/api/all` and `https://tls.browserleaks.com/json` and change all or none. `make openssl` builds the official source with two files of ours around two of theirs (`src/net/openssl`).

Proxy tests: `tests/net/proxy_test.c`, `tests/suite/proxy.c`, `tests/rtc/test_relay.c`, `tests/engine/call_test.c`.
