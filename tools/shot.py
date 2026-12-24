#!/usr/bin/env python3
"""Save QEMU's display as PNG through QMP: shot.py SOCKET OUT.png"""
import json, os, socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); f = s.makefile("rw"); f.readline()
for c in ({"execute": "qmp_capabilities"}, {"execute": "screendump", "arguments": {"filename": os.path.abspath(sys.argv[2]), "format": "png"}}):
    f.write(json.dumps(c) + "\n"); f.flush(); print(f.readline().strip())
