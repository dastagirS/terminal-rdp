# terminal-rdp

A Moonlight/Sunshine client with no window. It decodes the host's video with
VideoToolbox, paints the frames into the terminal with the kitty graphics
protocol, and forwards keyboard and mouse from the terminal to the host. Any
terminal that implements kitty graphics works: Ghostty, kitty, Rex, Konsole.

Streaming works against a real Sunshine host: host discovery, `/serverinfo`,
`/applist`, `/launch`, `/resume`, `/cancel`, the full moonlight-common-c session
(encrypted RTSP, control stream, video), VideoToolbox decoding, painting and
input. Pairing is a stub.

## Why this exists

Moonlight-qt needs a window, a GPU renderer, and about 70 MB of Qt, SDL and
FFmpeg. A terminal that can show images already draws pixels, so the client can
be a small program that writes kitty escapes.

Measured on an M-series Mac in a live Rex pane (734x798, 60 frames):

| Transport | Throughput |
| --- | --- |
| raw RGB `f=24` | 129 fps, 301 MB/s |
| zlib raw `f=24,o=z` | 411 fps, 27.5 MB/s (67 KB per frame) |

## Build

```sh
make
```

On macOS this builds the client and the server. Linux builds the server only,
because the client's decoder and crypto are VideoToolbox and CommonCrypto; there
it needs OpenSSL headers (`libssl-dev` on Debian and Ubuntu).

System frameworks and libraries only: CoreFoundation, curl, Accelerate,
VideoToolbox, Security, CommonCrypto. No OpenSSL, Qt, SDL or FFmpeg on macOS.

`vendor/moonlight-common-c` is moonlight-common-c plus its bundled ENet fork,
vendored at the commit recorded in `vendor/moonlight-common-c/VENDORED.md`. The
one file we do not compile is `src/PlatformCrypto.c`, because it requires OpenSSL
or MbedTLS. `src/platform_crypto_apple.c` implements the same symbols on
CommonCrypto (AES blocks and CBC) plus a small AES-GCM layer. CommonCrypto's own
GCM entry points are SPI and return `kCCUnimplemented`, so the tag arithmetic is
written out.

```sh
make test
```

Eight suites run on macOS: AES-GCM NIST vectors, a decode round trip, the terminal
input parser, the control-plane replies, the HTTP server, the video packet layout,
the encoder, and the updater. Linux runs the last four plus the control plane.

## Releases

Pushing a `v*` tag, or running the *build and release* workflow by hand with a
version, publishes `terminal-rdp-<version>-macos-arm64.tar.gz` and
`terminal-rdp-<version>-linux-x86_64.tar.gz` with a `SHA256SUMS.txt`. Each archive
holds the binary, this README and the licence. Branch and pull request runs only
build, test and smoke test the listener.

The decode test encodes frames with VideoToolbox, repacks them the way
moonlight-common-c delivers them (Annex-B buffer lists, with the parameter sets
ahead of the keyframe), and checks that `src/decoder.c` returns the right size and
colours. That covers parameter-set handling and the Annex-B to length-prefixed
rewrite without a host.

## Use

```sh
terminal-rdp hosts                                  # hosts imported from Moonlight's preferences
terminal-rdp info  <host>                           # /serverinfo summary
terminal-rdp apps  <host>                           # /applist: ids and titles
terminal-rdp launch <host> <app> [--width --height --fps --rikey --rikeyid]
terminal-rdp resume <host> <app> [same options]     # rejoin a running session
terminal-rdp cancel <host>                          # end the host's session
terminal-rdp stream <host> <app> [--width --height --fps --bitrate --seconds
                                   --scale --pixels --transport --fit-pane
                                   --no-input --stats --verbose]
                                                    # connect, decode, paint, take input
terminal-rdp serve [--plain-http]                   # host side: serve this machine
terminal-rdp encoders                               # which video encoders work here
terminal-rdp update                                 # install the newest release
```

`<app>` is an id or an exact title. `launch` and `resume` print the handover to
the streaming layer:

```
app_id=881448767
app_title=Desktop
mode=1280x720x30
rikey=96a9087011ab9b7e89d085f830aa66c2
rikeyid=3835105648
session_url=rtspenc://192.0.2.10:48010
```

Bitrate is not a launch parameter. Sunshine accepts it in the RTSP ANNOUNCE, so
it belongs to the streaming layer.

