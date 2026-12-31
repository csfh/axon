# xo build.
#
#   make         release build: build/xo and build/runtime/axon_rt.o
#   make debug   ASan/UBSan build: build/debug/xo and build/runtime/axon_rt.o
#   make test        build and run tests/unit/**/*.c, CLI/cache/watch tests, and
#                    tests/golden/*.sh, in parallel
#   make bench       build release Axon and run benchmarks/run.py
#   make bench-check build and verify stdout parity across all benchmarks
#   make bench-http  compare http.serve with other web servers (benchmarks/run_http.py)
#   make clean       remove build/
#
# Release, debug, and test-hooked objects live in separate trees (build/obj,
# build/debug/obj, and build/debug/test_obj) so switching targets never mixes
# unsanitized, sanitized, and -DAXON_TEST objects.

CC          ?= cc
LLVM_CONFIG ?= llvm-config

CFLAGS ?= -O2
# `override` keeps required flags even when the user passes variables on the
# command line (e.g. `make CFLAGS=-O3`).
override CFLAGS   += -std=c23 -Wall -Wextra -Wpedantic -Werror
override CPPFLAGS += -Isrc -Iruntime -MD -MP

# `make clean` must work even without LLVM installed.
ifneq ($(MAKECMDGOALS),clean)
LLVM_VERSION := $(shell $(LLVM_CONFIG) --version)
ifneq ($(.SHELLSTATUS),0)
$(error $(LLVM_CONFIG) --version failed; install LLVM or set LLVM_CONFIG=/path/to/llvm-config)
endif
LLVM_CFLAGS := $(shell $(LLVM_CONFIG) --cflags)
ifneq ($(.SHELLSTATUS),0)
$(error $(LLVM_CONFIG) --cflags failed)
endif
LLVM_LDFLAGS := $(shell $(LLVM_CONFIG) --ldflags)
ifneq ($(.SHELLSTATUS),0)
$(error $(LLVM_CONFIG) --ldflags failed)
endif
LLVM_LIBS := $(shell $(LLVM_CONFIG) --libs core orcjit native)
ifneq ($(.SHELLSTATUS),0)
$(error $(LLVM_CONFIG) --libs failed)
endif
LLVM_SHARED_MODE := $(strip $(shell $(LLVM_CONFIG) --shared-mode))
ifneq ($(.SHELLSTATUS),0)
$(error $(LLVM_CONFIG) --shared-mode failed)
endif
LLVM_LIBDIR := $(strip $(shell $(LLVM_CONFIG) --libdir))
ifneq ($(.SHELLSTATUS),0)
$(error $(LLVM_CONFIG) --libdir failed)
endif
ifeq ($(LLVM_SHARED_MODE),shared)
ifeq ($(filter /usr/lib /usr/lib64,$(LLVM_LIBDIR)),)
LLVM_LDFLAGS += -Wl,-rpath,$(LLVM_LIBDIR)
endif
else ifeq ($(LLVM_SHARED_MODE),static)
LLVM_SYSLIBS := $(shell $(LLVM_CONFIG) --system-libs)
ifneq ($(.SHELLSTATUS),0)
$(error $(LLVM_CONFIG) --system-libs failed)
endif
LLVM_LIBS += $(LLVM_SYSLIBS) -lstdc++
endif
endif

override CPPFLAGS += $(LLVM_CFLAGS)
override LDFLAGS  += $(LLVM_LDFLAGS)
override LDLIBS   += $(LLVM_LIBS) -lm

DEBUG_FLAGS := -g -O0 -fsanitize=address,undefined -fno-sanitize-recover=undefined

BUILD     := build
RT_SRCS   := $(sort $(shell find runtime -name '*.c'))
RT_OBJ    := $(BUILD)/runtime/axon_rt.o
RT_PIC_OBJS := $(patsubst runtime/%.c,$(BUILD)/runtime/obj/%.o,$(RT_SRCS))
STD_SRCS  := $(sort $(shell find std -name '*.xo'))
SRCS      := $(sort $(shell find src -name '*.c'))
TEST_SRCS := $(sort $(shell find tests/unit -name '*.c'))

override CPPFLAGS += -DAXON_RUNTIME_OBJ=\"$(abspath $(RT_OBJ))\"

