# make                      release browser + tools       make CFG=debug     ASan+UBSan
# make CFG=fuzz tool-fuzz_wire  ASan+UBSan guided by coverage, see tools/fuzz.h
# make app                  the application, in build/ under the name that include/appinfo.h gives it: CFG=app, compiled as a whole and by a profile
# make profile              makes that profile anew, in build/profile: before a version for people. Where there is none, `make app` does it
# make lib-css              just one module              make test-css      build and run tests/css/*.c
# make suite                the end-to-end suite against the real browser (tests/suite)
# make lint                 check the readability rules  make format       clang-format all hand-written sources
# make clean                drop release and debug       make prune        drop those of every private output tree
# make OS=linux|windows|android ARCH=arm64|x86_64   for another system, see docs/PLATFORMS.md
# Working in parallel? Use a private output tree: make BUILD=build/<you> test-css
# A new one starts as a clone of build/: it shares the space on the disk and compiles only what differs.
CFG   ?= release
BUILD ?= build
HOST_OS   := $(patsubst Darwin,mac,$(patsubst Linux,linux,$(shell uname -s)))
HOST_ARCH := $(patsubst aarch64,arm64,$(shell uname -m))
OS    := $(if $(filter command,$(origin OS)),$(OS),$(HOST_OS))
ARCH  ?= $(HOST_ARCH)
OUT   := $(BUILD)/$(if $(filter-out mac,$(OS)),$(OS)-$(ARCH)/)$(CFG)
CC    := clang
AR    := ar
# Compilers for other systems lie in DL, and one OpenSSL for each system, made there by `make openssl` out of the official source and src/net/openssl.
# DL is build/dl, or the dl that clones side by side share.
SSL_VERSION := 4.1.1
DL    ?= $(firstword $(patsubst %/openssl-$(SSL_VERSION)-$(OS)-$(ARCH)/lib/libssl.a,%,$(wildcard $(addsuffix /openssl-$(SSL_VERSION)-$(OS)-$(ARCH)/lib/libssl.a,build/dl ../../dl))) build/dl)
DL    := $(DL)
SSL_SHA256  := cb6a1080edd2f71fd0cf785d57df479fe67998aa166151f407cb50e50db8fc62
SSL   ?= $(DL)/openssl-$(SSL_VERSION)-$(OS)-$(ARCH)
WARN  := -Wall -Wextra -Wshadow -Wstrict-prototypes -Wno-unused-parameter -Werror=implicit-function-declaration -Werror=return-type -Werror=incompatible-pointer-types
# So that a mistake with memory is of little use to whoever finds one: variables on the stack begin as zeros, an index beyond an array whose size is known
# ends the program, and so does a function whose return address was written over or that copies more than fits. -fstack-protector-strong costs 1 to 3 % where strings are made.
SAFER := -ftrivial-auto-var-init=zero -fsanitize=array-bounds -fsanitize-trap=array-bounds
CFLAGS := -std=gnu17 -Iinclude -I$(SSL)/include $(WARN) -MMD -MP -g -fno-strict-aliasing -fsigned-char
# What each system adds. MINE: endings of the files that are for it; none: foo_none.c, unless it has a foo of its own. PLAT: its window layer, src/shell/$(PLAT).c.
CPU   := $(patsubst arm64,aarch64,$(ARCH))
BASELIBS := -lm -lpthread
SANITIZE := address,undefined
ifeq ($(OS),mac)
MINE     := mac posix
# The oldest macOS that what is built here starts on, as tools/bundle.c writes it into Info.plist. Without it, that is the macOS of whoever builds it.
OLDEST   := 14.0
CFLAGS   += -mmacosx-version-min=$(OLDEST)
LDFLAGS  += -mmacosx-version-min=$(OLDEST)
PLAT     ?= cocoa
BASELIBS += -framework CoreFoundation -framework SystemConfiguration
SYSLIBS  := -lobjc -lsandbox -framework CoreGraphics -framework QuartzCore -framework AppKit -framework Security -framework IOKit \
            -framework CoreMedia -framework CoreVideo -framework VideoToolbox -framework AudioToolbox -framework CoreAudio
