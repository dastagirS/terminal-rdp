# vendor/moonlight-common-c

Upstream: https://github.com/moonlight-stream/moonlight-common-c
Commit: 94c65fd364d17b223f00a8763c9a5d94a66cb8dd
License: GPLv3 (see LICENSE.txt)

Copied verbatim, with these deliberate deviations:

- **Not compiled:** `src/PlatformCrypto.c`. Upstream can build only against
  OpenSSL or MbedTLS; neither is a system library on macOS. `src/platform_crypto_apple.c`
  in our `src/` implements the same `Plt*` symbols on CommonCrypto instead, keeping
  the OpenSSL headers off the build entirely.
- `docs/`, `m4/`, `Doxyfile`, `DoxygenLayout.xml`, `.github/` dropped: not needed to
  compile.

Do not edit vendored sources. Anything we need to change belongs in our own
`src/`, and the Makefile builds this tree separately with relaxed warning flags.

## Building

The Makefile compiles `src/*.c` (minus `PlatformCrypto.c`), `nanors/`, and the
bundled ENet fork with the C feature defines ENet expects on macOS
(`HAS_FCNTL`, `HAS_IOCTL`, `HAS_POLL`, `HAS_GETADDRINFO`, `HAS_GETNAMEINFO`,
`HAS_INET_PTON`, `HAS_INET_NTOP`, `HAS_MSGHDR_FLAGS`, `HAS_SOCKLEN_T`).

The bundled ENet is not interchangeable with a system ENet: the protocol
extensions Sunshine uses (and the struct layouts) are specific to this fork.
