# Extensions

What extensions can do here. Packages: `.crx` (version 3, signature checked), `.zip` and unpacked folders. Manifest V3, and of V2 what content blockers need.

Released packages of uBlock Origin, uBlock Origin Lite, Dark Reader and Vimium were tried; Bitwarden and 1Password start and open their windows, but what they do in fields was not checked.

`about:extensions` adds one from a file or folder, says in plain words what it may do before it is added, switches it off, limits it to sites, opens its
options and removes it with all it kept. Opening a downloaded `.crx` from the list of downloads asks the same question. Nothing is installed without
that answer.

## What an extension cannot do

- Reach files outside its package. Names with `..`, absolute names, links and drives are refused, in archives and in folders.
- Update itself, or have the browser ask a store. A newer file is added by hand and takes the place of the old one.
- See or change a page without permission for its address, on a site where the user switched it off, or on `about:` pages.
- Know of private windows: no extension runs there, and none hears that they exist.
- Run in a space with sign-ins of its own, or hear of its tabs: extensions, content blockers too, belong to the sign-ins of the first space. Our own
  blocking works in all of them. The tabs of a locked space are in no list that an extension gets.
- Weaken our own protection quietly: `Sec-GPC` and `DNT` stay, and a request that it sends elsewhere is refused if our lists block that address.
- Start a program, but for one that names the extension in a manifest for native messaging, and that the user has allowed for this extension.
- Turn up in web pages. A page that asks for `chrome-extension://` and an identifier gets nothing. Files that a page may use (web_accessible_resources)
  have a host name that is random for each site and each start. What a content script changes in the page can be seen, as in any browser.

## How it works

Content scripts run in a world of their own over the page's document (`src/web/world.c`). Workers run on their own thread and end after 30 s with nothing
to do; the browser keeps the names of the events they wanted and starts them again for those. Scripts and browser exchange text messages only
(`ExtWire` in `src/shell/ext.h`), so that the two sides can become processes. Rule files of declarativeNetRequest are compiled once into a block that is
read back at the next start.

What an extension keeps, also in localStorage and databases, stays when history and site data are cleared, and goes with the extension. A document in which
an extension works is loaded anew by Back and Forward; all others come back as they were left.

## Apps on the computer (native messaging)

`runtime.connectNative` and `runtime.sendNativeMessage` work on macOS and Linux. The program is found through its manifest `NAME.json`,
looked for in this order, and only when an extension with the permission asks for that name:

1. ours: `~/Library/Application Support/GigaBrowse/NativeMessagingHosts` and `/Library/Application Support/GigaBrowse/NativeMessagingHosts`; on Linux
   `~/.local/share/gigabrowse/native-messaging-hosts` and `/etc/gigabrowse/native-messaging-hosts`
2. those of other browsers for all users, then those in the home folder

Others' folders are read because the apps write their manifest there and nowhere else: without that no password manager would be found. A manifest
gives an extension nothing by itself. It says which extensions the app wants, and the user is asked in any case.

A program starts only when all of this holds: the extension has the permission; the manifest names its identifier in `allowed_origins`, without
patterns; the path is absolute; manifest, program and all folders above them belong to the user or the system, and nobody but them and administrators
can write there; and the user has said yes to this extension and this program. The answer is kept with the extension. It is asked for again when the
program is another one, or when a package without a signature takes the place of the extension. Closing the question is a no until the next start.

The program runs outside the sandbox with all rights of the user, in its own folder, with a small part of our environment, no open files of ours, and
without what macOS allows this browser (camera, microphone). What it writes to stderr is dropped, and no message is logged. Limits: 1 MB for a message
from it, 16 MB waiting for it, 5000 messages or 64 MB in ten seconds, 12 connections for an extension, 24 programs in all, five minutes for the answer
to `sendNativeMessage`. When a port closes, the program has two seconds to end, is told to, and is ended a second later. A worker with an open port
stays awake. Private windows have no extensions, so nothing of this.

Apps may refuse this browser: 1Password checks the signature of the browser that starts its program, and ours is not among those it knows. KeePassXC
writes its manifest for the browsers chosen in its settings. Bitwarden writes it when its integration with browsers is turned on.
None of these apps has been tried with this browser.

## The chrome object

| | |
|---|---|
| action, browserAction, pageAction | works: icon, title, badge, popup, onClicked, per tab |
| alarms | works; alarms do not outlive the browser |
| bookmarks | partly: getTree, getChildren, getRecent, search, create; no get, update, move, remove, events |
| commands | works; keys are those of the manifest for the system (on Linux and Windows Ctrl is Control, and Command, MacCtrl and Ctrl+Alt are not taken), the user cannot change them yet |
| contextMenus | works; items below another are shown indented in the same menu |
| cookies | partly: get, getAll, set, remove; no onChanged |
| declarativeNetRequest | works: rule files, dynamic and session rules, all actions; conditions on headers of the answer are skipped with a note, getMatchedRules is empty, no testMatchOutcome |
| dom | works |
| downloads | partly: download only |
| extension | works for V2: getBackgroundPage, getViews, getURL |
| fontSettings | partly: getFontList |
| history | partly: search, addUrl, deleteUrl; no getVisits, events |
| i18n | works |
| idle | partly: queryState; no onStateChanged |
| management | partly: getSelf |
| notifications | partly: shown as a message in the window, not by the system |
| offscreen | works |
| permissions | works: a page of ours asks the user |
| privacy | partly: can be read, an extension cannot set anything |
| runtime | works: messages, ports, getContexts, onInstalled, onStartup; no messages between extensions or from web pages. connectNative and sendNativeMessage: see above |
| scripting | works |
| search | works: query |
| sessions | partly: getRecentlyClosed, restore |
| storage | works: local, session, sync (kept on this Mac), managed (empty) |
| tabs, windows | works: but no groups, and tabs do not move between windows |
| topSites | works |
| webNavigation | works; no onCreatedNavigationTarget, onTabReplaced |
| webRequest | works, blocking for V2 only; no requestBody, no onAuthRequired; it does not wake a sleeping worker |
| debugger, desktopCapture, devtools, identity, omnibox, pageCapture, proxy, sidePanel, tabCapture, tabGroups, tts, userScripts | missing |
