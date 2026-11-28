CC ?= cc

# -std=c11 hides struct timespec and clock_gettime on macOS unless the Darwin
# extensions are requested.
OUR_CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -D_DARWIN_C_SOURCE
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

OUR_SOURCES := src/main.c src/http.c src/moonlight_import.c src/sunshine.c \
               src/platform_crypto_apple.c src/stream.c src/decoder.c src/presenter.c \
               src/log.c src/memory.c src/terminal_input.c
OUR_OBJECTS := $(OUR_SOURCES:%.c=build/%.o)

# PlatformCrypto.c is excluded: src/platform_crypto_apple.c implements the same
# symbols on CommonCrypto instead of OpenSSL/MbedTLS.
VENDOR_SOURCES := $(filter-out $(VENDOR)/src/PlatformCrypto.c,$(wildcard $(VENDOR)/src/*.c)) \
                  $(VENDOR)/nanors/rs.c \
                  $(VENDOR)/nanors/deps/obl/oblas_common.c \
                  $(VENDOR)/nanors/deps/obl/oblas_lite.c \
                  $(filter-out $(VENDOR)/enet/win32.c,$(wildcard $(VENDOR)/enet/*.c))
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

test: tests/crypto_vectors tests/decode_roundtrip tests/terminal_input_keys
	./tests/crypto_vectors
	./tests/decode_roundtrip
	./tests/terminal_input_keys

tests/crypto_vectors: tests/crypto_vectors.c src/platform_crypto_apple.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -o $@ $^ -framework Security

tests/decode_roundtrip: tests/decode_roundtrip.c src/decoder.c src/log.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $^ $(DECODER_LIBS)

tests/terminal_input_keys: tests/terminal_input_keys.c src/terminal_input.c src/log.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $^

clean:
	rm -rf build terminal-rdp tests/crypto_vectors tests/decode_roundtrip tests/terminal_input_keys

.PHONY: clean test

-include $(DEPENDENCIES)
