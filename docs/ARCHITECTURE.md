# How the code fits together

A map for people and tools that change the code. The rules are in [CONTRACT.md](CONTRACT.md), the engine in [ENGINE.md](ENGINE.md), the processes in [SANDBOX.md](SANDBOX.md), what differs per system in [PLATFORMS.md](PLATFORMS.md).

## Layers

A module uses only modules to its left in `MODULES` in the Makefile, so a lower layer never includes a higher one. If a change needs the other direction, the data goes in through a function pointer or a struct that the higher layer fills in (for example `PageHost`, `PaintHooks`).

    base ... js ... dom html css net ... layout paint web engine shell

- `engine` owns pages, loading and input. `shell` owns windows, tabs, the profile and the internal pages. Only `shell` may call system frameworks.
- `include/*.h` is the contract between modules. Change it only with its callers.
- `web` holds the web APIs; its bindings are generated from Web IDL by `tools/gen_idl.c`. Do not edit generated files.

## Processes

Pictures, PDF and video files, the network, and (on macOS, Linux and Android) pages and frames of other sites run in confined child processes. The browser process checks every message again. A change that adds a message must say which side may send it and what the other side checks. See [SANDBOX.md](SANDBOX.md).

## One file per system

`foo_mac.c`, `foo_win.c`, `foo_linux.c` and `foo_none.c` stand in for each other, and the Makefile picks one by name. Rules that follow:

- `foo_none.c` must refuse. Nothing may look as if it worked.
- A change for one system stays in that system's files. A fix that needs a shared header (`#undef`, a new field) must build everywhere.
- A new `foo_win.c` needs the shared part of its contract read first (`pip_picture`, `pip_mouse`), so the behaviour is the same on every system.

## Mistakes to look for

These are the ones that came up in review.

- **Page input is hostile.** Check a length against size, stride and format before a copy. Check overflow in size arithmetic. Check recursion depth.
- **A callback changes what the caller holds.** After script, a getter or a message handler runs, look the element, node or buffer up again.
- **Two threads, one handle.** Close and free only after the thread that uses it has stopped; check the stop flag again after a blocking call.
- **The first answer of a system call is not the last.** A query that fails is not the same as a query that says no. Do not let the failure path pass a security check.
- **A waiting loop that blocks.** A system loop that runs on its own (resizing, a menu) stops timers and tasks unless the code tells the event loop to carry on.
- **A test that reads a result before it exists.** Wait for the state with a limit. Never sleep a fixed time. A test that fails once in a while is a bug, not a flake.
- **A comment instead of a name.** The only comment is a docblock on a function definition.
- **A new helper that already exists.** Search `src/base` and the module first; delete what a change makes dead.
- **Claims in the docs.** Every line in the docs must be true of the code at this commit. Remove a limitation only when the code removes it.

## Before you send a change

    make lint langcheck
    make CFG=debug test-<module>
    make suite

A change adds a test that fails without it. For a system you cannot run, say so in the pull request and say what you checked by reading.
