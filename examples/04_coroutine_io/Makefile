CXX := g++
MODE ?= release
CXXFLAGS += -std=c++20 -Wall -Wextra -Wpedantic -MMD -MP
CPPFLAGS += -Iinclude
LDLIBS += -luring
FLAGS_release := -O3 -DNDEBUG
FLAGS_debug := -g -O0
FLAGS_asan := -g -O1 -fsanitize=address -fno-omit-frame-pointer
FLAGS_ubsan := -g -O1 -fsanitize=undefined -fno-sanitize-recover=undefined
CXXFLAGS += $(FLAGS_$(MODE))

build := build/$(MODE)
sources := src/runtime/awaitable.cpp src/io/tcp_listener.cpp
objects := $(sources:%.cpp=$(build)/%.o)
library := $(build)/libio_uring_async.a
server := $(build)/echo_server
test_names := test_build test_task test_io_uring test_library
binaries := $(addprefix $(build)/tests/,$(test_names))

.PHONY: all release debug asan ubsan examples tests test clean valgrind install uninstall help format
all: examples
$(MODE): examples
$(filter-out $(MODE),release debug asan ubsan):
	$(MAKE) MODE=$@ examples

examples: $(server)
	cp $< examples/echo_server

$(library): $(objects)
	$(AR) rcs $@ $^

$(build)/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(server): examples/echo_server.cpp $(library)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $< $(library) $(LDFLAGS) $(LDLIBS) -o $@

$(build)/tests/%: %.cpp $(library)
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -UNDEBUG $< $(library) $(LDFLAGS) $(LDLIBS) -o $@

tests: $(binaries)
test: $(server) tests
	@passed=0; skipped=0; for test in $(binaries); do \
		echo "Running $$test"; "$$test"; status=$$?; \
		case $$status in 0) passed=$$((passed+1));; 77) skipped=$$((skipped+1));; *) exit $$status;; esac; \
	done; echo "$$passed passed, $$skipped skipped"

-include $(objects:.o=.d) $(server).d $(addsuffix .d,$(binaries))

clean:
	$(RM) -r build examples/echo_server valgrind.log
valgrind: debug
	valgrind --leak-check=full --log-file=valgrind.log examples/echo_server
install: release
	install -d /usr/local/include/io_uring_async /usr/local/lib
	cp -r include/io_uring_async/. /usr/local/include/io_uring_async/
	install -m 644 build/release/libio_uring_async.a /usr/local/lib/
uninstall:
	$(RM) -r /usr/local/include/io_uring_async /usr/local/lib/libio_uring_async.a
help:
	@echo "Build with make [release|debug|asan|ubsan]. Run make [MODE=...] test."
format:
	clang-format -i $$(find include src examples -name '*.cpp' -o -name '*.hpp') $(addsuffix .cpp,$(test_names))
