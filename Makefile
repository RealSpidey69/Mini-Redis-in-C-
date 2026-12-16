CXX ?= g++
CXXFLAGS ?= -O2 -g
FLAGS = -std=c++17 -Wall -Wextra -Wpedantic
HEADERS = $(wildcard src/*.hpp)

all: build/mini-redis

build:
	mkdir -p build

build/mini-redis: src/main.cpp $(HEADERS) | build
	$(CXX) $(FLAGS) $(CXXFLAGS) src/main.cpp -o $@

ifdef GTEST_DIR
GTEST_FLAGS = -I$(GTEST_DIR)/include -I$(GTEST_DIR)
GTEST_LIBS = $(GTEST_DIR)/src/gtest-all.cc $(GTEST_DIR)/src/gtest_main.cc
else
GTEST_LIBS = -lgtest_main -lgtest
endif

build/unit: tests/unit.cpp $(HEADERS) | build
	$(CXX) $(FLAGS) $(CXXFLAGS) $(GTEST_FLAGS) -Isrc tests/unit.cpp $(GTEST_LIBS) -pthread -o $@

test: build/unit build/mini-redis
	./build/unit
	python3 tests/network.py ./build/mini-redis

.PHONY: all test
