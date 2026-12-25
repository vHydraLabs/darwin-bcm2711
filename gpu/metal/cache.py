"""Read a macOS dyld shared cache (arm64e): images, sections, exported names, Objective-C method lists."""
import bisect, mmap, struct
from pathlib import Path


class Cache:
    def __init__(self, folder):
        self.maps = []
        files = [p for p in Path(folder).glob("dyld_shared_cache_arm64e*") if p.suffix[1:].isdigit() or not p.suffix]
        for p in sorted(files):
            with p.open("rb") as f: m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
            at, n = struct.unpack_from("<II", m, 16)
            self.maps += [(*struct.unpack_from("<QQQ", m, at + 32 * i), m) for i in range(n)]
        self.head = self.maps[0][3]
        self.maps.sort(key=lambda x: x[0])
        self.starts, self.base = [x[0] for x in self.maps], self.maps[0][0]
        opts = self.base + struct.unpack_from("<Q", self.head, 0x1D0)[0]
        self.selectors = self.base + struct.unpack("<Q", self.read(opts + 48, 8))[0]

    def read(self, a, n):
        s, size, off, m = self.maps[bisect.bisect_right(self.starts, a) - 1]
        if not s <= a < s + size: raise KeyError(hex(a))
        return m[off + a - s:off + a - s + n]

    def u32(self, a): return struct.unpack("<I", self.read(a, 4))[0]
    def i32(self, a): return struct.unpack("<i", self.read(a, 4))[0]
    def text(self, a): return self.read(a, 1024).split(b"\0")[0].decode("utf8", "replace")
    def pointer(self, a):  # as the cache stores them (slide info 5): the low 34 bits are from the start of the cache
        v = struct.unpack("<Q", self.read(a, 8))[0]
        return self.base + (v & (1 << 34) - 1) if v else 0

    def images(self):
        at, n = struct.unpack_from("<II", self.head, 0x1C0)
        for i in range(n):
            a, _, _, p, _ = struct.unpack_from("<QQQII", self.head, at + 32 * i)
            yield self.head[p:self.head.find(b"\0", p)].decode(), a

    def commands(self, image):
        p = image + 32
        for _ in range(self.u32(image + 16)):
            cmd, size = self.u32(p), self.u32(p + 4)
            yield cmd, p, size
            p += size

    def sections(self, image):
        out = {}
        for cmd, p, _ in self.commands(image):
            if cmd == 0x19:
                for i in range(self.u32(p + 64)):
                    s = self.read(p + 72 + 80 * i, 80)
                    out[s[:16].rstrip(b"\0").decode()] = struct.unpack_from("<QQ", s, 32)
        return out

    def exports(self, image):
        """names in the export trie, re-exports of single symbols included"""
        link = trie = None
        for cmd, p, _ in self.commands(image):
            if cmd == 0x19 and self.read(p + 8, 16).rstrip(b"\0") == b"__LINKEDIT":
                va, _, off = struct.unpack("<QQQ", self.read(p + 24, 24)); link = va - off
            elif cmd == 0x80000033: trie = struct.unpack("<II", self.read(p + 8, 8))
            elif cmd in (0x22, 0x80000022) and not trie: trie = struct.unpack("<II", self.read(p + 40, 8))
        if not trie or not trie[1]: return set()
        data, names = self.read(link + trie[0], trie[1]), set()

        def number(at):
            v = shift = 0
            while True:
                b = data[at]; at += 1; v |= (b & 127) << shift; shift += 7
                if b < 128: return v, at
        todo = [(0, b"")]
        while todo:
            at, prefix = todo.pop()
            size, at = number(at)
            if size: names.add(prefix.decode())
            at += size
            children, at = data[at], at + 1
            for _ in range(children):
                end = data.index(0, at)
                child, after = number(end + 1)
                todo.append((child, prefix + data[at:end])); at = after
        return names

    def methods(self, a):
        """the names in a method_list_t"""
        if not a: return []
        kind, n = self.u32(a), self.u32(a + 4)
        size = kind & 0xFFFC
        if kind & 0x80000000:
            if kind & 0x40000000: return [self.text(self.selectors + self.i32(a + 8 + size * i)) for i in range(n)]
            return [self.text(self.pointer((e := a + 8 + size * i) + self.i32(e))) for i in range(n)]
        return [self.text(self.pointer(a + 8 + size * i)) for i in range(n)]
