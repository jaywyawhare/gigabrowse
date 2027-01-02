# Code rules

Rules for anyone who changes the code. How to send a change is in [CONTRIBUTING.md](../CONTRIBUTING.md).

## Ground rules

- C17 (C++ is tolerated). The only third-party library is OpenSSL. System C frameworks only in `src/shell`. Never copy code from other engines; write from the specs.
- **LANGUAGE RULE: everything is C or C++.** No `.js .mjs .ts .css .html .svg .xml .py .sh .inc` files (`third_party/` and `build/` excepted), and nothing of the browser written in a web language inside C strings: built-in styles and pages are C data and calls. The build stops otherwise.
- Besides code there are only the Makefile, `LICENSE`, `NOTICE`, `README.md`, `CONTRIBUTING.md`, `AGENTS.md`, `docs/*.md`, the pictures in `assets/` and the files that GitHub reads from `.github/`.
- Tests give web content to the browser from C string literals or DOM calls, not fixture files. Generators are C programs in `tools/`.

## Layout

- `include/*.h` are the contracts between modules, `src/<module>/` the code, `tests/<module>/` the tests, `tools/*.c` one program each.
- A module uses only modules to its left (`MODULES` in the Makefile):

      base glsl ipc unicode num wgsl regexp js words gfx image audio media text pdf dom html pdfread css net rtc sandbox gpu layout paint web engine shell

| Module | What it does |
|---|---|
| base, unicode, num | strings, arenas, maps; Unicode data; numbers |
| regexp, js | ECMAScript engine with JIT (AArch64; x86_64 on Linux and Android), Intl and Temporal |
| words | interface texts in all languages |
| gfx, image, text | rasterizer; image and video frame decoders; fonts and shaping |
| pdf, pdfread | write and read PDF |
| rtc, media, audio | calls, media files, Web Audio |
| dom, html, css | tree, parser, cascade |
| net | DNS, TLS, HTTP/1 to 3, WebSocket, cookies, cache |
| glsl, wgsl, gpu | shader languages and the graphics process |
| ipc, sandbox | messages and confined processes |
| layout, paint | boxes and painting |
| web | web APIs; bindings generated from Web IDL (`tools/gen_idl.c`) |
| engine | pages, loading, events, input: [ENGINE.md](ENGINE.md) |
| shell | windows, tabs, profile, internal pages |

## Build and test

    make BUILD=build/two            # a second output tree, cloned from build/
    make CFG=debug test-css         # one module, with ASan and UBSan
    make test                       # all unit tests
    make suite                      # the whole browser from outside
    make suite SUITE="forms tabs/pins"
    make lint langcheck

- `TESTLIBS="base unicode ..."` limits what is linked. A test that replaces a function of the library or system goes into `ALONE`.
- Some tests need clones in `third_party/`: `test262`, `wpt`, `html5lib-tests`, `css-parsing-tests`.
- Tests stay offline. `http_public_test` visits public sites only with `GIGABROWSE_ONLINE=1`.
- `tests/suite/known.h` lists cases that cannot pass yet. `--drive=FILE` scripts the real app (`src/shell/drive.c`).
- Conformance: [WPT.md](WPT.md). `tool-t262`, `tool-wptrun`, `tool-results` compare runs.

## Quality

- No stubs that pretend to work.
- All page input is hostile: check bounds, overflow, recursion depth and quadratic cases. Fuzz parsers under `CFG=debug`. After compiler changes run `jit_fuzz_test.c` and `wasm_fuzz_test.c` for hours (`FUZZ_MS`, `FUZZ_SEED`).
- Never edit `third_party/`, special-case a test or weaken one.
- No warnings.

## Readability rules

Enforced by `make lint` (`tools/lint.c`).

1. Format with `.clang-format` (100 columns). Hand-aligned tables go between `// clang-format off` and `on`.
2. Every function definition has a doxygen docblock: a summary of one or two lines, `@param name (Type)` for each parameter, `@return (Type)`. `WEB_*` and `BUILTIN` entry points are exempt.
3. No other comments.
4. Functions under 50 lines where possible, complexity at most 25; files under about 1500 lines. The lint baseline may only shrink.
5. `snake_case` functions with a module prefix, `PascalCase` types, `UPPER_SNAKE_CASE` macros, `g_` for file-scope mutable state.
6. Reuse before writing. No dead code.
7. Include guards `NAME_H`; own header first, then project, then system headers.
