# Mbed TLS 3.6.8 (long-term support branch)

The DTLS link of online co-op (`runtime/coop_native_net.c`, `XCX_NATIVE_NET_LINK_DTLS`) uses Mbed TLS for
everything cryptographic: DTLS 1.2 with the single cipher suite `TLS-ECJPAKE-WITH-AES-128-CCM-8`.

- Source: https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2, SHA-256
  `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b` (checked against the release's
  `mbedtls-3.6.8-sha256sum.txt` on 2026-11-27).
- Licence: Apache-2.0 OR GPL-2.0-or-later (`LICENSE`); taken under Apache-2.0.
- Copied unchanged: `library/` (without its CMakeLists.txt, Makefile and .gitignore) and `include/` (without its
  CMakeLists.txt and .gitignore). Nothing in them is edited.
- Ours: `xcx_mbedtls_config.h` (the build configuration, derived from Mbed TLS's `configs/config-thread.h`:
  no certificates, no RSA, no TLS over TCP, no network or file module) and `xcx_mbedtls_select.h` (force-included
  by `tools/build_game.py` to name that configuration).

`tools/build_game.py` compiles every `library/*.c` into the Windows executable. `tests/coop_native_net_check.py`
runs the link's checks over both links. Changing the version means replacing both folders from a release archive
whose checksum was verified, updating this file and `THIRD_PARTY_NOTICES.md`, and rerunning that test.