`stream` runs the full handshake through moonlight-common-c: RTSP over
TLS-pinned HTTPS, the encrypted control stream, and the video UDP stream. It
decodes with VideoToolbox, paints into the terminal, takes input from the
terminal, and releases the host session on exit.

```
$ terminal-rdp stream desktop Desktop --fps 60 --bitrate 25000 \
    --scale fit --pixels 3 --transport raw --stats
launch Desktop on desktop: 1280x720 @60 fps, 25000 kbps
connected: 1280x720 @60 fps
streaming HEVC at 1280x720
input: mouse and keyboard forwarded; Ctrl+] ends the session
[  64.1s] host 47 fps 9.7 Mbps rtt 3+/-1 | painted 47 fps at 7.8 ms
(scale 0.7 compress 0.0 encode 7.1) | decode 1.7 | coalesced 72 | footprint 16.4 MB
[  68.1s] host 55 fps 14.2 Mbps rtt 3+/-4 | painted 55 fps at 6.9 ms
(scale 0.6 compress 0.0 encode 6.3) | decode 1.7 | coalesced 72 | footprint 16.4 MB
```

That is a zoomed 1428x1749 pane. `host` is what Sunshine sent over the last two
seconds, `painted` is what reached the terminal, and `coalesced` counts decoded
frames replaced by a newer one before they were painted. On exit the summary
repeats the frame totals with the paint time, the footprint and peak, and the RTP
packet counters.

## Sizing

`--scale fit` is the default. It fills the pane along the smaller ratio, so the
whole frame stays visible and bars appear where the aspect differs. `--scale
cover` fills the pane and cuts the frame's edges. `--scale fill` fills the pane
and distorts the frame.

The presenter recomputes the destination on SIGWINCH and whenever the cell grid
changes, so resizing or zooming a pane reflows the frame. A pane created by a
split starts at 80x24 and settles a moment later, which is why the pixel area is
re-probed rather than measured once.

A static remote desktop produces no frames, so a resize would leave the image at
its old size until something on the host moved. The presenter keeps the last
frame, repaints it at the new size immediately, then asks the host for a keyframe
with `LiRequestIdrFrame`.

`--fit-pane` asks the host for a stream whose aspect matches the pane. It is the
only way to fill a pane of a different aspect with neither crop nor bars, and it
is off by default because it only works when the host can genuinely switch
display modes. Sunshine on a fixed-mode display may accept the request and return
a squashed or padded frame. Compare the negotiated size in the `streaming ... at
WxH` line against the pane size before trusting it.

## Input

Mouse and keyboard are forwarded to the host while the stream paints. The
terminal reports the pointer in cells, so cells are converted back to pane
pixels, clipped to the painted frame, and normalised onto Moonlight's reference
plane. A click on the bars is not a click on the desktop.

Keys are translated from what the terminal sends: control bytes, CSI and SS3
sequences, `CSI ... ~` for edit and function keys, and the kitty keyboard
protocol when the terminal supports it. Terminals without kitty keyboard fall back
to legacy bytes. Non-ASCII characters go through `LiSendUtf8TextEvent`.
`--no-input` disables the whole path.

`Ctrl+]` ends the session. It is a control byte no keystroke needs, the same
escape screen and tmux use, and it is checked before any byte reaches the host.

`tests/terminal_input_keys` asserts these translations against a recording sink:
byte to virtual key, mouse cell to frame position, clicks outside the frame,
wheel direction, split escape sequences, terminal query replies being ignored,
and `Ctrl+]` not being forwarded.

## Frame rate and transport

zlib compression takes most of the paint time, so `--pixels N` draws at 1/N of
the pane's pixels and lets the terminal scale the image back up to the same
rectangle through `c=` and `r=` cell placement. `--transport raw` skips
compression, which is faster when frames are incompressible. Measured on a 1207x1749
pane with high-entropy content, painting every frame:

| options | ms per frame | painted fps |
| --- | --- | --- |
| `--pixels 1` (zlib) | 50-60 | 18 |
| `--pixels 2` (zlib) | 17.4 | 49 |
| `--pixels 3 --transport raw` | 4.4 | 115 |

The stream decodes every frame the host sends and paints only the newest one, so
a burst does not add latency. Skipping an encoded frame is not an option. One
skipped frame breaks the decoder's reference chain, and every frame after it is
undecodable until a fresh keyframe arrives.

