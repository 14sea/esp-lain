# Build the sal interpreter on the host and run tests
#   make          build build/sal
#   make test     run all tests under tests/ (normal + GC on every instruction + address/undefined behavior checks)
#   make clean

SAL  := ../components/sal
SRCS := $(wildcard $(SAL)/src/*.c) main.c
HDRS := $(wildcard $(SAL)/src/*.h) $(SAL)/include/sal.h
CFLAGS := -std=c99 -O2 -g -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion -I$(SAL)/include

all: build/sal

build/sal: $(SRCS) $(HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRCS) -lm

# Checked build: out-of-bounds access, use after free, undefined behavior
build/sal-san: $(SRCS) $(HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -o $@ $(SRCS) -lm

LIBSRCS := $(wildcard $(SAL)/src/*.c)

build/api_test: $(LIBSRCS) $(HDRS) ../tests/api_test.c
	@mkdir -p build
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -o $@ $(LIBSRCS) ../tests/api_test.c -lm

AG := ../components/agent
AGSRCS := $(wildcard $(AG)/src/*.c)
AGHDRS := $(wildcard $(AG)/src/*.h) $(AG)/include/agent.h
AGFLAGS := $(CFLAGS) -I$(AG)/include

# Offline tests of the harness (fake transport, no network)
build/agent_test: $(LIBSRCS) $(HDRS) $(AGSRCS) $(AGHDRS) ../tests/agent_test.c
	@mkdir -p build
	$(CC) $(AGFLAGS) -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -o $@ $(LIBSRCS) $(AGSRCS) ../tests/agent_test.c -lm

# Conversation program on the host: really connects to the API (needs OpenSSL development files)
build/agent: $(LIBSRCS) $(HDRS) $(AGSRCS) $(AGHDRS) agent_main.c
	@mkdir -p build
	$(CC) $(AGFLAGS) -D_POSIX_C_SOURCE=200809L -o $@ $(LIBSRCS) $(AGSRCS) agent_main.c -lssl -lcrypto -lm

# The HTTP response parser of the firmware: pure C, so its tests run here
FW := ../firmware/agent/main
build/httpc_test: $(FW)/httpc.c $(FW)/httpc.h ../tests/httpc_test.c
	@mkdir -p build
	$(CC) $(CFLAGS) -I$(FW) -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -o $@ $(FW)/httpc.c ../tests/httpc_test.c

test: build/sal build/sal-san build/api_test build/agent_test build/httpc_test
	@sh ../tests/run.sh
	@build/agent_test
	@build/httpc_test

clean:
	rm -rf build

.PHONY: all test clean
