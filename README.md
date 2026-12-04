# Apollo Save Tool Core library (PS2/PS3/PS4/PSP/PS Vita)

[![Downloads][img_downloads]][app_downloads] [![Release][img_latest]][app_latest] [![License][img_license]][app_license]
[![macOS Linux binaries](https://github.com/bucanero/apollo-lib/actions/workflows/build.yml/badge.svg)](https://github.com/bucanero/apollo-lib/actions/workflows/build.yml)
[![Windows binaries](https://github.com/bucanero/apollo-lib/actions/workflows/build-win.yml/badge.svg)](https://github.com/bucanero/apollo-lib/actions/workflows/build-win.yml)
[![Twitter](https://img.shields.io/twitter/follow/dparrino?label=Follow)](https://twitter.com/dparrino)
[![Ask DeepWiki](https://img.shields.io/badge/Ask-DeepWiki-blue)](https://deepwiki.com/bucanero/apollo-lib)

This library and command-line tools implement a save-data patch engine that supports Save Wizard/Game Genie codes, Python scripts, and Bruteforce Save Data (BSD) scripts.

The library is cross-platform and is required to build:
- [Apollo Save Tool PS2](https://github.com/bucanero/apollo-ps2)
- [Apollo Save Tool PS3](https://github.com/bucanero/apollo-ps3)
- [Apollo Save Tool PS4](https://github.com/bucanero/apollo-ps4)
- [Apollo Save Tool PSP](https://github.com/bucanero/apollo-psp)
- [Apollo Save Tool PS Vita](https://github.com/bucanero/apollo-vita)
- [Apollo Save Patcher](https://github.com/bucanero/apollo-patcher) (Windows/Linux/Mac)

## Supported Code formats

- Save Wizard / Game Genie
- Bruteforce Save Data scripts
- Python scripts (MicroPython)

### Save Wizard / Game Genie

Recognised by the shape of the code body, or stated with a `[SW:...]` title
prefix (`[BSD:...]` and `[PYTHON:...]` do the same for the other two kinds).
A `[LE:...]` or `[BE:...]` prefix pins the byte order of the data a single code
writes, overriding the mode the host set with `apollo_set_endianness()`.
Prefixes combine, so `[BE:SW:Max Money]` says both.

- Code Type 0: Standard 1 Byte Write
- Code Type 1: Standard 2 Byte Write
- Code Type 2: Standard 4 Byte Write
- Code Type 3: Increase / Decrease Write
- Code Type 4: Multi-Write (Repeater)
- Code Type 5: Copy and Paste
- Code Type 6: Special Mega-code
- Code Type 7: No More / No Less than Write
- Code Type 8: Forward Byte Search (Set Pointer)
- Code Type 9: Pointer Manipulator: (Set/Move Pointer)
- Code Type A: Mass Write
- Code Type B: Backward Byte Search (Set Pointer)
- Code Type C: Address Byte Search (Set Pointer)
- Code Type D: 2 Byte Test Commands (Code Skipper)

### Python scripts

- Support for Python 3.4.0 using [MicroPython](https://micropython.org/) v1.8.1 with a set of [powerful custom libraries](https://bucanero.github.io/apollo-lib/#python-libraries-and-micro-libraries) to manipulate save-game data.

### Bruteforce Save Data (BSD)

- Commands: `set`, `write`, `search`, `insert`, `delete`, `copy`, `decrypt`, `encrypt`, `endian_swap`, `compress`, `decompress`
- Hashes: `crc16`, `crc32`, `crc32big`, `crc64_iso`, `crc64_ecma`, `md5`, `md5_xor`, `sha1`, `sha224`, `sha256`, `sha384`, `sha512`, `hmac_sha1`, `sha1_xor64`, `adler16`, `adler32`, `fletcher16`, `fletcher32`, `checksum32`, `sdbm`, `fnv1`, `add`, `wadd`, `dwadd`, `qwadd`, `wadd_le`, `dwadd_le`, `wsub`, `force_crc32`, `murmur3_32`, `jhash`, `jenkins_oaat`, `lookup3_little2`, `djb2`
- Custom hashes: `eachecksum`, `ffx_checksum`, `ff13_checksum`, `deadrising_checksum`, `kh25_checksum`, `khcom_checksum`, `mgs2_checksum`, `sw4_checksum`, `toz_checksum`, `tiara2_checksum`, `castlevania_checksum`, `rockstar_checksum`, `dbzxv2_checksum`
- Encryption: `aes_ecb`, `aes_cbc`, `aes_ctr`, `des3_ecb`, `des3_cbc`, `blowfish_ecb`, `blowfish_cbc`, `camellia_ecb`
- Custom encryption: `diablo3`, `dw8xl`, `silent_hill3`, `nfs_undercover`, `ffxiii`, `borderlands3`, `mgs_pw`, `mgs_base64`, `mgs`, `mgs5_tpp`, `monster_hunter`, `rgg_studio`

## Apollo `savepatch` archive

You can find `.savepatch` files for many PlayStation games in the [apollo-patches](https://github.com/bucanero/apollo-patches/) repository.

## C API

The library's public surface lives in [`include/apollo.h`](include/apollo.h).
As of **3.0.0** the patch, checksum and crypto functions are namespaced:

| Group | Convention | Example |
|-------|------------|---------|
| Patch engine | `apollo_apply_*` / `apollo_load_*` | `apollo_apply_code()` |
| Checksums | `apollo_hash_<algorithm>` | `apollo_hash_mgspw()` |
| Crypto | `apollo_crypt_<cipher>(mode, ...)` | `apollo_crypt_blowfish_cbc(APOLLO_ENCRYPT, ...)` |

Encrypt/decrypt pairs are now a single function taking `APOLLO_ENCRYPT` or
`APOLLO_DECRYPT` as its first argument, matching the `ucrypto` Python module.
Functions with no inverse (AES CTR, the DW8XL and RGG Studio XOR streams, and
MGS5 TPP) take no mode.

This is a breaking change for 2.x callers.

The BSD script commands are backward-compatible. The only addition is a save
type on `mgs_pw`, for the PSP releases: `mgs_pw(1)` for PSP US/EU, `mgs_pw(2)`
for the PSP JP digital build, and `mgs_pw(0)` for selecting PS3 saves.

One Python API changed with it: `ucrypto.mgs_pw()` takes that save type as a
required third argument, `ucrypto.mgs_pw(DECRYPT, data, 0)`. The rest of the
module is **unchanged**.

### Web server

[`include/apollo_web.h`](include/apollo_web.h) is a small embedded HTTP/1.0
server (GET, HEAD and POST), used by the Apollo apps to share saves and files over
the local network. It is built for Dreamcast (`Makefile.DC`) and PS2
(`Makefile.ps2`) from [`source/web/`](source/web/). The PS3 and PS4 Makefiles
only compile the top level of `source/`, so they don't build it yet. It also
compiles on Linux and macOS (with `-lpthread`), to test it on a computer.

```c
#include <apollo_web.h>

web_server_start(8080, web_simple_handler, NULL);  // browse the file system
// ... wait for the user ...
web_server_stop();
```

A handler gets the URL-decoded path and answers with a file path, or with a
buffer in memory and its size; `web_printf()` and `web_html_escape()` help it
build HTML pages.
See the header for the details.

For a POST, the handler reads the body while it runs: `web_body_read()` /
`web_body_read_all()` for the raw body, `web_form_value()` for form fields, and
`web_multipart_next()` / `web_multipart_read()` / `web_multipart_save()` for
`multipart/form-data` uploads, which stream to disk without holding the file
in memory:

```c
web_part_t part;

while (web_multipart_next(req, &part) == 1)
    if (part.filename[0])
        web_multipart_save(req, path_for(part.filename));   // the app picks the path
```
`source/web/web_port.h` holds the per-platform settings (threads, `poll` or
`select`, the devices listed at `/`).

The API matches dbglogger's `dbg_webserver_*` with new names
(`dWebRequest_t` → `web_request_t`, `dbg_webserver_start()` →
`web_server_start()`, and so on), so an app can move over with a rename.

## CLI Tools

[Apollo command-line tools](https://github.com/bucanero/apollo-lib/releases/latest) are useful for code creators and developers, to test SW codes and BSD scripts locally on a computer.

- [dumper](#dumper)
- [patcher](#patcher)

### patcher

The `patcher` command-line tool reads a `.savepatch` file and a comma-separated list of patches, and apply the selected cheat codes to the target file. It defaults to little-endian data mode and also supports `-b/--big-endian` and `-l/--little-endian` to select the mode at run-time.

```
Apollo Cheat Patcher v3.0.0 - (c) 2022-2026 by Bucanero

Patching:
 USAGE: ./patcher [-b|--big-endian] [-l|--little-endian] file.savepatch 1,2,7-10,18 [data-file.bin]

  -b,--big-endian:    Use big-endian data mode
  -l,--little-endian: Use little-endian data mode
  file.savepatch: The cheat patch file to apply
  1,2,7-10,18:    The list of codes to apply
  data-file.bin:  The target file to patch

Listing:
 USAGE: ./patcher file.savepatch [-c 1,2,7-10,18]

  file.savepatch: The cheat patch file to list
  -c:             Display code details (Optional)
  1,2,7-10,18:    The list of codes to display (Optional)
```

### dumper

The `dumper` command-line tool reads a binary file and generates a `.savepatch` file with a SW code that writes the raw content of the binary data.

```
Apollo binary file SW dumper v2.1.0 - (c) 2023-2026 by Bucanero

USAGE: ./dumper filename.ext
```

### Graphical and web front-ends

Users that prefer a graphical interface can use
[Apollo Patcher](https://github.com/bucanero/apollo-patcher), which lives in its
own repository. It provides a native desktop app (Windows/macOS/Linux) and a
browser version built on this library's WebAssembly build.

## WebAssembly build

The library also cross-compiles to WebAssembly, so the same engine that runs on
the consoles can run in a browser or under Node. This requires the
[Emscripten SDK](https://emscripten.org/docs/getting_started/) on `PATH`.

```bash
make -f Makefile.wasm mbedtls    # wasm libmbedcrypto (out-of-tree, once)
make -f Makefile.wasm            # build-wasm/libapollo.a
make -f Makefile.wasm test       # run the tests/ suite under Node
```

The archive is built without `-DAPOLLO_CLI`, so the embedder supplies
`dbglogger_log()` and `dbglogger_printf()` and receives engine progress and
MicroPython `print()` output through them (see `core/apollo_ctrl.c` in
[apollo-patcher](https://github.com/bucanero/apollo-patcher), which routes both
to a UI log panel).
`Makefile.wasm` documents the link flags a front-end module needs — most
importantly `-sSTACK_SIZE`, which must be raised well above Emscripten's
default because it is smaller than MicroPython's own stack limit.

## Credits

* [Bucanero](http://www.bucanero.com.ar/): [Project developer](https://github.com/bucanero)

### Acknowledgments

* [aldostools](https://aldostools.org/): [Bruteforce Save Data](https://bruteforcesavedata.forumms.net/)
* [aluigi](http://aluigi.org): [offzip/packzip](http://aluigi.altervista.org/mytoolz.htm)
* [SkillerCMP](https://github.com/SkillerCMP): [CMPCodeDatabase](https://github.com/SkillerCMP/CMPCodeDatabase)

## Dependencies

This library requires:
* [PolarSSL](https://github.com/bucanero/oosdk_libraries/tree/master/polarssl-1.3.9)
* zlib

## License

[Apollo Save Tool](https://github.com/bucanero/apollo-lib/) library - Copyright (C) 2020-2026 [Damian Parrino](https://twitter.com/dparrino)

This program is free software: you can redistribute it and/or modify
it under the terms of the [GNU General Public License][app_license] as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

[app_license]: https://github.com/bucanero/apollo-lib/blob/master/LICENSE
[img_license]: https://img.shields.io/github/license/bucanero/apollo-lib.svg?maxAge=2592000
[app_downloads]: https://github.com/bucanero/apollo-lib/releases
[app_latest]: https://github.com/bucanero/apollo-lib/releases/latest
[img_downloads]: https://img.shields.io/github/downloads/bucanero/apollo-lib/total.svg?maxAge=3600
[img_latest]: https://img.shields.io/github/release/bucanero/apollo-lib.svg?maxAge=3600
