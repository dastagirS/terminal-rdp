CC ?= cc
PLATFORM ?= $(shell uname -s)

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
OUR_INCLUDES := -I$(VENDOR)/src
# enet/include/enet is deliberately absent: it holds enet's own time.h, which
# would shadow <time.h> for every file that includes it.
VENDOR_INCLUDES := -I$(VENDOR)/src -I$(VENDOR)/nanors -I$(VENDOR)/nanors/deps/obl \
                   -I$(VENDOR)/enet/include
# Third-party code: warnings are not our business, but errors still matter.
VENDOR_CFLAGS := -std=gnu11 -O2 -w -D_DARWIN_C_SOURCE $(VENDOR_DEFINES) $(VENDOR_INCLUDES)

# Serving is portable; the terminal client needs VideoToolbox, vImage and
# CommonCrypto, so Linux builds the serve half only.
SERVE_SOURCES := src/main.c src/log.c src/memory.c src/server_core.c src/server_identity.c \
                 src/http_server.c src/transport.c src/transport_plain.c src/transport_openssl.c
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

# PlatformCrypto.c is excluded: src/platform_crypto_apple.c implements the same
# symbols on CommonCrypto instead of OpenSSL/MbedTLS.
ifeq ($(PLATFORM),Linux)
VENDOR_SOURCES :=
else
VENDOR_SOURCES := $(filter-out $(VENDOR)/src/PlatformCrypto.c,$(wildcard $(VENDOR)/src/*.c)) \
                  $(VENDOR)/nanors/rs.c \
                  $(VENDOR)/nanors/deps/obl/oblas_common.c \
                  $(VENDOR)/nanors/deps/obl/oblas_lite.c \
                  $(filter-out $(VENDOR)/enet/win32.c,$(wildcard $(VENDOR)/enet/*.c))
endif
VENDOR_OBJECTS := $(VENDOR_SOURCES:%.c=build/%.o)

OBJECTS := $(OUR_OBJECTS) $(VENDOR_OBJECTS)
DEPENDENCIES := $(OBJECTS:.o=.d)

terminal-rdp: $(OBJECTS)
	$(CC) $(OUR_CFLAGS) -o $@ $(OBJECTS) $(LIBS)

build/src/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -MMD -MP -c -o $@ $<

build/vendor/%.o: vendor/%.c
	@mkdir -p $(dir $@)
	$(CC) $(VENDOR_CFLAGS) -MMD -MP -c -o $@ $<

DECODER_LIBS := -framework VideoToolbox -framework CoreMedia -framework CoreVideo \
                -framework CoreFoundation

ifeq ($(PLATFORM),Linux)
# The client suites need VideoToolbox and CommonCrypto, so Linux runs the protocol
# suites only.
test: tests/server_core tests/http_server
	./tests/server_core
	./tests/http_server
else
test: tests/crypto_vectors tests/decode_roundtrip tests/terminal_input_keys tests/server_core \
      tests/http_server
	./tests/crypto_vectors
	./tests/decode_roundtrip
	./tests/terminal_input_keys
	./tests/server_core
	./tests/http_server
endif

tests/crypto_vectors: tests/crypto_vectors.c src/platform_crypto_apple.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -o $@ $^ -framework Security

tests/decode_roundtrip: tests/decode_roundtrip.c src/decoder.c src/log.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $^ $(DECODER_LIBS)

tests/terminal_input_keys: tests/terminal_input_keys.c src/terminal_input.c src/log.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $^

# The server tests parse their own replies with the client's helpers, so http.c
# (and libcurl) is linked in on purpose.
tests/server_core: tests/server_core.c tests/fixtures.h src/server_core.c src/http.c src/log.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^) $(TEST_LIBS)

tests/http_server: tests/http_server.c tests/fixtures.h src/http_server.c src/server_core.c src/log.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^)

clean:
	rm -rf build terminal-rdp tests/crypto_vectors tests/decode_roundtrip tests/terminal_input_keys \
	       tests/server_core tests/http_server

.PHONY: clean test

-include $(DEPENDENCIES)
