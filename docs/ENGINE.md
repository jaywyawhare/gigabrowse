# The engine (src/engine)

For contributors. It ties net, html, dom, css, layout, paint, js and web together. Contract: `include/engine.h`. Private types and every internal prototype: `src/engine/internal.h`.

## Structure

`Browser` (network, one JS runtime) > `Page` (browsing context: a tab or a frame, lives across navigations) > `View` (one document: realm, style engine, layout, fonts, loads). `Nav` is a navigation from request to last byte; it becomes a `View` in `commit`.

| File | Contents |
|---|---|
| browser.c | enter/leave, freeing, script interrupt, origins (`Site`) |
| page.c | life of pages and views, unload events, per-element data (`ElX`), small accessors, eval, dialogs |
| nav.c | navigation, response headers, MIME kinds, encoding, commit, window.open and targets, forms, `javascript:` |
| history.c | entries, traversal, pushState, scroll restoration |
| navigation.c | what the Navigation API sees of the history, and when it is asked |
| pictures.c | view transitions: pictures of named elements and the boxes that show them |
| swap.c | one document takes the place of another: pageswap, pagereveal, pictures handed over |
| load.c | requests of a document (`Req`), task queue, parsing in slices, meta, document.open, life cycle events |
| script.c, sheets.c, images.c, frames.c | those elements; sheets.c has @import and @font-face, images.c srcset, lazy, SVG, animation, favicon |
| decode.c | larger raster images (all of them, when confined processes decode: SANDBOX.md) are decoded on up to 4 threads that end when idle; `img_jobs_finish` hands them over in turn(); they hold back the load event |
| observe.c `use_file` | `<use href="file.svg#id">`: the file is loaded once per document, same origin only (`image_external`), and painted through PaintHooks.external |
| observe.c | DOM changes: marks and queues only, never runs script |
| render.c | style + layout (`view_update`), the frame (`render`), paint hooks, scrolling, fragments |
| parts.c | the moving parts of a tab: a picture for each, made again only when what it shows changes; paint/parts.c says which they are |
| csp.c | Content Security Policy: parsing, matching, nonces, hashes, strict-dynamic, sandbox, frame-ancestors, violation events; `page_csp_url/inline/eval` for src/web |
| preload.c | `rel=preload/modulepreload/prefetch/preconnect` and the `Link` header, the scanner that runs while the parser is blocked (sheets, scripts, images with srcset), handing a response to the later request |
| discreet.c | what a page may not tell others when `PageHost.discreet` says so: withheld beacons, tidied addresses (lists: net/signals.c) |
| ptrlock.c | what a page may take for a while and how it is given back: the pointer, the screen, game controllers |
| bfcache.c | documents that rest: Back and Forward show them again as they were left. `may_rest` says which may; src/web/rest.c has the realm's half |
| away.c, far_*.c | pages and frames in other processes: SANDBOX.md. `Page.away` stands for a document that is elsewhere, `Page.root` is a frame whose surroundings are; `root_of()` gives the page that has the host and the input here, `top_of()` that of the tab, for all that asks about origins |
| prof.c | exclusive time per phase: `browser_timing`, `page_pending` |
| record.c | a recording for developer tools: every phase of prof.c as a bar, a sample of the functions at work each millisecond, LCP, CLS and INP of the page. Nothing of it runs while none is on: `prof_enter` then has one limit for the depth, as always |
| loop.c | `turn`, page_step, page_run, idle test; when the next frame is due (`next_frame`: the beat of the screen, or every other one) |
| input_ui.c | per-page `Pointer` and per-view `Ui` state (`input.h`), how it follows DOM changes, caret, overlays, timers (`ui_tick`, `ui_wake`) |
| input.c | mouse, wheel, hover and capture, scroll chaining, scrollbar and resize drags |
| input_key.c | keys, clipboard, edit commands, `page_activate`, pickers, implicit submission |
| input_drag.c | drag and drop inside the page and from the host |
| focus.c | focusability, inert, focus changes with their events, Tab order, autofocus |
| controls.c, controls_paint.c, popup.c | the model of form controls; their text and looks; drop-downs, list boxes, datalist, colour palette |
| edit.c, edit_rich.c | text fields; contenteditable and execCommand |
| print.c, print_sheet.c | the document of a page laid out for paper, painted sheet by sheet or into a PDF; page boxes, margin boxes, headers |
| selection.c, selection_flat.c, find.c | document selection, copying, caret movement; the text as laid out (`Flat`); find in page |