The presenter compresses each frame and writes it as `\033_Ga=T,f=24,o=z` in
4096-character chunks. The terminal's text-area size comes from `CSI 14t`;
without an answer frames are sent at native size. The stream uses the alternate
screen and restores it on exit, including Ctrl+C.

## Logging and memory

Logs go to `~/Library/Logs/terminal-rdp/session.log`, or to `--log-file`,
rotated at 4 MB. `--log-level` takes error, warn, info or debug. `--verbose`
selects debug. `--log-echo` also mirrors info and debug to stderr. Errors and
warnings always reach stderr, so they stay visible while a frame is on screen.

Every statistics line and the exit summary report `phys_footprint` and the
sampled peak, next to per-stage paint timings for scale, compress and base64.
A regression shows up as a number.

## Self-test without a host

`paint-test` exercises the presenter with no Sunshine host. It paints moving
colour bars, asks the terminal to acknowledge every frame, and fails when the
terminal reports an error or never answers. That is the only way to check kitty
support on a machine with no reachable host.

```
$ terminal-rdp paint-test --seconds 3 --fps 20
paint-test: 50 frames at 640x360, 4.2 ms each; terminal 80x24 cells, 640x384 px area,
0x0 px cell; scale 1.6 ms compress 2.2 ms; 49 kitty replies, 0 errors
```

A terminal that does not implement kitty graphics answers nothing, and the test
exits non-zero rather than reporting success.

## Cancel

`cancel` asks the host afterwards whether the session ended, because Sunshine
answers `/cancel` with 200 even when it cannot stop a stream owned by another
client.

`pair` is not implemented yet and prints the Docket ticket that covers it.

## Identity and hosts

Pairing is deferred, so the client imports what Moonlight already has: its client
certificate and key (`~/.config/terminal-rdp/identity.{crt,key}`, mode 0600) and
each host's pinned server certificate
(`~/.config/terminal-rdp/certs/<uuid>.pem`). Nothing is written back to
Moonlight's preferences.

The HTTPS client pins that server certificate as its only CA. Hostname
verification is off, because the host's certificate carries its own name, not the
address we dial. A missing pin is a hard failure, never an unverified connection.

TLS is capped at 1.2 with HTTP/1.1. macOS ships LibreSSL 3.3.6, and Sunshine's
BoringSSL rejects its TLS 1.3 client flight with a `decode_error` alert.

## Network path

Four network layers sit between this client and a Sunshine host, and they fail in
different ways. The log records the phase timings for each one, so a slow or
broken session can be pointed at one layer instead of guessed at.

| Layer | Transport | Port | Where it runs | What a problem looks like |
| --- | --- | --- | --- | --- |
| DNS | UDP 53 or `/etc/hosts` | — | libcurl, per request | `dns` in the tens of ms; an address literal resolves at once, a name does not |
| TCP connect | TCP | 47989, 47984, 48010, 48000-48100 | libcurl and common-c | `connect` stalls when the host is off, a firewall blocks, or the address is wrong |
| TLS handshake | TLS 1.2 over TCP | 47984, 48010 | libcurl, with the pinned cert as the only CA, and common-c for RTSP | `tls` of 10 to 40 ms is normal; a failure means a cert pin problem or a version mismatch |
| HTTP/1.1 request | TCP | 47984, 47989 | libcurl | `write` is the request going out, `ttfb` is the host working |

Plain HTTP on 47989 carries `/serverinfo` only. That request discovers the HTTPS
port before any certificate is involved, so it logs `tls 0.0`. Everything after
discovery runs over HTTPS on 47984 with the pinned certificate as its only
authority and the client certificate proving the client's identity.

One log line per request:

```
http https://192.0.2.10:47984/launch -> 200: dns 0.3 connect 3.0 tls 12.0 write 0.0 ttfb 3.6 total 18.9 ms
```

Query strings are stripped before logging, because `/launch` carries the
remote-input key that encrypts the session.

A session summary adds up the control plane:

```
control plane: 5 requests, dns 2.8 connect 15.2 tls 22.9 write 0.2 ttfb 17.8 total 59.0 ms
```

