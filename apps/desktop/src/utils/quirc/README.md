# quirc (vendored)

QR-code recognition library used by `apps/desktop/src/utils/qr_code.cpp`
(`decode_qr_image`, todo UI-SEND-007 桌面二维码扫描).

- Upstream: https://github.com/dlbeer/quirc
- Vendored at commit `f2e4271ae43a15d9263704e07bc86cba5697d74d` (master,
  2026-12)
- License: ISC (see file headers; full text collected in the repository
  root `THIRD-PARTY-NOTICES.md`)
- Files: `quirc.h` `quirc_internal.h` `quirc.c` `identify.c` `decode.c`
  `version_db.c` — verbatim, no local modifications
- Reason for vendoring: tiny (≈2.7k lines C), dependency-free, and the
  desktop decode path must build on machines where no system zbar/quirc
  package exists; `vcpkg.json` additions are out of scope for this seat.

Compiled into `falcon-desktop` and `falcon_desktop_device_tests` (plain C,
`enable_language(C)` in `apps/desktop/CMakeLists.txt`).
