# The stamp and FORCE helper rules below would otherwise become the default goal.
.DEFAULT_GOAL := terminal-rdp

CC ?= cc
PLATFORM ?= $(shell uname -s)

# Reported by `terminal-rdp version` and by /serverinfo. The release workflow passes
# VERSION from the tag; a local build derives it from git so no binary claims to be
# a release it is not.
GIT_VERSION := $(shell git describe --tags --always --dirty 2>/dev/null)
VERSION ?= $(if $(GIT_VERSION),$(GIT_VERSION),0.0.0-unknown)
# The leading v comes off the tag so a release build and a git describe build report
# the same string, whether the version came from the tag or was passed in.
VERSION := $(patsubst v%,%,$(VERSION))

# -std=c11 hides struct timespec and clock_gettime on macOS unless the Darwin
# extensions are requested.
OUR_CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror
LIBS := -lcurl -lz -framework CoreFoundation -framework Security -framework VideoToolbox \
        -framework CoreMedia -framework CoreVideo -framework Accelerate

VENDOR := vendor/moonlight-common-c
VENDOR_DEFINES := -DHAS_FCNTL=1 -DHAS_IOCTL=1 -DHAS_POLL=1 -DHAS_GETADDRINFO=1 \
                  -DHAS_GETNAMEINFO=1 -DHAS_INET_PTON=1 -DHAS_INET_NTOP=1 \
                  -DHAS_MSGHDR_FLAGS=1 -DHAS_SOCKLEN_T=1
# Only Limelight.h is needed here. The full vendor include set is for the vendor
# build: enet/include/enet contains its own time.h, which would shadow <time.h>.
# enet's headers live one level up from src, so <enet/enet.h> resolves without putting
# enet's own time.h in front of the system header.
ENET_INCLUDES := -I$(VENDOR)/enet/include
OUR_INCLUDES := -I$(VENDOR)/src $(ENET_INCLUDES)
# enet/include/enet is deliberately absent: it holds enet's own time.h, which
# would shadow <time.h> for every file that includes it.
VENDOR_INCLUDES := -I$(VENDOR)/src -I$(VENDOR)/nanors -I$(VENDOR)/nanors/deps/obl \
                   -I$(VENDOR)/enet/include
# Third-party code: warnings are not our business, but errors still matter. Vendor
# sources want GNU extensions, so the platform define is the same one a plain build
# would get rather than our stricter one.
ifeq ($(PLATFORM),Linux)
VENDOR_PLATFORM_DEFINES := -D_DEFAULT_SOURCE
else
VENDOR_PLATFORM_DEFINES := -D_DARWIN_C_SOURCE
endif
VENDOR_CFLAGS := -std=gnu11 -O2 -w $(VENDOR_PLATFORM_DEFINES) $(VENDOR_DEFINES) $(VENDOR_INCLUDES)

# Serving is portable; the terminal client needs VideoToolbox, vImage and
# CommonCrypto, so Linux builds the serve half only.
SERVE_SOURCES := src/main.c src/log.c src/memory.c src/version.c src/server_core.c \
                 src/server_identity.c src/http_server.c src/transport.c src/transport_plain.c \
                 src/transport_openssl.c src/paths.c src/rtsp.c src/rtsp_server.c src/video_packet.c \
                 src/video_sender.c src/test_pattern.c src/control_stream.c
CLIENT_SOURCES := src/http.c src/moonlight_import.c src/sunshine.c src/platform_crypto_apple.c \
                  src/stream.c src/decoder.c src/presenter.c src/terminal_input.c

ifeq ($(PLATFORM),Linux)
OUR_SOURCES := $(SERVE_SOURCES)
# A strict -std=c11 hides the POSIX declarations glibc keeps behind feature
# macros, the same way macOS needs _DARWIN_C_SOURCE.
OUR_CFLAGS += -DTERMINAL_RDP_SERVE_ONLY -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
LIBS := -lssl -lcrypto
TEST_LIBS := -lcurl
else
OUR_SOURCES := $(SERVE_SOURCES) $(CLIENT_SOURCES)
OUR_CFLAGS += -D_DARWIN_C_SOURCE
LIBS := -lcurl -lz -framework CoreFoundation -framework Security -framework VideoToolbox \
        -framework CoreMedia -framework CoreVideo -framework Accelerate
