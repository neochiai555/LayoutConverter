# Build with GNU make (Linux) or mingw32-make (Windows, run from Git Bash / MSYS2).
#   make            -> build/cnabc(.exe) and build/tests(.exe)
#   make test       -> run unit + integration tests
#   make bench      -> run the multi-GB benchmark (see bench/bench.sh)
CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O2 -g0 -Wall -Wextra -Wno-unused-parameter
CPPFLAGS += -Isrc -MMD -MP
LDLIBS   := -lsqlite3

ifeq ($(OS),Windows_NT)
  EXE    := .exe
  LDLIBS += -lws2_32 -lpsapi
  LDFLAGS += -static-libgcc -static-libstdc++
else
  EXE    :=
  LDLIBS += -lpthread
endif

BUILD := build
LIB_SRC  := $(wildcard src/util/*.cpp src/layout/*.cpp src/model/*.cpp src/structure/*.cpp \
              src/checks/*.cpp src/pipeline/*.cpp src/formats/*.cpp src/gen/*.cpp src/engine/*.cpp \
              src/server/*.cpp)
CLI_SRC  := src/cli/main.cpp
TEST_SRC := $(wildcard tests/*.cpp)

LIB_OBJ  := $(LIB_SRC:%.cpp=$(BUILD)/%.o)
CLI_OBJ  := $(CLI_SRC:%.cpp=$(BUILD)/%.o)
TEST_OBJ := $(TEST_SRC:%.cpp=$(BUILD)/%.o)

LIB   := $(BUILD)/libcnabengine.a
CLI   := $(BUILD)/cnabc$(EXE)
TESTS := $(BUILD)/tests$(EXE)

.PHONY: all test bench clean lib
all: $(CLI) $(TESTS)
lib: $(LIB)

$(BUILD)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJ)
	@rm -f $@
	ar rcs $@ $^

$(CLI): $(CLI_OBJ) $(LIB)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(TESTS): $(TEST_OBJ) $(LIB)
	$(CXX) $(LDFLAGS) -o $@ $^ $(LDLIBS)

test: $(TESTS) $(CLI)
	./$(TESTS)

bench: $(CLI)
	bash bench/bench.sh

clean:
	rm -rf $(BUILD)

-include $(LIB_OBJ:.o=.d) $(CLI_OBJ:.o=.d) $(TEST_OBJ:.o=.d)
