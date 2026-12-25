#!/usr/bin/env python3
"""Linker stubs (.tbd) of system libraries, made from a macOS dyld shared cache: what links against them exists there.
usage: tbd.py CACHE_DIR OUT_DIR        (only names are read; keep the output out of the repository)"""
import sys
from pathlib import Path
import cache

c = cache.Cache(sys.argv[1])
out = Path(sys.argv[2]); out.mkdir(parents=True, exist_ok=True)
images = dict((p, a) for p, a in c.images())
wanted = {
    "libSystem": ("/usr/lib/libSystem.B.dylib", [p for p in images if p.startswith("/usr/lib/system/")]),
    "libc++": ("/usr/lib/libc++.1.dylib", ["/usr/lib/libc++abi.dylib"]), "libobjc": ("/usr/lib/libobjc.A.dylib", []),
    "libexpat": ("/usr/lib/libexpat.1.dylib", []), "libz": ("/usr/lib/libz.1.dylib", []),
    "IOKit": ("/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit", []),
    "CoreFoundation": ("/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation", []),
    "Foundation": ("/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation", []),
    "IOSurface": ("/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface", []),
    "Metal": ("/System/Library/Frameworks/Metal.framework/Versions/A/Metal", []),
}
for name, (path, parts) in wanted.items():
    names = set()
    for p in [path, *parts]: names |= c.exports(images[p])
    quoted = ", ".join("'" + n + "'" for n in sorted(names))
    (out / (name + ".tbd")).write_text(
        "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos, arm64e-macos ]\n"
        f"install-name: '{path}'\nexports:\n  - targets: [ arm64-macos, arm64e-macos ]\n    symbols: [ {quoted} ]\n...\n")
    print(f"{name}: {len(names)} symbols")
