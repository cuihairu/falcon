#!/usr/bin/env python3
"""Stamp a stable AppStream <release> entry into a metainfo file.

Usage: stamp_appstream_release.py <tag> <metainfo.xml>

Used by the nightly-build workflow's Package (Linux) step when building a
release-tagged AppImage (APPIMG-RELEASE-001): the stable release record
(version + date of this build) is inserted at the head of <releases>, the
rolling nightly development entry stays in place below it.

Fails loudly when the <releases> anchor is not unique — never guess an
insertion point in release metadata.
"""
import sys
import datetime


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: stamp_appstream_release.py <tag> <metainfo.xml>", file=sys.stderr)
        return 2
    tag, path = sys.argv[1], sys.argv[2]
    with open(path, encoding="utf-8") as f:
        s = f.read()
    anchor = "<releases>"
    if s.count(anchor) != 1:
        print("metainfo <releases> anchor not unique", file=sys.stderr)
        return 1
    date = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d")
    entry = f'{anchor}\n    <release version="{tag}" date="{date}" type="stable"/>'
    with open(path, "w", encoding="utf-8") as f:
        f.write(s.replace(anchor, entry, 1))
    print(f"stamped {tag} {date}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