else ifeq ($(OS),linux)
PLAT     ?= linux
MINE     := linux posix none
BASELIBS += -ldl
CFLAGS   += -D_GNU_SOURCE -fno-omit-frame-pointer
ifneq ($(ARCH),$(HOST_ARCH))
CC       := clang --target=$(CPU)-linux-gnu
endif
LDFLAGS  += -fuse-ld=lld -Wl,--build-id
# glibc says that memcpy takes no NULL, not even for 0 bytes; C no longer minds.
SANITIZE := address,undefined -fno-sanitize=nonnull-attribute
else ifeq ($(OS),android)
MINE     := linux posix android none
NDK      ?= $(firstword $(wildcard $(DL)/port-ndk/android-ndk-*) $(DL)/android-ndk)
TOOLBIN  := $(firstword $(wildcard $(NDK)/toolchains/llvm/prebuilt/*/bin))
CC       := $(TOOLBIN)/$(CPU)-linux-android29-clang
AR       := $(TOOLBIN)/llvm-ar
CFLAGS   += -D_GNU_SOURCE -fPIC -fno-omit-frame-pointer
# Phones with pages of memory of 16 KB start only what is aligned to them.
LDFLAGS  += -Wl,-z,max-page-size=16384 -Wl,--build-id
PLAT     ?= linux
BASELIBS := -lm
SYSLIBS  := -landroid -llog
else ifeq ($(OS),windows)
MINE     := win none
PLAT     ?= win32
MINGW    ?= $(firstword $(wildcard $(DL)/port-mingw/llvm-mingw-*) $(DL)/llvm-mingw)
TOOLBIN  := $(MINGW)/bin
CC       := $(TOOLBIN)/$(CPU)-w64-mingw32-clang
AR       := $(TOOLBIN)/llvm-ar
CFLAGS   += -D_GNU_SOURCE -D_WIN32_WINNT=0x0A00 -include src/base/libc_win.h -mguard=cf
# The flag 0x800: DLLs come from the system's folder, never from that of the program, which may be Downloads.
LDFLAGS  += -static -mguard=cf -Wl,--stack,8388608,--dynamicbase,--high-entropy-va,--nxcompat -Wl,-Xlink=-dependentloadflag:0x800
BASELIBS += -lws2_32 -liphlpapi -lbcrypt -lcrypt32 -lwinhttp -lole32 -luuid -lshell32 -luser32 -lgdi32 -ladvapi32 -luserenv
SYSLIBS  := -ldwmapi -limm32 -luxtheme -ldxguid -loleaut32 -lcredui -lwtsapi32 -lshlwapi
SANITIZE := undefined
EXE      := .exe
endif
ifeq ($(ARCH)$(filter-out mac,$(OS)),x86_64$(OS))
CFLAGS   += -march=x86-64-v2
endif
PLAT     ?= null
ifneq ($(filter debug fuzz,$(CFG)),)
CFLAGS  += -O1 -fsanitize=$(SANITIZE) -fno-omit-frame-pointer
LDFLAGS += -fsanitize=$(SANITIZE)
export ASAN_OPTIONS := detect_stack_use_after_return=0:$(ASAN_OPTIONS)
export UBSAN_OPTIONS := halt_on_error=1:print_stacktrace=1
# For libFuzzer, which comes with the clang of Linux: see tools/fuzz.h.
ifeq ($(CFG),fuzz)
CFLAGS  += -DFUZZ_GUIDED -fsanitize=fuzzer-no-link -gline-tables-only
$(OUT)/fuzz_%: LDFLAGS += -fsanitize=fuzzer
endif
else
CFLAGS += -O2 $(SAFER) $(if $(filter-out windows,$(OS)),-fstack-protector -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3)
HOT_MODULES := regexp js gfx image text css layout paint
endif
# The program that people get: all modules are optimised as one when they are linked, by what the training (tools/train.c with CFG=train) has counted.
# Functions that it did not reach have no counts and are compiled as in a release. Everyday builds do without, as each link takes long.
PROFILED := $(BUILD)/profile
PROFILE  := $(PROFILED)/app.profdata
PROFDATA := xcrun llvm-profdata
ifeq ($(CFG),app)
WHOLE   := -flto=thin -fprofile-use=$(PROFILE)
CFLAGS  += $(WHOLE) -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date
LDFLAGS += $(WHOLE) -Wl,-dead_strip -Wl,-order_file,$(PROFILED)/app.order -Wl,-cache_path_lto,$(OUT)/lto
else ifeq ($(CFG),train)
CFLAGS  += -fprofile-generate=$(PROFILED) -mllvm -pgo-temporal-instrumentation
LDFLAGS += -fprofile-generate=$(PROFILED)
endif
# JIT=0 never maps executable memory: JavaScript is interpreted. Use an output tree of its own.
# There is a compiler for arm64 on macOS, Linux and Android, and for x86_64 on Linux and Android.
CFLAGS += $(if $(or $(filter 0,$(JIT)),$(if $(filter linux android,$(OS)),$(if $(filter arm64 x86_64,$(ARCH)),,no),$(if $(filter mac-arm64,$(OS)-$(ARCH)),,no))),-DNO_JIT)
# Recipe-time $(CFLAGS) would pick up a hot object's -O3 and rewrite this stamp.
FLAGSTAMP := $(CC) $(CFLAGS)$(if $(HOT_MODULES), -O3 $(HOT_MODULES))
ifneq ($(BUILD),build)
ifeq ($(wildcard $(OUT)),)
$(shell test -d $(OUT:$(BUILD)/%=build/%) && mkdir -p $(dir $(OUT)) && cp $(if $(filter mac,$(HOST_OS)),-cRp,-Rp --reflink=auto) $(OUT:$(BUILD)/%=build/%) $(OUT))
endif
endif

# Modules in dependency order. A module may only use modules to its left.
MODULES := base glsl ipc unicode num wgsl regexp js words gfx image audio media text pdf dom html pdfread css net rtc sandbox gpu layout paint web engine shell
SSL_LIB := $(SSL)/lib/libssl.a
LDLIBS  := $(SSL_LIB) $(SSL)/lib/libcrypto.a $(BASELIBS) $(SYSLIBS)
# Files named for another system (os_win.c) or another window layer (cocoa.c, drive_cocoa.c) stay out.
OTHERS  := $(filter-out $(MINE),mac linux win android posix none) $(filter-out $(PLAT),cocoa null win32)
# The window layer of Linux is several files, linux_*.c, and has the store for passwords.
LAYERS  := $(if $(filter linux,$(PLAT)),src/shell/keychain_none.c,$(wildcard src/shell/linux_*.c tests/shell/linux_*.c))
# These tests start processes, or replace calls, in ways of POSIX.
POSIX   := tests/engine/webgpu_test.c tests/engine/webgpu_draw_test.c tests/engine/webgpu_run_test.c tests/shell/test_drive.c tests/shell/test_lists_update.c tests/shell/test_quiet.c tests/shell/test_bench_serve.c tests/shell/test_private.c tests/shell/test_translate.c tests/shell/test_crash.c tests/net/lookup_test.c tests/net/proxy_test.c tests/net/h3_test.c tests/net/wt_test.c tests/net/quic_test.c tests/net/quic_fuzz_test.c tests/net/doh_test.c tests/net/apart_test.c \
           tests/shell/test_archive.c tests/shell/test_live.c tests/shell/test_resume.c tests/shell/test_saving.c tests/shell/test_print.c tests/shell/test_native.c tests/shell/test_dl_login.c tests/shell/test_ranges.c tests/shell/test_dev_data.c tests/shell/test_heads.c tests/engine/av_test.c tests/sandbox/test_hostile.c tests/sandbox/test_work.c tests/sandbox/test_network.c tests/sandbox/test_transport.c tests/sandbox/test_demuxer.c tests/sandbox/test_forged.c tests/sandbox/test_far_media.c tests/sandbox/test_frames.c tests/sandbox/test_pages.c tests/sandbox/test_pdffile.c tests/sandbox/test_phones.c tests/sandbox/test_pac.c \
           tests/rtc/test_relay.c tests/shell/test_call.c tests/base/shrink_test.c tests/base/simd_test.c tests/base/simd_plain_test.c tests/sandbox/test_slow_start.c
# These have the window layer of macOS in them, a browser that only macOS has, or its PDF reader to check ours with.
MACTESTS := tests/engine/print_test.c tests/shell/test_fullpage.c tests/shell/test_arc.c tests/shell/test_first.c tests/shell/test_keys.c tests/shell/test_reveal.c \
            tests/shell/test_webax_mac.c tests/shell/test_pick.c tests/shell/test_ptrlock.c
FILLED  := $(foreach f,$(wildcard src/*/*_none.c),$(if $(wildcard $(foreach m,$(filter-out none,$(MINE)),$(f:_none.c=_$(m).c))),$(f)))
here = $(filter-out $(LAYERS) $(FILLED) $(if $(filter mac,$(OS)),,$(MACTESTS)) $(foreach o,$(OTHERS),%/$(o).c %_$(o).c) $(if $(filter windows,$(OS)),$(POSIX)),$(1))
srcs = $(call here,$(wildcard src/$(1)/*.c))
objs = $(patsubst %.c,$(OUT)/%.o,$(call srcs,$(1)))
tests = $(patsubst %.c,$(OUT)/%$(EXE),$(call here,$(wildcard tests/$(1)/*.c)))
libs = $(foreach m,$(1),$(if $(call srcs,$(m)),$(OUT)/lib$(m).a))

# Tests and tools share the modules below TOP as one library: a change there links that once, not each of them again. Tests replace functions
# of TOP with their own, which works with archives only. TESTLIBS links tests with these archives and nothing shared:
# make test-css TESTLIBS="base unicode dom css"
# Only on macOS: other systems link all archives into each program.
# Tests in ALONE replace functions below TOP or of the system, or run confined, so they get all archives.
ALONE   := $(basename $(call here,tests/shell/test_quiet.c tests/shell/test_first.c tests/shell/test_motion_mac.c tests/shell/test_trouble.c tests/engine/rest_ui.c tests/engine/apart_test.c tests/net/lookup_test.c tests/net/doh_test.c tests/net/proxy_test.c tests/net/way_test.c tests/net/quic_fuzz_test.c tests/net/quic_test.c $(wildcard tests/sandbox/*.c)))
TOP     := web engine shell
CORE    := $(if $(filter mac,$(OS)),$(OUT)/libcore.dylib)
MAINLIBS := $(if $(CORE),$(TOP),$(MODULES))
SHARED  := $(if $(TESTLIBS),,$(CORE))
COREOBJ := $(foreach m,$(filter-out $(TOP),$(MODULES)),$(call objs,$(m)))
# The archives for a test of module $(1): only tests of TOP use TOP.
testlibs = $(call libs,$(if $(TESTLIBS),$(TESTLIBS),$(if $(CORE),$(if $(filter $(1),$(TOP)),$(TOP)),$(MODULES))))
# Stop when object $(1) has a function of its own that CORE has or calls: code inside CORE would go on calling the real one.
own = $(if $(SHARED),@c=$$(nm -gjU $(1) | sort | comm -12 - $(CORE).names) && test -z "$$c" || { echo "$(1) replaces" $$c": add it to ALONE in the Makefile"; exit 1; })
# Write $(1) into the target if it says something else: what depends on the target is made again only then.
keep = @mkdir -p $(@D) && echo '$(1)' | cmp -s - $@ || echo '$(1)' > $@
# Link into a new file and swap it in: running programs keep theirs, and a link that was cut short leaves none.
link = $(CC) $(1) $(LDFLAGS) $(LDLIBS) -o $@.new && mv -f $@.new $@

TOOLS := $(filter-out prcheck,$(patsubst tools/%.c,%,$(call here,$(wildcard tools/*.c))))
ifneq ($(OS),mac)
TOOLS := $(filter-out bundle release harden gen_cldr gen_tznames train pdfcmp browser-child-net gltest,$(TOOLS))
ifeq ($(OS),windows)
TOOLS := $(filter-out browser-child-gpu,$(TOOLS))
endif
endif
ifeq ($(OS),windows)
TOOLS := $(filter browser browser-child fetch lint sandbox-probe,$(TOOLS))
endif
.PHONY: all app package clean prune test tests openssl FORCE $(MODULES:%=lib-%) $(MODULES:%=test-%) $(MODULES:%=tests-%) $(TOOLS:%=tool-%)
.SECONDARY:
all: langcheck $(TOOLS:%=$(OUT)/%$(EXE))

define MODULE_RULES
$(OUT)/$(1).list: FORCE
	$$(call keep,$(call objs,$(1)))
$(OUT)/lib$(1).a: $(call objs,$(1)) $(OUT)/$(1).list
	@rm -f $$@ && $$(AR) rcs $$@ $$(filter %.o,$$^)
lib-$(1): langcheck $(OUT)/lib$(1).a
$(filter-out $(ALONE:%=$(OUT)/%$(EXE)),$(call tests,$(1))): $(OUT)/%$(EXE): $(OUT)/%.o $(call testlibs,$(1)) $(OUT)/tests.list | $(SHARED) langcheck
	$$(call own,$$<)
	$$(call link,$$< $(call testlibs,$(1)) $(SHARED) $(if $(SHARED),-Wl$$(comma)-rpath$$(comma)@executable_path/../..))
tests-$(1): $(call tests,$(1)) | $(SHARED) langcheck
test-$(1): $(call tests,$(1)) | $(SHARED) langcheck
	@set -e; for t in $$(filter $(OUT)/tests/%,$$^); do $(RUN) $$$$t; done
endef
comma := ,
$(foreach m,$(MODULES),$(eval $(call MODULE_RULES,$(m))))
# Tests end without freeing all they made, and only some systems look for that.
export ASAN_OPTIONS ?= detect_leaks=0
test: $(MODULES:%=test-%)
# Only builds the tests. RUN=wine and the like go before the name of each test program in test-%.
tests: $(MODULES:%=tests-%)

# LANGUAGE RULE of docs/CONTRACT.md: this project is C (or C++) and nothing else. Every build stops while a file in another language is in the tree;
# third_party holds downloads, build and .snapshots hold output.
BANNED_EXT := js mjs cjs ts tsx jsx css html htm xhtml svg xml rb pl py sh inc
BANNED = $(shell find . \( -path ./third_party -o -path ./build -o -path ./.snapshots -o -name .git \) -prune -o \( -name '' $(BANNED_EXT:%=-o -iname '*.%') \) -print)
.PHONY: langcheck
langcheck:
	@$(foreach f,$(BANNED),$(error $(f) is not C. This project is C or C++ only, tests and tools included: see LANGUAGE RULE in docs/CONTRACT.md)):

# Everything is made again when the flags change.
$(OUT)/flags: FORCE
	$(call keep,$(FLAGSTAMP))
$(OUT)/tests.list: FORCE
	$(call keep,$(TESTLIBS) $(LDFLAGS) $(LDLIBS))
# The .d files name their target as $(OUT)/...: a copied build tree still tracks headers.
$(OUT)/%.o: %.c $(OUT)/flags | langcheck $(SSL_LIB)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -MT '$$(OUT)/$*.o' -c $< -o $@
$(foreach m,$(HOT_MODULES),$(call objs,$(m))): CFLAGS += -O3
ifeq ($(CFG),app)
$(foreach m,$(MODULES),$(call objs,$(m))): $(PROFILE)
endif
ifneq ($(CORE),)
$(CORE): $(COREOBJ) $(foreach m,$(filter-out $(TOP),$(MODULES)),$(OUT)/$(m).list) $(SSL_LIB) | langcheck
	$(call link,-dynamiclib -install_name @rpath/$(@F) $(COREOBJ) $(patsubst %,-Wl$(comma)-force_load$(comma)%,$(filter %.a,$(LDLIBS))))
	@nm -gj $@ | sort > $@.names
endif
$(ALONE:%=$(OUT)/%$(EXE)): $(OUT)/%$(EXE): $(OUT)/%.o $(call libs,$(MODULES)) $(OUT)/tests.list $(SSL_LIB) | langcheck
	$(call link,$< $(call libs,$(MODULES)))
ifeq ($(PLAT),linux)
# These have an engine, or a window layer that shows nothing, of their own in them. It goes before the one in the archives, which others there bring in.
$(filter $(OUT)/tests/shell/%,$(call tests,shell)): private LDFLAGS += -Wl,-z,muldefs
endif
# Programs are compiled and linked in two steps: in one, clang leaves a copy of all their debug information beside them.
# The end-to-end suite: areas are tests/suite/*.c, run.c runs them against the real browser, kit/ is what they share.
# make suite SUITE="forms tabs/pins 'forms/tab order'" runs these only, SUITE_JOBS says how many areas side by side, SUITE_ARGS=--once repeats no failure.
SUITE_JOBS ?= 4
SUITE_KIT  := $(patsubst %.c,$(OUT)/%.o,$(wildcard tests/suite/kit/*.c))
SUITE_RUN  := $(OUT)/tests/suite/run
SUITE_PROG := $(filter-out $(SUITE_RUN),$(patsubst %.c,$(OUT)/%,$(wildcard tests/suite/*.c)))
$(SUITE_RUN) $(SUITE_PROG): $(OUT)/%: $(OUT)/%.o $(SUITE_KIT) $(call libs,$(MAINLIBS)) $(OUT)/tests.list | $(CORE) langcheck
	$(call link,$< $(SUITE_KIT) $(call libs,$(MAINLIBS)) $(CORE) $(if $(CORE),-Wl$(comma)-rpath$(comma)@executable_path/../..))
.PHONY: suite
suite: $(OUT)/browser $(SUITE_RUN) $(SUITE_PROG)
	@$(SUITE_RUN) --browser=$(OUT)/browser --dir=$(BUILD)/suite-$(CFG) -j$(SUITE_JOBS) $(SUITE_ARGS) $(SUITE_PROG) $(if $(SUITE),-- $(SUITE))
# Generators (gen_*.c) and lint link base only (GENLIBS: what else one needs): they must run while the module that needs their output does not compile.
GENS := $(filter gen_% lint harden winres postinst,$(TOOLS))
$(GENS:%=$(OUT)/%$(EXE)): $(OUT)/%$(EXE): $(OUT)/tools/%.o $(OUT)/libbase.a | langcheck
	$(CC) $< $(GENLIBS) $(OUT)/libbase.a $(LDFLAGS) $(BASELIBS) -o $@
$(OUT)/gen_uca: GENLIBS := $(OUT)/libunicode.a
$(OUT)/gen_uca: $(OUT)/libunicode.a
WINRES := $(OUT)/src/shell/appicon.o $(patsubst %,$(OUT)/lib%.a,paint text image gfx num unicode)
$(OUT)/winres: GENLIBS := $(WINRES)
$(OUT)/winres: $(WINRES)
# Icon, version and manifest of the browser come from winres, which runs here and so is built for this system.
ifeq ($(OS),windows)
HERE := $(BUILD)/$(if $(filter-out mac,$(HOST_OS)),$(HOST_OS)-$(HOST_ARCH)/)release
RES  := $(OUT)/browser.res.o
$(RES): tools/winres.c src/shell/appicon.c src/shell/shell.h | langcheck
	@mkdir -p $(@D)
	$(MAKE) OS=$(HOST_OS) ARCH=$(HOST_ARCH) CFG=release $(HERE)/winres
	$(HERE)/winres $(OUT)
	$(TOOLBIN)/$(CPU)-w64-mingw32-windres -I $(OUT) $(OUT)/browser.rc $@
endif
# Programs that run confined take no frameworks, which look at the user's files before main, and no shared library, which would be refused. On macOS they are
# signed so that they cannot run code they wrote; the -jit copy may compile. A debug build has to load its sanitizers and is not signed. sandbox-probe itself
# is the ordinary process beside its children.
CHILDLIBS := $(if $(filter mac,$(OS)),$(SSL)/lib/libssl.a $(SSL)/lib/libcrypto.a -lm -lpthread -Wl$(comma)-dead_strip$(comma)-S -lsandbox,$(SSL)/lib/libssl.a $(SSL)/lib/libcrypto.a $(BASELIBS))
# The graphics chip has a program of its own, on macOS, Linux and Android.
GPUCHILD  := $(if $(filter mac linux android,$(OS)),$(OUT)/browser-child-gpu)
# So have the connections of a Net and what phones send, on macOS and Linux.
NETCHILD  := $(if $(filter mac linux android,$(OS)),$(OUT)/browser-child-net)
$(OUT)/browser-child-gpu: CHILDLIBS += $(if $(filter mac,$(OS)),-lobjc -framework CoreFoundation)
CONFINED  := $(OUT)/browser-child$(EXE) $(OUT)/browser-child-jit$(EXE) $(GPUCHILD) $(NETCHILD) $(OUT)/sandbox-probe$(EXE)
HARDEN    := $(if $(filter mac,$(OS)),$(OUT)/harden)
$(CONFINED): LDLIBS := $(CHILDLIBS)
# The renderer has the look of controls from the shell, and with it a window layer that it never calls. On Windows that is not even loaded.
$(OUT)/browser-child-jit$(EXE): LDLIBS += $(if $(filter android windows,$(OS)),$(SYSLIBS))
$(OUT)/browser-child-jit$(EXE): LDFLAGS += $(if $(filter windows,$(OS)),$(foreach d,gdi32 dwmapi imm32 uxtheme oleaut32 credui wtsapi32 shlwapi,-Wl$(comma)-Xlink=-delayload:$(d).dll))
# shell32 and ole32 need user32, which does not start in a process without win32k. A child calls none of these, so they are not loaded.
$(CONFINED) $(OUT)/tests/sandbox/test_start_win$(EXE): LDFLAGS += $(if $(filter windows,$(OS)),$(foreach d,user32 shell32 ole32 winhttp crypt32 userenv,-Wl$(comma)-Xlink=-delayload:$(d).dll) -ldelayimp)
$(CONFINED): $(OUT)/%$(EXE): $(OUT)/tools/%.o $(call libs,$(MODULES)) $(HARDEN) | langcheck
	$(call link,$< $(call libs,$(MODULES)))
	$(if $(findstring probe,$@),cp $@ $(@:$(EXE)=)-child$(EXE) && cp $@ $(@:$(EXE)=)-child-jit$(EXE)$(if $(GPUCHILD), && cp $@ $@-child-gpu)$(if $(NETCHILD), && cp $@ $@-child-net))
	$(if $(and $(HARDEN),$(filter release app train,$(CFG))),$(if $(findstring probe,$@),$(HARDEN) $@-child && $(HARDEN) $@-child-gpu && $(HARDEN) $@-child-net && $(HARDEN) $@-child-jit --jit,$(HARDEN) $@ $(if $(findstring jit,$@),--jit)))
$(foreach m,sandbox gpu engine net,test-$(m) tests-$(m)): | $(CONFINED) $(HARDEN)
$(OUT)/tests/shell/test_update_mac: | $(if $(filter mac,$(OS)),$(OUT)/release $(OUT)/bundle)
$(OUT)/tests/shell/test_pack_linux: | $(OUT)/pack_linux
$(OUT)/tests/shell/test_blocking $(OUT)/tests/shell/test_ranges $(OUT)/tests/shell/test_dev_far $(OUT)/tests/shell/test_dev_data $(OUT)/tests/shell/test_translate $(OUT)/tests/sandbox/test_network: | $(OUT)/browser-child$(EXE) $(OUT)/browser-child-jit$(EXE) $(NETCHILD)
# The browser stands alone, but for the program of its children. On Windows it opens no console; started from one it writes there.
$(OUT)/browser.exe: LDFLAGS += -mwindows
$(OUT)/browser$(EXE): | $(OUT)/browser-child$(EXE) $(OUT)/browser-child-jit$(EXE) $(GPUCHILD) $(NETCHILD)
$(OUT)/browser$(EXE): $(OUT)/tools/browser.o $(RES) $(call libs,$(MODULES)) $(SSL_LIB) | langcheck
	$(call link,$< $(RES) $(call libs,$(MODULES)))
$(patsubst %,$(OUT)/%$(EXE),$(filter-out browser browser-child browser-child-jit browser-child-gpu browser-child-net sandbox-probe $(GENS),$(TOOLS))): $(OUT)/%$(EXE): $(OUT)/tools/%.o $(call libs,$(MAINLIBS)) | $(CORE) langcheck
	$(call link,$< $(call libs,$(MAINLIBS)) $(CORE) $(if $(CORE),-Wl$(comma)-rpath$(comma)@executable_path))
$(TOOLS:%=tool-%): tool-%: $(OUT)/%$(EXE) | $(CORE) langcheck
# Readability rules of docs/CONTRACT.md. LINT_ARGS=--summary counts, --format also runs clang-format. Generated files are left to their generators.
CLANG_FORMAT ?= $(or $(shell command -v clang-format),/opt/homebrew/opt/llvm/bin/clang-format)
.PHONY: lint format
lint: $(OUT)/lint
	@$(OUT)/lint check $(LINT_ARGS)
format: $(OUT)/lint
	@test -f .clang-format
	@$(OUT)/lint files | xargs -P4 -n20 $(CLANG_FORMAT) -i
# Our OpenSSL for OS and ARCH: the official source, two files of it replaced by those of src/net/openssl that include them, and our Brotli decoder.
# Run it again after a change there. The library keeps the paths it is configured with, so none of them is a folder of whoever builds it.
SSL_SRC    ?= $(or $(patsubst %/Configure,%,$(firstword $(wildcard $(addsuffix /openssl-$(SSL_VERSION)-src/Configure,$(DL) ../../dl)))),$(DL)/openssl-$(SSL_VERSION)-src)
SSL_OBJ    := $(SSL)-$(if $(filter mac,$(OS)),for-$(OLDEST),obj)
SSL_TARGET := $(if $(filter mac,$(OS)),darwin64-$(ARCH)-cc,$(if $(filter windows,$(OS)),mingw$(ARCH:x86_64=64),$(if $(filter android,$(OS)),android-$(ARCH),linux-$(CPU))))
# What OpenSSL calls its objects: ours take the place of those with the same name in the archive.
SSL_O      := $(if $(filter windows,$(OS)),obj,o)
SSL_ENV    := env ANDROID_NDK_ROOT=$(abspath $(NDK)) PATH="$(if $(TOOLBIN),$(abspath $(TOOLBIN)):)$(PATH)"
SSL_FLAGS  := -std=gnu17 -O2 -fPIC -DNDEBUG -DOPENSSL_BUILDING_OPENSSL -ffile-prefix-map=$(SSL_SRC)/= $(if $(filter mac,$(OS)),-mmacosx-version-min=$(OLDEST)) $(if $(filter windows,$(OS)),-DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN) \
  -Wno-deprecated-declarations -I$(SSL_OBJ) -I$(SSL_OBJ)/include -I$(SSL_SRC) -I$(SSL_SRC)/include
$(SSL_SRC)/Configure:
	@mkdir -p $(SSL_SRC)
	curl -fsSL -o $(SSL_SRC)/openssl.tar.gz https://github.com/openssl/openssl/releases/download/openssl-$(SSL_VERSION)/openssl-$(SSL_VERSION).tar.gz
	echo "$(SSL_SHA256)  $(SSL_SRC)/openssl.tar.gz" | $(if $(shell command -v shasum),shasum -a 256,sha256sum) -c -
	tar xzf $(SSL_SRC)/openssl.tar.gz -C $(SSL_SRC) --strip-components 1
$(SSL_OBJ)/Makefile: | $(SSL_SRC)/Configure
	@mkdir -p $(SSL_OBJ)
	ln -sfn $(abspath src/net/openssl) $(SSL_OBJ)/brotli
	cd $(SSL_OBJ) && $(SSL_ENV) perl $(abspath $(SSL_SRC))/Configure $(SSL_TARGET) \
	  $(if $(filter windows,$(OS)),--cross-compile-prefix=$(CPU)-w64-mingw32-,$(if $(filter linux,$(OS)),CC="$(CC)")) $(if $(filter android,$(OS)),-D__ANDROID_API__=29) \
	  no-shared no-tests no-apps no-docs no-legacy no-module enable-brotli --with-brotli-include=brotli \
	  --prefix=/ --libdir=lib --openssldir=/nonexistent $(if $(filter mac,$(OS)),-mmacosx-version-min=$(OLDEST))
$(SSL_LIB):
	$(error $(SSL_LIB) is missing. Run `make openssl` once, with the same OS and ARCH)
openssl: $(SSL_OBJ)/Makefile
	+$(SSL_ENV) $(MAKE) -C $(SSL_OBJ) build_libs
	+$(SSL_ENV) $(MAKE) -C $(SSL_OBJ) install_dev DESTDIR=$(abspath $(SSL))
	@mkdir -p $(SSL_OBJ)/ours
	for f in hello:extensions alps:statem_clnt; do \
	  $(CC) $(SSL_FLAGS) -c src/net/openssl/$${f%:*}.c -o $(SSL_OBJ)/ours/libssl-lib-$${f#*:}.$(SSL_O) || exit 1; done
	$(AR) rs $(SSL)/lib/libssl.a $(SSL_OBJ)/ours/libssl-lib-extensions.$(SSL_O) $(SSL_OBJ)/ours/libssl-lib-statem_clnt.$(SSL_O)
ifeq ($(OS)-$(CFG),mac-release)
app: $(OUT)/bundle $(PROFILE)
	$(MAKE) CFG=app $(BUILD)/app/browser
	@$(OUT)/bundle $(BUNDLE_ARGS) $(BUILD)/app/browser $(BUILD)
# The order of functions in the program: those of a launch as they come, then those of the work, so that few pages of memory are read for it.
.PHONY: profile
profile: $(OUT)/train
	$(MAKE) CFG=train $(BUILD)/train/browser
	@rm -rf $(PROFILED) && mkdir -p $(PROFILED)
	$(OUT)/train $(BUILD)/train/browser $(PROFILED)
	cd $(PROFILED) && for k in launch work; do $(PROFDATA) merge -o $$k.profdata $$k-*.profraw && \
	  $(PROFDATA) order $$k.profdata | sed -nE 's/^([^#].*;)?([A-Za-z0-9_.]+)$$/_\2/p' || exit 1; done > app.order && \
	  $(PROFDATA) merge --sparse -o app.profdata launch.profdata work.profdata && rm launch* work* && rm -f default*
$(PROFILE):
	$(MAKE) profile
else
app: $(OUT)/browser $(OUT)/bundle
	@$(OUT)/bundle $(BUNDLE_ARGS) $< $(BUILD)
endif
# The packages for Linux from PACK, which may be for another processor than this one, and with OS=windows the one for that.
PACK ?= $(OUT)/browser
STRIP ?= strip
ifeq ($(OS),windows)
package: $(OUT)/browser.exe
	$(MAKE) OS=$(HOST_OS) ARCH=$(HOST_ARCH) CFG=release tool-pack_zip
	@for f in browser browser-child; do $(TOOLBIN)/llvm-strip -o $(OUT)/packed-$$f.exe $(OUT)/$$f.exe || exit 1; done
	@$(HERE)/pack_zip $(OUT)/packed-browser.exe $(OUT)/packed-browser-child.exe $(BUILD)/dist
else
package: $(PACK) $(dir $(PACK))postinst $(OUT)/pack_linux
	@$(STRIP) -o $(OUT)/packed $< && $(STRIP) -o $(OUT)/packed-child $<-child && $(STRIP) -o $(OUT)/packed-child-jit $<-child-jit && $(STRIP) -o $(OUT)/packed-child-gpu $<-child-gpu && $(STRIP) -o $(OUT)/packed-child-net $<-child-net && $(STRIP) -o $(OUT)/packed-postinst $(dir $<)postinst && $(OUT)/pack_linux $(OUT)/packed $(OUT)/packed-child $(OUT)/packed-child-jit $(OUT)/packed-child-gpu $(OUT)/packed-child-net $(OUT)/packed-postinst $(BUILD)/dist
endif
# The app for Android: the browser as a library, which the system's own NativeActivity starts, and the programs of its children under names that are
# unpacked with the libraries. APK_KEY is the key it is signed with; a new one is made where there is none, and updates have to have the same.
ifeq ($(OS),android)
APK_KEY ?= $(BUILD)/android.pem
$(OUT)/libgigabrowse.so: $(call objs,shell) $(call libs,$(MODULES)) $(SSL_LIB) | langcheck
	$(call link,-shared -Wl$(comma)-soname$(comma)$(@F) -Wl$(comma)--no-undefined -Wl$(comma)--gc-sections -Wl$(comma)-u$(comma)ANativeActivity_onCreate $(call libs,$(MODULES)))
.PHONY: apk
apk: $(OUT)/libgigabrowse.so $(OUT)/browser-child $(OUT)/browser-child-jit $(OUT)/browser-child-gpu $(OUT)/browser-child-net
	$(MAKE) OS=$(HOST_OS) ARCH=$(HOST_ARCH) CFG=release tool-pack_apk
	@$(TOOLBIN)/llvm-strip -o $(OUT)/packed.so $(OUT)/libgigabrowse.so && $(TOOLBIN)/llvm-strip -o $(OUT)/packed-child $(OUT)/browser-child && $(TOOLBIN)/llvm-strip -o $(OUT)/packed-child-jit $(OUT)/browser-child-jit && $(TOOLBIN)/llvm-strip -o $(OUT)/packed-child-gpu $(OUT)/browser-child-gpu && $(TOOLBIN)/llvm-strip -o $(OUT)/packed-child-net $(OUT)/browser-child-net
	@$(BUILD)/$(if $(filter-out mac,$(HOST_OS)),$(HOST_OS)-$(HOST_ARCH)/)release/pack_apk $(OUT)/packed.so $(OUT)/packed-child $(OUT)/packed-child-jit $(OUT)/packed-child-gpu $(OUT)/packed-child-net $(APK_KEY) $(BUILD)/dist
endif
clean:
	rm -rf $(BUILD)/release $(BUILD)/debug $(BUILD)/app $(BUILD)/train
prune:
	rm -rf $(filter-out build/release/% build/debug/%,$(wildcard build/*/release build/*/debug))
-include $(shell find $(OUT) -name '*.d' 2>/dev/null)
