CXX = g++
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -Wpedantic
BUILD = ../build
COMMON = main/disk.cpp main/format.cpp main/image_lock.cpp
HEADERS = main/disk.hpp main/format.hpp main/parameters.hpp main/image_lock.hpp

.PHONY: all test
all: $(BUILD)/mkfs $(BUILD)/shell

$(BUILD):
	mkdir -p $@

$(BUILD)/mkfs: main/mkfs.cpp $(COMMON) $(HEADERS) | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(filter %.cpp,$^) $(LDFLAGS) -o $@

$(BUILD)/shell: main/shell.cpp main/files.cpp main/directory.cpp main/storage.cpp $(COMMON) \
    main/files.hpp main/directory.hpp main/storage.hpp $(HEADERS) | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(filter %.cpp,$^) $(LDFLAGS) -o $@

test: all
	python3 -B -m unittest discover -s test -p 'test_*.py'
