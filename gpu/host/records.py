"""Records of the fixed-program compiler (JSON lines on stdin) -> pins, or "name code..." lines.
usage: compile-fixed | records.py pins|code"""
import json
import sys
from pathlib import Path

sys.path.insert(0, sys.argv[2])
import link

for line in sys.stdin:
    group = json.loads(line)
    for role in ("coordinate", "vertex", "fragment", "compute"):
        if role not in group:
            continue
        program = dict(group[role])
        name = program.pop("name")
        print(f"{link.digest(program)}  {name}" if sys.argv[1] == "pins" else " ".join([name, *program["code"]]))