Two things are deliberately left out of that sum. moonlight-common-c handles the
RTSP handshake and the video stream itself, and reports progress as stages
(`stage: RTSP handshake`, `stage: Control stream handshake`) rather than
per-phase times; those appear at `--verbose`. Once video flows, its health is the
`rtt` and `fps` figures in the statistics line, not connection phases. Video is
also UDP, so packet loss appears as coalesced frames and FEC counters, not as a
failed phase.

## Update

```sh
$ terminal-rdp update
terminal-rdp 0.2.2 -> 0.2.3
████████████████████  100%  171.0 KiB/171.0 KiB  1.2 MiB/s
installed 0.2.3; run terminal-rdp version to confirm
```

`update` asks the GitHub release API for the newest tag, and does nothing when
this binary is already at it. Otherwise it downloads the archive built for this
platform, checks it against `SHA256SUMS.txt`, unpacks the binary and renames it
over the running one, which is atomic and keeps the old file until the new one
is complete. A directory this user cannot write reports `try running with sudo`
instead of half-replacing anything.

The bar redraws at most every 80 ms on a terminal and prints one line per 10% to
a pipe. `libcurl` is loaded with `dlopen` for this command alone, so `serve`
still runs on a machine with no curl library installed.

## Serve

`serve` answers as a Sunshine host on the three Sunshine ports: 47989 plain
`/serverinfo`, 47984 the control plane over TLS, and 48010 RTSP. A session then
receives video over UDP 47998 and the encrypted control stream over UDP 47999.

```sh
$ terminal-rdp encoders
nvenc: available
```

The encoder is chosen at runtime and never at build time. NVENC is reached
through `dlopen`, so the release binary carries no NVIDIA dependency and prints
`nvenc: no NVIDIA driver (libcuda.so.1)` on a machine without one. Nothing on
this path needs the `openssl` command: the server identity is generated with the
OpenSSL library the binary already links, on every Linux distribution, and
verified in CI on Debian, Ubuntu, Fedora, Arch and Alpine (musl).

`--capture` streams this screen instead of the test pattern, and `--encoder`
picks the encoder the way Sunshine's `encoder=` setting does:

```sh
$ terminal-rdp serve --capture --encoder nvenc
info  encoder: nvenc via driver API 13.1, 1280x720@60, 12000 kbps
info  capture: wlr-screencopy manager bound, capturing the first output
info  capture: 2560x1440, stride 10240
```

Capture speaks `zwlr_screencopy_frame_v1` over `wayland-client`, the same
protocol Sunshine, grim and wf-recorder use, so it works on Hyprland, Sway,
river, Wayfire and labwc. GNOME and KDE do not implement it and need the portal
capture instead, which is not built yet. `serve` must therefore run inside the
graphical session, with `WAYLAND_DISPLAY` set.

Without `--capture` the stream is the canned 30-frame loop, which keeps the
protocol path testable on a machine with no compositor.

`--plain-http` serves the control plane unencrypted for loopback testing. The
client cannot pin a certificate yet, so a remote client needs that flag today.

Without `--capture`, video is a canned 30-frame H.264 loop generated by
`tools/make_test_pattern.c`: the RTSP handshake, the control stream, the RTP
packetisation and the timing are real, the pixels are not yet this desktop.

## Roadmap

Docket tickets 81 to 86 on the project board: scaffold, HTTPS control client,
VideoToolbox decoder plus kitty presenter, terminal input, self-signed identity,
and the moonlight-common-c session handshake. The first four are done.

## Licensing

terminal-rdp is licensed under the GNU General Public License, version 3. See
`LICENSE`. That is not a free choice. The streaming protocol, depacketiser, FEC
and encrypted control stream come from
[`moonlight-common-c`](https://github.com/moonlight-stream/moonlight-common-c),
pinned at commit `94c65fd364d17b223f00a8763c9a5d94a66cb8dd` and vendored under
`vendor/moonlight-common-c` (GPLv3, see its `LICENSE.txt`). It links into the same
binary, so the combined work is a derivative of GPLv3 code.

What that means in practice:

- Running it, or changing it for yourself, carries no obligations.
- Handing anyone a binary, or publishing one, requires making the complete
  corresponding source available under GPLv3.
- A fork must keep the same licence and ship its source. It cannot be folded into
  a closed-source product.
- Shipping it through the Apple App Store is not compatible with GPLv3.

`VENDORED.md` in the vendor directory records the one deliberate deviation from
upstream: `PlatformCrypto.c` is replaced by `src/platform_crypto_apple.c`.
