# Linux / POSIX build of the BSP decompiler.
#   make            -> bin/bsp_decompiler
# Requires: g++, boost_filesystem, zlib, lua 5.1 (headers + lib).

CXX      ?= g++
LUA_PKG  ?= $(shell pkg-config --exists lua-5.1 && echo lua-5.1 || echo lua5.1)
CXXFLAGS ?= -O2 -g
CXXFLAGS += -DRELEASE -IBSP/include $(shell pkg-config --cflags $(LUA_PKG))
LDLIBS   += -lboost_filesystem -lz $(shell pkg-config --libs $(LUA_PKG))

SRCS = $(wildcard src/*.cpp) BSP/src/bsp.cpp BSP/src/lumps.cpp
OBJS = $(patsubst %.cpp,build/%.o,$(SRCS))

bin/bsp_decompiler: $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDLIBS)

build/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c -o $@ $<

clean:
	rm -rf build bin/bsp_decompiler

-include $(OBJS:.o=.d)
.PHONY: clean