OBJS           := $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SRCS)) $(patsubst runtime/%.c,$(BUILD)/obj/runtime/%.o,$(RT_SRCS))
DEBUG_OBJS     := $(patsubst src/%.c,$(BUILD)/debug/obj/%.o,$(SRCS)) $(patsubst runtime/%.c,$(BUILD)/debug/obj/runtime/%.o,$(RT_SRCS))
# Everything except main.c, compiled with -DAXON_TEST and linked into test binaries.
TEST_LIB_OBJS  := $(patsubst src/%.c,$(BUILD)/debug/test_obj/%.o,$(filter-out src/main.c,$(SRCS))) $(patsubst runtime/%.c,$(BUILD)/debug/test_obj/runtime/%.o,$(RT_SRCS))
TEST_OBJS      := $(patsubst tests/unit/%.c,$(BUILD)/debug/tests/unit/%.o,$(TEST_SRCS))
TEST_BINS      := $(TEST_OBJS:.o=)

# The C library that tests call from Axon (tests/c), where pkg-config finds it.
TEST_C := $(BUILD)/tests/c/things.pc

RELEASE_FLAGS_STAMP := $(BUILD)/.flags
DEBUG_FLAGS_STAMP   := $(BUILD)/debug/.flags
TEST_FLAGS_STAMP    := $(BUILD)/debug/test_obj/.flags

FLAGS_STAMP_DATA = CC=$(CC) CPPFLAGS=$(CPPFLAGS) CFLAGS=$(CFLAGS) DEBUG_FLAGS=$(DEBUG_FLAGS) LDFLAGS=$(LDFLAGS) LDLIBS=$(LDLIBS) LLVM_VERSION=$(LLVM_VERSION) SRCS=$(SRCS) RT_SRCS=$(RT_SRCS)

# Everything under build/debug gets the sanitizer flags; test_obj also gets
# -DAXON_TEST so build/xo and build/debug/xo contain zero test-hook code.
# `private` stops flags from being inherited by prerequisites.
$(BUILD)/debug/%: private override CFLAGS += $(DEBUG_FLAGS)
$(BUILD)/debug/test_obj/%: private override CPPFLAGS += -DAXON_TEST

# Prevent `make -j clean all` from racing clean against build rules.
ifneq ($(filter clean,$(MAKECMDGOALS)),)
.NOTPARALLEL:
endif

.PHONY: all debug test bench bench-check bench-http clean FORCE
# Keep intermediate test objects around so dependency tracking can reuse them.
.SECONDARY: $(TEST_OBJS) $(TEST_LIB_OBJS)

all: $(BUILD)/xo $(RT_OBJ)

debug: $(BUILD)/debug/xo $(RT_OBJ)

# Standalone PIC runtime object linked into AOT executables by `xo build`
# (never built with sanitizers, even when invoked via build/debug/xo).
$(BUILD)/runtime/obj/%.o: runtime/%.c runtime/axon_rt.h Makefile $(RELEASE_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) -Iruntime -MD -MP $(CFLAGS) -fPIC -c $< -o $@

$(RT_OBJ): $(RT_PIC_OBJS) Makefile $(RELEASE_FLAGS_STAMP)
	@mkdir -p $(@D)
	ld -r -o $@ $(RT_PIC_OBJS)

$(BUILD)/obj/runtime/%.o: runtime/%.c runtime/axon_rt.h Makefile $(RELEASE_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) -Iruntime -MD -MP $(CFLAGS) -c $< -o $@

$(BUILD)/debug/obj/runtime/%.o: runtime/%.c runtime/axon_rt.h Makefile $(DEBUG_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) -Iruntime -MD -MP $(CFLAGS) -c $< -o $@

$(BUILD)/debug/test_obj/runtime/%.o: runtime/%.c runtime/axon_rt.h Makefile $(TEST_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) -Iruntime -MD -MP $(CFLAGS) -c $< -o $@

$(RELEASE_FLAGS_STAMP) $(DEBUG_FLAGS_STAMP) $(TEST_FLAGS_STAMP): FORCE
	@mkdir -p $(@D)
	@printf '%s\n' '$(subst ','\'',$(FLAGS_STAMP_DATA))' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

# Where that is possible, the release build only loads LLVM when it needs it (src/llvmgen/lazy).
ifeq ($(LLVM_SHARED_MODE) $(shell uname -sm),shared Linux x86_64)
LLVM_STUBS := $(BUILD)/obj/llvm_stubs.o
$(BUILD)/xo: private override LDLIBS := -lm

