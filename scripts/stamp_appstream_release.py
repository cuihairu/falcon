#!/usr/bin/env python3
"""Stamp a stable AppStream <release> entry into a metainfo file.

Usage: stamp_appstream_release.py <tag> <metainfo.xml>

Used by the nightly-build workflow's Package (Linux) step when building a
release-tagged AppImage (APPIMG-RELEASE-001): the stable release record
(version + date of this build) is inserted at the head of <releases>, the
rolling nightly development entry stays in place below it.

APPIMG-SHOT-001: screenshot URLs that track the rolling main branch are
pinned to this build's tag, so the metadata of an older release keeps
pointing at the exact screenshots it shipped with - main can move on
without rewriting history.

Fails loudly when the <releases> anchor is not unique or no main-branch
screenshot URL is left to pin — never guess in release metadata.
"""
import re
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
    s = s.replace(anchor, entry, 1)

    # APPIMG-SHOT-001: pin screenshot URLs to this build's ref.
    pattern = re.compile(
        r"(https://raw\.githubusercontent\.com/cuihairu/falcon/)main(/)")
    s, pinned = pattern.subn(r"\g<1>" + tag + r"\g<2>", s)
    if pinned == 0:
        print("no main-branch screenshot URL found to pin", file=sys.stderr)
        return 1

    with open(path, "w", encoding="utf-8") as f:
        f.write(s)
    print(f"stamped {tag} {date}; pinned {pinned} screenshot url(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
