# asmwise — hand-crafted GNU Makefile (C++23, zero third-party deps)
CXX         ?= clang++
PYTHON      ?= python3
LLVM_CONFIG ?= llvm-config
BUILD       ?= debug
SANITIZE    ?= 0

BUILD_DIR := build/$(notdir $(CXX))-$(BUILD)$(if $(filter 1,$(SANITIZE)),-san,)
GEN_DIR   := build/gen
OBJ_DIR   := $(BUILD_DIR)/obj
BIN_DIR   := $(BUILD_DIR)/bin

LLVM_INC     := $(shell $(LLVM_CONFIG) --includedir 2>/dev/null)
LLVM_LIBDIR  := $(shell $(LLVM_CONFIG) --libdir 2>/dev/null)
LLVM_LIBS    := $(shell $(LLVM_CONFIG) --libs --link-shared 2>/dev/null || $(LLVM_CONFIG) --libs mc x86 aarch64 support targetparser binaryformat object --system-libs 2>/dev/null)
COMMA := ,
UNAME_S := $(shell uname -s 2>/dev/null || echo Unknown)
IS_WINDOWS := $(if $(findstring MINGW,$(UNAME_S))$(findstring MSYS,$(UNAME_S))$(findstring CYGWIN,$(UNAME_S)),1,0)
EXE_EXT    := $(if $(filter 1,$(IS_WINDOWS)),.exe,)
RPATH_FLAG := $(if $(filter Linux Darwin,$(UNAME_S)),-Wl$(COMMA)-rpath$(COMMA)$(LLVM_LIBDIR),)
# Use -idirafter (not -isystem) so MSYS2/Windows clang64/include never shadows libc++ <c++/v1/*> headers.
LLVM_CXXFLAGS := $(if $(LLVM_INC),-idirafter $(LLVM_INC) -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS -D__STDC_LIMIT_MACROS,)
LLVM_LDFLAGS  := $(if $(LLVM_LIBDIR),-L$(LLVM_LIBDIR) $(RPATH_FLAG),) $(LLVM_LIBS)

CXXFLAGS_COMMON := -std=c++23 -fno-exceptions -fno-rtti \
                   -Wall -Wextra -Werror -Wpedantic -Wconversion -Wno-sign-conversion \
                   -Isrc -I$(GEN_DIR) -I. $(LLVM_CXXFLAGS)

ifeq ($(filter clang%,$(notdir $(CXX))),)
    # GCC 13 emits false-positive -Wmaybe-uninitialized inside libstdc++ std::variant<std::string> at -O3
    CXXFLAGS_COMMON += -Wno-maybe-uninitialized
endif

ifeq ($(BUILD),release)
    CXXFLAGS_MODE := -O3 -DNDEBUG
else
    CXXFLAGS_MODE := -O0 -g3
endif

ifeq ($(SANITIZE),1)
    SAN_FLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer
else
    SAN_FLAGS :=
endif

CXXFLAGS := $(CXXFLAGS_COMMON) $(CXXFLAGS_MODE) $(SAN_FLAGS)
LDFLAGS  := $(SAN_FLAGS) $(LLVM_LDFLAGS)
DEPFLAGS  = -MMD -MP -MF $(@:.o=.d)

# Generated C++23 table headers (populated from spec/ + data/)
GEN_STAMP := $(GEN_DIR)/.codegen.stamp
SPEC_FILES := $(wildcard spec/*.toml)
DATA_FILES := $(wildcard data/*.toml data/*/*.toml data/*/*.csv)
CODEGEN_SCRIPTS := $(wildcard tools/codegen.py tools/gen_*.py)

# Library & driver sources (auto-discovered as milestones land)
LIB_SRCS := $(filter-out src/driver/main.cpp src/asm2aw/main.cpp,$(wildcard src/*/*.cpp src/*/*/*.cpp))
LIB_OBJS := $(patsubst src/%.cpp,$(OBJ_DIR)/src/%.o,$(LIB_SRCS))

DRIVER_SRC := $(wildcard src/driver/main.cpp)
DRIVER_OBJ := $(patsubst src/%.cpp,$(OBJ_DIR)/src/%.o,$(DRIVER_SRC))