One `turn`: network, history, commits, then for all views parse, sheets and images, tasks, scripts and life cycle, timers. One `render`: resize, scroll, animations, rAF, style + layout, observers.

## Invariants

1. **Nothing is freed while script may be on the stack.** `page_drop`, `view_drop` and `nav_drop` mark dead and queue; the outermost `engine_leave` frees. Bracket each public function that can reach script with `engine_enter`/`engine_leave`, and test `live(v)` or `dead` after anything that ran script. Pin nodes you hold across it (`n.pins`).
2. `view_update` runs no script. DOM observer callbacks run none either.
3. `page_step` does nothing when called from inside script (nested dialog loop), unless the page is the host's own and was set beside the others: the print preview.
4. A task of script is stopped after 15 s, and at the deadline of `page_run`.
5. Compare origins with `site_same`, never by string: opaque origins equal only themselves. `file:`, error and browser-owned documents are opaque. Web content cannot navigate to browser-owned URLs.
6. A navigation asked for by another window must use `page_navigate_from`, which knows the initiator; `page_navigate` is for the host, `page_navigate_web` for a page navigating itself.
7. Whoever starts a `Req` always gets `done` once, unless it cancels it itself.
8. Rendering waits for blocking sheets, at most 8 s.
9. Painting: the canvas arrives with the viewport's top left at 0,0; `paint_page` applies scale, then minus scroll. `page_sum` runs the same painting on a canvas that only notes checksums, `page_paint_over` then paints what differs from the notes kept with a surface (`src/gfx/sum.c`). So what a pixel becomes must not depend on the clip: a painter that has to choose by what is visible asks `canvas_clip_whole`, and what cannot be cut (blurs, backdrops) is noted as an area to be painted whole. A painter that culls by an estimate names it with `canvas_expect`, and what lies beyond is then repainted with it. `page_sum` gives NULL, and all is painted, for up to 31 frames after ones that changed nearly everywhere: a game on a canvas should not pay for notes. When the document has scrolled, `page_paint_moved` copies what is still in sight from the surface on show; notes know where they lie in the document (`canvas_anchor`), so what only moved is equal. `page_paint` never uses parts: it is what tests compare with. Anything that moves by itself reads the clock of the frame, `Browser.paint_t`, not `now_ms`. `damage_test`, `parts_test` and `tests/gfx/sum_test.c` check it.
10. Zoom: the host speaks view points; divide by `Page.zoom` on entry.
11. A `Box *` does not survive `view_update`, scrolling or an event: look it up again with `box_of`. `in_view(v, e)` after every event says whether `e` can still be used.
12. In edit_rich.c the tree changes only between `begin` and `end`, which record the undo step; no script runs there.
13. From `page_print_layout` to `page_print_end` the document on screen is the one on paper: laid out for print, cut into pages, and held still. One printing at a time in a browser.

14. A resting document (`v->resting`) is not `live`: no task, timer or event of it runs. At most 4 per tab and 8 in all, for 10 minutes, and none once memory is short. One that missed a broadcast, or whose database another page upgraded, is loaded anew. One in which a password field had the focus or was filled does not rest: nothing keeps passwords for Back.
15. After the first frame with content `page_step` returns, so that the host shows it before scripts go on (`first_frame_due`, `gave_way`).

## Tools

- `tool-browser --timing` prints where a load's time went; `--get-only` refuses requests that are not GET (use on real sites).
- `tool-sites` captures the sites of its table (time, memory, script errors; `-c` adds the picture of a reference browser).
- `build/release/top500 -b build/release/browser -d build/top500` visits the 500 most visited sites once (robots.txt respected, GET only, four at a time, about 20 minutes) and reports blank or broken pages and changes since the last run. Run it by hand, weekly at most.

## Tests

- `crash_test`: each document of its `cases` table in its own process (`SHARD=i/n`, `CRASH_WPT=1`).
- `load_test`: `tests/engine/fake_web.h` over the real JavaScript engine.
- `input_*`: real pages through `tests/engine/input_page.h`; `SHOTS=dir`, `SEED`, `SECONDS`.
- `damage_test`: partial against full painting; `SEED`, `STEPS`, or HTML files as arguments. Run it after changes to painting.

## Not done

