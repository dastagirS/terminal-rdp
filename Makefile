.DEFAULT_GOAL := terminal-rdp

CC ?= cc
PLATFORM ?= $(shell uname -s)

GIT_VERSION := $(shell git describe --tags --always --dirty 2>/dev/null)
VERSION ?= $(if $(GIT_VERSION),$(GIT_VERSION),0.0.0-unknown)
VERSION := $(patsubst v%,%,$(VERSION))

OUR_CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror
LIBS := -lcurl -lz -framework CoreFoundation -framework Security -framework VideoToolbox \
        -framework CoreMedia -framework CoreVideo -framework Accelerate

VENDOR := vendor/moonlight-common-c
WAYLAND_PROTOCOL_DIR := protocol
VENDOR_DEFINES := -DHAS_FCNTL=1 -DHAS_IOCTL=1 -DHAS_POLL=1 -DHAS_GETADDRINFO=1 \
                  -DHAS_GETNAMEINFO=1 -DHAS_INET_PTON=1 -DHAS_INET_NTOP=1 \
                  -DHAS_MSGHDR_FLAGS=1 -DHAS_SOCKLEN_T=1
ENET_INCLUDES := -I$(VENDOR)/enet/include
NVENC_INCLUDES := -Ivendor/nv-codec-headers
build/src/encoder_nvenc.o: OUR_CFLAGS += $(NVENC_INCLUDES)
OUR_INCLUDES := -I$(VENDOR)/src $(ENET_INCLUDES)
VENDOR_INCLUDES := -I$(VENDOR)/src -I$(VENDOR)/nanors -I$(VENDOR)/nanors/deps/obl \
                   -I$(VENDOR)/enet/include
ifeq ($(PLATFORM),Linux)
VENDOR_PLATFORM_DEFINES := -D_DEFAULT_SOURCE
else
VENDOR_PLATFORM_DEFINES := -D_DARWIN_C_SOURCE
endif
VENDOR_CFLAGS := -std=gnu11 -O2 -w $(VENDOR_PLATFORM_DEFINES) $(VENDOR_DEFINES) $(VENDOR_INCLUDES)

SERVE_SOURCES := src/main.c src/log.c src/memory.c src/version.c src/server_core.c \
                 src/server_identity.c src/http_server.c src/transport.c src/transport_plain.c \
                 src/transport_openssl.c src/paths.c src/rtsp.c src/rtsp_server.c src/video_packet.c \
                 src/encoder.c src/scale.c src/progress.c src/update.c src/update_http.c src/input_event.c src/video_sender.c src/test_pattern.c src/control_stream.c src/control_crypto.c
CLIENT_SOURCES := src/http.c src/moonlight_import.c src/sunshine.c src/platform_crypto_apple.c \
                  src/stream.c src/decoder.c src/presenter.c src/terminal_input.c

WAYLAND_PROTOCOL_SOURCES := $(WAYLAND_PROTOCOL_DIR)/wlr-screencopy-protocol.c

$(WAYLAND_PROTOCOL_DIR)/wlr-screencopy-unstable-v1-client-protocol.h: vendor/wayland/wlr-screencopy-unstable-v1.xml
	mkdir -p $(WAYLAND_PROTOCOL_DIR)
	wayland-scanner client-header $< $@

$(WAYLAND_PROTOCOL_DIR)/wlr-screencopy-protocol.c: vendor/wayland/wlr-screencopy-unstable-v1.xml
	mkdir -p $(WAYLAND_PROTOCOL_DIR)
	wayland-scanner private-code $< $@

ifeq ($(PLATFORM),Linux)
OUR_SOURCES := $(SERVE_SOURCES) src/encoder_nvenc.c src/capture_wayland.c src/input_inject_uinput.c $(WAYLAND_PROTOCOL_SOURCES)
OUR_CFLAGS += -DTERMINAL_RDP_SERVE_ONLY -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
OUR_INCLUDES += -I$(WAYLAND_PROTOCOL_DIR)
LIBS := -lssl -lcrypto -ldl -lwayland-client
UPDATE_TEST_LIBS := -lcrypto -ldl
TEST_LIBS := -lcurl
else
OUR_SOURCES := $(SERVE_SOURCES) $(CLIENT_SOURCES) src/capture_none.c src/input_inject_none.c
OUR_CFLAGS += -D_DARWIN_C_SOURCE
LIBS := -lcurl -lz -framework CoreFoundation -framework Security -framework VideoToolbox \
        -framework CoreMedia -framework CoreVideo -framework Accelerate