ASM2AW_SRC := $(wildcard src/asm2aw/main.cpp)
ASM2AW_OBJ := $(patsubst src/%.cpp,$(OBJ_DIR)/src/%.o,$(ASM2AW_SRC))
ASM2AW_LIB_SRCS := $(filter-out src/asm2aw/main.cpp,$(wildcard src/asm2aw/*.cpp))
ASM2AW_LIB_OBJS := $(patsubst src/%.cpp,$(OBJ_DIR)/src/%.o,$(ASM2AW_LIB_SRCS))

UNIT_SRCS := $(wildcard tests/unit/*.cpp)
UNIT_OBJS := $(patsubst tests/%.cpp,$(OBJ_DIR)/tests/%.o,$(UNIT_SRCS))

UNIT_BIN   := $(BIN_DIR)/asmwise-unit$(EXE_EXT)
CLI_BIN    := $(BIN_DIR)/asmwise$(EXE_EXT)
ASM2AW_BIN := $(BIN_DIR)/asm2aw$(EXE_EXT)

ALL_DEPS := $(LIB_OBJS:.o=.d) $(DRIVER_OBJ:.o=.d) $(ASM2AW_OBJ:.o=.d) $(UNIT_OBJS:.o=.d)

.PHONY: all clean codegen test test-unit test-diag test-diff test-e2e test-coverage test-spec heavy-gate bench site-dev site-check site-build site-deploy-dry

all: codegen $(UNIT_BIN) $(if $(DRIVER_SRC),$(CLI_BIN),) $(if $(ASM2AW_SRC),$(ASM2AW_BIN),)

codegen: $(GEN_STAMP)

$(GEN_STAMP): $(SPEC_FILES) $(DATA_FILES) $(CODEGEN_SCRIPTS)
	@mkdir -p $(GEN_DIR)
	@if [ -f tools/codegen.py ]; then \
		$(PYTHON) tools/codegen.py --spec spec --data data --out $(GEN_DIR); \
	fi
	@touch $@

$(OBJ_DIR)/src/%.o: src/%.cpp $(GEN_STAMP)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(OBJ_DIR)/tests/%.o: tests/%.cpp $(GEN_STAMP)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(UNIT_BIN): $(LIB_OBJS) $(UNIT_OBJS)
	@mkdir -p $(dir $@)
	$(CXX) $^ $(LDFLAGS) -o $@

$(CLI_BIN): $(LIB_OBJS) $(DRIVER_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $^ $(LDFLAGS) -o $@
	@mkdir -p build
	@if [ "$(IS_WINDOWS)" = "1" ]; then \
		cp -f $@ build/asmwise$(EXE_EXT); \
	else \
		ln -sf $(patsubst build/%,%,$@) build/asmwise; \
	fi

$(ASM2AW_BIN): $(ASM2AW_LIB_OBJS) $(ASM2AW_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $^ $(SAN_FLAGS) -o $@
	@mkdir -p build
	@if [ "$(IS_WINDOWS)" = "1" ]; then \
		cp -f $@ build/asm2aw$(EXE_EXT); \
	else \
		ln -sf $(patsubst build/%,%,$@) build/asm2aw; \
	fi

test-unit: $(UNIT_BIN)
	$(UNIT_BIN)

test-diag: $(if $(DRIVER_SRC),$(CLI_BIN),)
	@if [ -f tools/run_diag_tests.py ] && [ -x "$(CLI_BIN)" ]; then \
		$(PYTHON) tools/run_diag_tests.py --bin $(CLI_BIN) --dir tests/diagnostics; \
	else \
		echo "[SKIP] test-diag (driver or suite not yet populated)"; \
	fi

test-diff: $(if $(DRIVER_SRC),$(CLI_BIN),)
	@if [ -f tools/diff_encode_test.py ] && [ -x "$(CLI_BIN)" ]; then \
		$(PYTHON) tools/diff_encode_test.py --bin $(CLI_BIN); \
	else \
		echo "[SKIP] test-diff (driver or differential oracle not yet populated)"; \
	fi

test-e2e: $(if $(DRIVER_SRC),$(CLI_BIN),)
	@if [ -f tools/run_e2e_tests.py ] && [ -x "$(CLI_BIN)" ]; then \
		$(PYTHON) tools/run_e2e_tests.py --bin $(CLI_BIN) --dir tests/e2e; \
	else \
		echo "[SKIP] test-e2e (driver or e2e suite not yet populated)"; \
	fi

test-coverage:
	@if [ -f tools/check_test_coverage.py ]; then \
		$(PYTHON) tools/check_test_coverage.py; \
	else \
		echo "[SKIP] test-coverage (feature matrix not yet populated)"; \
	fi

test-spec: $(if $(DRIVER_SRC),$(CLI_BIN),)
	@if [ -f tools/check_grammar.py ] && [ -x "$(CLI_BIN)" ]; then \
		$(PYTHON) tools/check_grammar.py --bin $(CLI_BIN); \
	fi
	@if [ -f tools/check_spec.py ]; then \
		$(PYTHON) tools/check_spec.py --check; \
	fi

test: test-unit test-diag test-diff test-e2e test-coverage test-spec

bench: $(CLI_BIN) $(ASM2AW_BIN)
	$(PYTHON) tools/bench.py --bin $(CLI_BIN) --asm2aw $(ASM2AW_BIN) --cxx $(CXX)

JOBS := $(shell nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)

heavy-gate:
	$(MAKE) -j$(JOBS) CXX=clang++ BUILD=debug SANITIZE=1 all test
	$(MAKE) -j$(JOBS) CXX=clang++ BUILD=release SANITIZE=0 all test
	$(MAKE) -j$(JOBS) CXX=g++ BUILD=debug SANITIZE=1 all test
	$(MAKE) -j$(JOBS) CXX=g++ BUILD=release SANITIZE=0 all test

clean:
	rm -rf build

site-dev:
	npm --prefix site run dev

site-check:
	npm --prefix site run check

site-build:
	npm --prefix site run build

site-deploy-dry:
	$(PYTHON) site/scripts/deploy.py --dry-run

-include $(ALL_DEPS)
