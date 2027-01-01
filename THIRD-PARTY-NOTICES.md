# Third-Party Notices

Falcon is licensed under the Apache License 2.0 (see [LICENSE](LICENSE)).
The components below are third-party dependencies linked at build time;
optional ones are consumed from system packages or vcpkg, except quirc,
which is vendored (see its section).

## TMDB (optional desktop metadata provider)

This product uses the TMDB API but is not endorsed or certified by TMDB.

The TMDB logo is a trademark of The Movie Database. The [official blue short
logo](https://www.themoviedb.org/about/logos-attribution) identifies the optional
service in Falcon’s About panel. Users supply an API Read Access Token when
enabling this feature. See [TMDB’s API terms](https://www.themoviedb.org/api-terms-of-use).

## libarchive (optional — apps/desktop archive extraction)

Linked when CMake finds `LibArchive` (`find_package(LibArchive)`, optional
QUIET mode). Provides archive listing/extraction for zip, 7z, tar and
filters (gzip/bzip2/xz), plus read-only rar5 support. Without it the
desktop build compiles fine and the extraction UI stays hidden.

- Upstream: https://www.libarchive.org/
- License: BSD-2-Clause

Copyright (c) 2003-2020 The libarchive project contributors

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice,
   this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR(S) ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR(S) OR CONTRIBUTOR(S) BE LIABLE FOR ANY DIRECT,
INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
SUCH DAMAGE.

## quirc (vendored — apps/desktop QR scanning)

Vendored verbatim into `apps/desktop/src/utils/quirc/` (see the README.md
there for the upstream commit). Provides QR code detection and decoding
for the desktop device-pairing screen scan feature (todo UI-SEND-007).

- Upstream: https://github.com/dlbeer/quirc
- License: ISC

Copyright (C) 2010-2012 Daniel Beer <dlbeer@gmail.com>

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