UPDATE_TEST_LIBS := -framework CoreFoundation -framework Security
TEST_LIBS := -lcurl -lz -framework CoreFoundation -framework Security
endif
build/src/capture_wayland.o: $(WAYLAND_PROTOCOL_DIR)/wlr-screencopy-unstable-v1-client-protocol.h
OUR_OBJECTS := $(OUR_SOURCES:%.c=build/%.o)

OUR_CFLAGS += -DTERMINAL_RDP_VERSION='"$(VERSION)"'

.PHONY: terminal-rdp FORCE
FORCE:
build/src/version.o: FORCE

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

build/$(WAYLAND_PROTOCOL_DIR)/%.o: $(WAYLAND_PROTOCOL_DIR)/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -MMD -MP -c -o $@ $<

SENDER_TEST_LIBS := -lpthread

DECODER_LIBS := -framework VideoToolbox -framework CoreMedia -framework CoreVideo \
                -framework CoreFoundation

ifeq ($(PLATFORM),Linux)
test: tests/server_core tests/http_server tests/encoder tests/scale tests/update tests/video_packet \
      tests/video_sender tests/input_event
	./tests/server_core
	./tests/http_server
	./tests/encoder
	./tests/scale
	./tests/update
	./tests/video_packet
	./tests/video_sender
	./tests/input_event
else
test: tests/crypto_vectors tests/decode_roundtrip tests/terminal_input_keys tests/server_core \
      tests/http_server tests/encoder tests/scale tests/update tests/video_packet tests/video_sender tests/input_event
	./tests/crypto_vectors
	./tests/decode_roundtrip
	./tests/terminal_input_keys
	./tests/server_core
	./tests/http_server
	./tests/encoder
	./tests/scale
	./tests/update
	./tests/video_packet
	./tests/video_sender
	./tests/input_event
endif

tests/crypto_vectors: tests/crypto_vectors.c src/platform_crypto_apple.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -o $@ $^ -framework Security

tests/decode_roundtrip: tests/decode_roundtrip.c src/decoder.c src/log.c src/paths.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $^ $(DECODER_LIBS)

tests/terminal_input_keys: tests/terminal_input_keys.c src/terminal_input.c src/log.c src/paths.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $^

tests/server_core: tests/server_core.c tests/fixtures.h src/server_core.c src/http.c src/log.c src/paths.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^) $(TEST_LIBS)

tests/http_server: tests/http_server.c tests/fixtures.h src/http_server.c src/server_core.c src/log.c src/paths.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^)

ifeq ($(PLATFORM),Linux)
tests/encoder: tests/encoder.c src/encoder.c src/encoder_nvenc.c src/log.c src/paths.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) $(NVENC_INCLUDES) -Isrc -o $@ $(filter %.c,$^) -ldl
else
tests/encoder: tests/encoder.c src/encoder.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^)
endif

tests/scale: tests/scale.c src/scale.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^)

tests/update: tests/update.c src/update.c src/update_http.c src/progress.c src/version.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^) $(UPDATE_TEST_LIBS)

tests/video_sender: tests/video_sender.c src/video_sender.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^) -lpthread

tests/input_event: tests/input_event.c src/input_event.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^)

tests/video_packet: tests/video_packet.c src/video_packet.c
	$(CC) $(OUR_CFLAGS) $(OUR_INCLUDES) -Isrc -o $@ $(filter %.c,$^)

clean:
	rm -rf build terminal-rdp tests/crypto_vectors tests/decode_roundtrip tests/terminal_input_keys \
	       tests/server_core tests/http_server tests/encoder tests/scale tests/update \
	       tests/video_packet tests/video_sender tests/input_event

.PHONY: clean test

-include $(DEPENDENCIES)