$(LLVM_STUBS): src/llvmgen/lazy/stubs.sh $(OBJS)
	src/llvmgen/lazy/stubs.sh "$(firstword $(shell $(LLVM_CONFIG) --libfiles))" $(OBJS) > $(@:.o=.s)
	$(CC) -c $(@:.o=.s) -o $@
endif

$(BUILD)/xo: $(OBJS) $(LLVM_STUBS) Makefile $(RELEASE_FLAGS_STAMP)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter-out Makefile %/.flags,$^) $(LDLIBS)

$(BUILD)/debug/xo: $(DEBUG_OBJS) Makefile $(DEBUG_FLAGS_STAMP)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter-out Makefile %/.flags,$^) $(LDLIBS)

$(BUILD)/obj/%.o: src/%.c Makefile $(RELEASE_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/obj/modules/std_embed.o $(BUILD)/debug/obj/modules/std_embed.o $(BUILD)/debug/test_obj/modules/std_embed.o: $(STD_SRCS)

$(BUILD)/debug/obj/%.o: src/%.c Makefile $(DEBUG_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/debug/test_obj/%.o: src/%.c Makefile $(TEST_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/debug/tests/unit/%.o: tests/unit/%.c Makefile $(DEBUG_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) -Itests $(CFLAGS) -c $< -o $@

$(TEST_BINS): $(BUILD)/debug/tests/unit/%: $(BUILD)/debug/tests/unit/%.o $(TEST_LIB_OBJS) Makefile $(DEBUG_FLAGS_STAMP) $(TEST_FLAGS_STAMP)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(filter-out Makefile %/.flags,$^) $(LDLIBS)

$(TEST_C): tests/c/things.c tests/c/things.h tests/c/things.pc.in Makefile $(RELEASE_FLAGS_STAMP)
	@mkdir -p $(@D)/include
	$(CC) $(CFLAGS) -shared -fPIC -o $(@D)/libthings.so tests/c/things.c
	cp tests/c/things.h $(@D)/include/
	sed 's|@DIR@|$(abspath $(@D))|' tests/c/things.pc.in > $@

# Runs every unit-test binary, the CLI/cache/watch tests, and the golden
# test suites (tests/golden/*.sh), all at once (tests/run_suites.sh),
# then prints each suite's output in this order. Golden tests use the
# sanitized binary; `xo verify` is tested on the release one too.
test: $(TEST_BINS) $(BUILD)/debug/xo $(BUILD)/xo $(RT_OBJ) $(TEST_C)
	@PKG_CONFIG_PATH=$(abspath $(BUILD)/tests/c) ./tests/run_suites.sh $(TEST_BINS) \
		'./tests/cli.sh $(BUILD)/debug/xo' \
		'./tests/cache.sh $(BUILD)/debug/xo' \
		'./tests/watch.sh $(BUILD)/debug/xo' \
		'./tests/c.sh $(BUILD)/debug/xo' \
		'./tests/mem_limit.sh $(BUILD)/debug/xo $(BUILD)/xo' \
		'./tests/verify.sh $(BUILD)/debug/xo' \
		'./tests/verify.sh $(BUILD)/xo' \
		'./tests/bench.sh $(BUILD)/xo' \
		'./tests/https.sh $(BUILD)/debug/xo' \
		'./tests/serve.sh $(BUILD)/debug/xo' \
		'./tests/ripgrep.sh $(BUILD)/debug/xo' \
		'./tests/lsp.py $(BUILD)/debug/xo' \
		'./tests/golden/lex.sh $(BUILD)/debug/xo' \
		'./tests/golden/parse.sh $(BUILD)/debug/xo' \
		'./tests/golden/fmt.sh $(BUILD)/debug/xo' \
		'./tests/golden/check.sh $(BUILD)/debug/xo' \
		'./tests/golden/ir.sh $(BUILD)/debug/xo' \
		'./tests/golden/run.sh $(BUILD)/debug/xo' \
		'./tests/golden/cli.sh $(BUILD)/debug/xo' \
		'./tests/golden/build.sh $(BUILD)/debug/xo'

bench: $(BUILD)/xo $(RT_OBJ)
	python3 benchmarks/run.py

bench-check: $(BUILD)/xo $(RT_OBJ)
	python3 benchmarks/run.py --check-only

bench-http: $(BUILD)/xo $(RT_OBJ)
	python3 benchmarks/run_http.py

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d) $(DEBUG_OBJS:.o=.d) $(TEST_LIB_OBJS:.o=.d) $(TEST_OBJS:.o=.d) $(RT_PIC_OBJS:.o=.d)
