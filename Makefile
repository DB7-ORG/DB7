ifeq ($(MAKELEVEL),0)
  MAKEFLAGS += -j$(shell nproc)
endif
# Quiet output by default; run `make V=1` to see full commands
ifeq ($(V),1)
  Q :=
else
  Q := @
endif
MAKEFLAGS += --no-print-directory


CXX = clang++-22
CC = gcc
BASE_CXXFLAGS = -std=c++20 -Iinclude -Isrc -march=native -Wall -Wextra \
        -Wno-unused-parameter -Wno-unused-but-set-variable -Wno-return-type
DEPFLAGS = -MMD -MP

# external libraries
PG_QUERY_DIR := include/third_party/libpg_query
PG_QUERY_LIB := $(PG_QUERY_DIR)/libpg_query.a
PG_QUERY_INC := -isystem $(PG_QUERY_DIR) \
                -isystem $(PG_QUERY_DIR)/src \
                -isystem $(PG_QUERY_DIR)/src/postgres/include

LDFLAGS = -lxxhash -lfmt -luring -ljemalloc -lutf8proc

# LLVM (TPDE takes llvm::Module as input, so we still need LLVM's headers + lib)
LLVM_CONFIG ?= llvm-config-22
LLVM_BINDIR := $(shell $(LLVM_CONFIG) --bindir)

# TPDE (git submodule). Built out-of-tree in obj/tpde so the submodule stays clean,
# shared by debug/release/asan builds.
TPDE_DIR   := include/third_party/tpde
TPDE_BUILD := obj/tpde
TPDE_STAMP := $(TPDE_BUILD)/.built

BASE_CXXFLAGS += -idirafter $(shell $(LLVM_CONFIG) --includedir) \
                 -isystem $(TPDE_DIR)/tpde-llvm/include
LDFLAGS += $(shell $(LLVM_CONFIG) --ldflags --link-shared --libs core) \
           -Wl,-rpath,$(shell $(LLVM_CONFIG) --libdir)

BUILD ?= release

ifeq ($(BUILD),debug)
    CXXFLAGS = $(BASE_CXXFLAGS) -g -O0 -DDB7DEBUG -fno-inline
    CCO3FLAGS = -g -O0 -DDB7DEBUG -fno-inline
    LTO_LDFLAGS =
else ifeq ($(BUILD),asan)
  SAN_FLAGS   = -fsanitize=address -fno-omit-frame-pointer # SAN_FLAGS   = -fsanitize=address,undefined -fno-omit-frame-pointer
  CXXFLAGS    = $(BASE_CXXFLAGS) -g -O1 -DDB7DEBUG $(SAN_FLAGS)
  CCO3FLAGS   = -g -O1 -DDB7DEBUG $(SAN_FLAGS)
  LDFLAGS    += $(SAN_FLAGS)
  LTO_LDFLAGS =
else
    CXXFLAGS = $(BASE_CXXFLAGS) -O2 -DNDB7DEBUG
    CCO3FLAGS = -O3 -DNDB7DEBUG
    # TODO commented out LTO for faster compilation when developing should uncomment later
    LTO_LDFLAGS = # -fuse-ld=lld -Wl,--thinlto-cache-dir=$(OBJ_DIR)/lto-cache
endif

# Separate output directories per build type, so debug and release never mix
BIN_DIR := bin/$(BUILD)
OBJ_DIR := obj/$(BUILD)
CACHE_OBJ_DIR := cache/$(BUILD)
TARGET := $(BIN_DIR)/app

# Auto-discover all .cpp files under src/
CXX_SRCS := $(shell find src -name '*.cpp' -not -path '*/third_party/*')
CXX_OBJS := $(patsubst src/%.cpp,$(OBJ_DIR)/%.o,$(CXX_SRCS))

# Auto-discover all .c files under src/ (e.g. roaring)
C_SRCS := $(shell find src -name '*.c' -not -path '*/third_party/*')
C_OBJS := $(patsubst src/%.c,$(CACHE_OBJ_DIR)/%.o,$(C_SRCS))

OBJS := $(CXX_OBJS) $(C_OBJS)
DEPS := $(OBJS:.o=.d)

PG_OBJS := $(OBJ_DIR)/parser/postgres_parser.o

all: $(TARGET)

# Generic C++ rule
$(OBJ_DIR)/%.o: src/%.cpp Makefile
	@mkdir -p $(dir $@)
	@echo "  $(CXX)   $<"
	$(Q)$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

# Generic C rule
$(CACHE_OBJ_DIR)/%.o: src/%.c Makefile
	@mkdir -p $(dir $@)
	@echo "  $(CC)    $<"
	$(Q)$(CC) $(CCO3FLAGS) $(DEPFLAGS) -march=native -c $< -o $@

# Postgres parser
$(PG_OBJS): CXXFLAGS += $(PG_QUERY_INC) -fno-strict-aliasing
$(PG_OBJS): $(PG_QUERY_LIB)
$(PG_QUERY_LIB):
	@echo "  BUILD libpg_query (this takes a few minutes)"
	$(Q)$(MAKE) -C $(PG_QUERY_DIR) build

# TPDE: configure + build once with CMake; the stamp file marks it as done.
# Uses LLVM 22's own clang so it matches the LLVM it links against.
$(TPDE_STAMP):
	@echo "  BUILD tpde (one-time, takes a while)"
	$(Q)cmake -S $(TPDE_DIR) -B $(TPDE_BUILD) -DCMAKE_BUILD_TYPE=Release \
	    -DCMAKE_C_COMPILER=$(LLVM_BINDIR)/clang \
	    -DCMAKE_CXX_COMPILER=$(LLVM_BINDIR)/clang++ \
	    -DLLVM_DIR=$(shell $(LLVM_CONFIG) --cmakedir) \
	    -DTPDE_INCLUDE_TESTS=OFF
	$(Q)cmake --build $(TPDE_BUILD) -j$(shell nproc)
	@touch $@

# All .a files TPDE produced. Lazy (=) on purpose: they only exist after the build.
TPDE_LIBS = $(shell find $(TPDE_BUILD) -name '*.a' 2>/dev/null)

# Build TPDE before compiling our sources (order-only: no rebuilds when it changes)
$(OBJS): | $(TPDE_STAMP)

# Link (TPDE libs before LDFLAGS, because they need libLLVM)
$(TARGET): $(OBJS) $(PG_QUERY_LIB) $(TPDE_STAMP)
	@mkdir -p $(dir $@)
	@echo "  LINK  $@"
	$(Q)$(CXX) $(CXXFLAGS) $(LTO_LDFLAGS) $(OBJS) $(PG_QUERY_LIB) \
	    -Wl,--start-group $(TPDE_LIBS) -Wl,--end-group -o $@ $(LDFLAGS)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -rf $(OBJ_DIR) $(BIN_DIR)

clean-force:
	rm -rf obj cache bin
	$(MAKE) -C $(PG_QUERY_DIR) clean

install:
	sudo apt install -y liburing-dev libxxhash-dev libfmt-dev build-essential libjemalloc-dev \
	libutf8proc-dev libgtest-dev lld cmake llvm-22-dev

format:
	find src include tests \( -name '*.cpp' -o -name '*.hpp' -o -name '*.h' \)  \
	-not -path '*/third_party/*' -print0 | xargs -0 clang-format -i

.PHONY: all clean clean-force run install test run-test clean-test format

# Header dependency tracking (must come after 'all' so it stays the default target)
-include $(DEPS)

include tests/tests.mk
include tbenchmarks/benchmarks.mk