TEST_LIBS := -lcurl -lz -framework CoreFoundation -framework Security
endif
OUR_OBJECTS := $(OUR_SOURCES:%.c=build/%.o)

# The define is a C string literal, so both quoting layers are needed: make keeps
# the single quotes, the shell turns them into the literal double quotes.
OUR_CFLAGS += -DTERMINAL_RDP_VERSION='"$(VERSION)"'

# The version arrives as a compiler flag, which make cannot track, and a stale one
# would mislabel a release. Staleness cannot carry it either: GNU make 3.81, which
# macOS ships, compares timestamps too coarsely to see a rebuild in the same second.
# So version.o is recompiled and the binary is relinked on every run. That costs about
# half a second.
.PHONY: terminal-rdp FORCE
FORCE:
build/src/version.o: FORCE

# PlatformCrypto.c is excluded: src/platform_crypto_apple.c implements the same
# symbols on CommonCrypto instead of OpenSSL/MbedTLS.
# ENet carries the control channel, so the serve build needs it on every platform.
ENET_SOURCES := $(filter-out $(VENDOR)/enet/win32.c,$(wildcard $(VENDOR)/enet/*.c))

ifeq ($(PLATFORM),Linux)
VENDOR_SOURCES := $(ENET_SOURCES)
else
VENDOR_SOURCES := $(filter-out $(VENDOR)/src/PlatformCrypto.c,$(wildcard $(VENDOR)/src/*.c)) \
                  $(VENDOR)/nanors/rs.c \
                  $(VENDOR)/nanors/deps/obl/oblas_common.c \
                  $(VENDOR)/nanors/deps/obl/oblas_lite.c \
                  $(ENET_SOURCES)
endif
VENDOR_OBJECTS := $(VENDOR_SOURCES:%.c=build/%.o)

OBJECTS := $(OUR_OBJECTS) $(VENDOR_OBJECTS)
DEPENDENCIES := $(OBJECTS:.o=.d)

terminal-rdp: $(OBJECTS)
	$(CC) $(OUR_CFLAGS) -o $@ $(OBJECTS) $(LIBS)

build/src/%.o: src/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -MMD -MP -c -o $@ $<

build/vendor/%.o: vendor/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(VENDOR_CFLAGS) -MMD -MP -c -o $@ $<

DECODER_LIBS := -framework VideoToolbox -framework CoreMedia -framework CoreVideo \
                -framework CoreFoundation

ifeq ($(PLATFORM),Linux)
# The client suites need VideoToolbox and CommonCrypto, so Linux runs the protocol
# suites only.
test: tests/server_core tests/http_server tests/video_packet
	./tests/server_core
	./tests/http_server
	./tests/video_packet
else
test: tests/crypto_vectors tests/decode_roundtrip tests/terminal_input_keys tests/server_core \
      tests/http_server tests/video_packet
	./tests/crypto_vectors
	./tests/decode_roundtrip
	./tests/terminal_input_keys
	./tests/server_core
	./tests/http_server
	./tests/video_packet
endif

tests/crypto_vectors: tests/crypto_vectors.c src/platform_crypto_apple.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -o $@ $^ -framework Security

tests/decode_roundtrip: tests/decode_roundtrip.c src/decoder.c src/log.c src/paths.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $^ $(DECODER_LIBS)

tests/terminal_input_keys: tests/terminal_input_keys.c src/terminal_input.c src/log.c src/paths.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $^

# The server tests parse their own replies with the client's helpers, so http.c
# (and libcurl) is linked in on purpose.
tests/server_core: tests/server_core.c tests/fixtures.h src/server_core.c src/http.c src/log.c src/paths.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^) $(TEST_LIBS)

tests/http_server: tests/http_server.c tests/fixtures.h src/http_server.c src/server_core.c src/log.c src/paths.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^)

tests/video_packet: tests/video_packet.c src/video_packet.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^)

clean:
	rm -rf build terminal-rdp tests/crypto_vectors tests/decode_roundtrip tests/terminal_input_keys \
	       tests/server_core tests/http_server tests/video_packet

.PHONY: clean test

-include $(DEPENDENCIES)
