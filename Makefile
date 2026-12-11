# Build of the BSP decompiler.
#   make            -> bin/bsp_decompiler            (Linux / POSIX)
#   make windows    -> bin/BSP Decompiler.exe        (64-bit Windows, cross-compiled with MinGW-w64)
# Requires: g++ (C++17), zlib, lua 5.1 (headers + lib).
# Windows: x86_64-w64-mingw32-g++ and MinGW zlib (Fedora: mingw64-gcc-c++ mingw64-zlib-static
# mingw64-winpthreads-static); Lua 5.1.5 is built from third_party/lua-5.1.5. The exe is
# linked statically: it needs no DLLs.

CXX      ?= g++
LUA_PKG  ?= $(shell pkg-config --exists lua-5.1 && echo lua-5.1 || echo lua5.1)
CXXFLAGS ?= -O2 -g
CXXFLAGS += -DRELEASE -IBSP/include $(shell pkg-config --cflags $(LUA_PKG))
LDLIBS   += -lz $(shell pkg-config --libs $(LUA_PKG))

SRCS = $(wildcard src/*.cpp) BSP/src/bsp.cpp BSP/src/lumps.cpp
OBJS = $(patsubst %.cpp,build/%.o,$(SRCS))

bin/bsp_decompiler: $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDLIBS)

build/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c -o $@ $<

# --- Windows (MinGW-w64 cross-compile) ---
WIN_PREFIX   ?= x86_64-w64-mingw32-
WIN_CXX      = $(WIN_PREFIX)g++
WIN_CC       = $(WIN_PREFIX)gcc
WIN_EXE      = build/win/bsp_decompiler.exe
LUA_DIR      = third_party/lua-5.1.5/src
LUA_SRCS     = $(filter-out $(LUA_DIR)/lua.c $(LUA_DIR)/luac.c $(LUA_DIR)/print.c,$(wildcard $(LUA_DIR)/*.c))
WIN_OBJS     = $(patsubst %.cpp,build/win/%.o,$(SRCS))
WIN_LUA_OBJS = $(patsubst %.c,build/win/%.o,$(LUA_SRCS))
WIN_CXXFLAGS = -O2 -DRELEASE -IBSP/include -I$(LUA_DIR)
WIN_LDFLAGS  = -static -static-libgcc -static-libstdc++ -s

windows: $(WIN_EXE)
	cp $(WIN_EXE) "bin/BSP Decompiler.exe"

$(WIN_EXE): $(WIN_OBJS) $(WIN_LUA_OBJS)
	$(WIN_CXX) $(WIN_CXXFLAGS) -o $@ $^ $(WIN_LDFLAGS) -lz

build/win/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(WIN_CXX) $(WIN_CXXFLAGS) -MMD -MP -c -o $@ $<

build/win/$(LUA_DIR)/%.o: $(LUA_DIR)/%.c
	@mkdir -p $(dir $@)
	$(WIN_CC) -O2 -c -o $@ $<

clean:
	rm -rf build bin/bsp_decompiler

-include $(OBJS:.o=.d) $(WIN_OBJS:.o=.d)
.PHONY: clean windows