- CSP reports are never sent (on purpose). Trusted Types policy names are not checked in workers. Of a redirect chain the policy sees the first and last address.
- Documents with workers, sockets, a passkey request, open requests, a lock, an `unload` listener, an opener, a sandboxed tab or `Cache-Control: no-store` do not rest for Back.
- No TLS early data or 103 Early Hints. Inline scripts report line 1. A blank iframe's load event is not synchronous.

## Form controls (for src/web)

**The value, checkedness, selectedness, caret and files of every form control live in `Control` (include/engine.h, "form controls"), implemented in `src/engine/controls.c`.** Do not keep a second copy in src/web: bind `value`, `checked`, `selectedIndex`, `files`, `selectionStart` and so on to `control_*`, `select_*` and `option_*`. That file depends only on dom and css, so `tests/web/fake_page.h` can `#include "../../src/engine/controls.c"`. In `web_new`, fill in `control_hooks` (form owner, validity for selectors, implicit submission, popover and dialog dismissal, DataTransfer), and call `controls_observe` for documents that scripts make.

## Third parties

A third party is whoever is not of the site (registrable domain) of the top-level page. By default nothing it keeps reaches from one site to another.

- **Kept apart by top-level site**: Partitioned cookies, `localStorage`, `sessionStorage`, IndexedDB, Cache API, locks, `BroadcastChannel`, shared workers
  (`web_storage_key`), `blob:` URLs (`web_blob_url_mine`), HTTP and preflight caches, connections, TLS sessions and HTTP credentials (`set_partition`).
  A top-level page without an origin has a partition of its own for the latter (`site_partition`). Frames with `<iframe credentialless>` have one
  together for all of this, cookies included, until the document of the tab goes (`partition_of`); nothing of it is written to disk. Host names looked up are not kept apart: the
  system's resolver below ours has one cache for all.
- **On disk**: what the Cache API holds is in `caches/` of the profile, one folder for each storage key and one file for each response
  (`src/web/cachedisk.c`), once the site is kept; it counts to the same quota as IndexedDB.
- **Refused**: all other cookies of third parties, `SameSite=None` included, in requests, WebSockets, beacons, pings, downloads and script. HSTS is neither
  learnt from nor applied to them. Below a page without an origin (`Content-Security-Policy: sandbox`) they have no cookies at all.
- **Exceptions** (`src/net/partition.c`, file `site-access` in the profile): `net_set_protection(net, url, false)` turns this off for one top-level site,
  `net_set_protection_all` for all; reload its pages afterwards. The switches are in the card about the site and in `about:settings`. `document.requestStorageAccess()`
  asks through `PageHost.storage_access` after a click. A yes holds 30 days and only for requests of frames of that site; a no until the browser ends.
  It opens the cookies only, as the Storage Access API has it: `localStorage` and the rest stay apart. A frame of another site that `Permissions-Policy: storage-access`, its `allow` or its sandbox bars is refused and reads `denied`, also after an earlier yes, and its requests, `document.cookie` and WebSockets go without the cookies. Shared and service workers never use a yes.
- **Cookies set by script** last seven days at most, except where the protection is off.
- **Passing through**: a site is kept (`net_keep_site`) once the user went to it by address, clicked or typed there, turned the wheel when its page had
  been there for three seconds, had its tab go to sleep, or left it other than by what a page
  did (a redirect, `location`, `history.back()`, `window.close()`). Until then its cookies, `localStorage` and databases stay in memory. Sites with
  cookies on disk, and stores and databases with a file, count as kept, so old profiles lose nothing.
  Clicks in a frame, such as that of a check, count for the site of the tab. What changes in the cookies of a kept site is on the disk five seconds later
  (`cookie_jar_turn`, on the network thread), whether or not anything is loading.
  A link that the user opens in a new tab is asked for by its page too (`page_lead`): what it only passes through is not kept.
- **Sessions**: a cookie without an end is kept in the file as well while "Restore Windows and Tabs" is on (`net_set_resume`), for kept sites. In the next run
  it waits, unsent, until a tab of its site is made from the session (`net_resume_site`), thirty days at most; so a site whose tab was closed begins anew, and
  one whose tab is still there does not sign the user out or check him again, also after an update of the app. Private windows write none.
- **Limits**: 180 cookies for a site below each top-level site, so that a service on many sites does not push out its own.
- **A check that comes back** (`tests/suite/checks.c`): `page_refused` counts answers 202, 403, 405, 429 and 503 of one site in a row; from the third on the card
  about the site says what may be behind it.
