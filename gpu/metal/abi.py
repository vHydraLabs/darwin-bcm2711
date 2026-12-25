#!/usr/bin/env python3
"""What Metal of a macOS dyld shared cache expects of a GPU's plug-in and Malum's plug-in does not have.

usage: abi.py CACHE_DIR device.o      device.o: MalumV3DMetal.m compiled (see build.sh)
Reads the protocols of Metal.framework (methods an object has to answer) and the superclass _MTLDevice."""
import re, struct, subprocess, sys
import cache

c = cache.Cache(sys.argv[1])
read, u32, text, pointer, methods, sections = c.read, c.u32, c.text, c.pointer, c.methods, c.sections


def images(): return ((p.split("/")[-1], a) for p, a in c.images())


metal = sections(dict(images())["Metal"])
protocols, classes = {}, {}
def protocol(a):
    name = text(pointer(a + 8))
    if name in protocols: return name
    parents = pointer(a + 16)
    protocols[name] = p = {"parents": [], "must": methods(pointer(a + 24)), "may": methods(pointer(a + 40))}
    if parents: p["parents"] = [protocol(pointer(parents + 8 + 8 * i)) for i in range(u32(parents))]
    return name
for name, at in images():  # Metal does not use every protocol it declares: others that do have a copy
    if not re.search("Metal|IOGPU|AGX|MTL|QuartzCore", name): continue
    a, size = sections(at).get("__objc_protolist", (0, 0))
    for i in range(size // 8): protocol(pointer(a + 8 * i))
a, size = metal["__objc_classlist"]
for i in range(size // 8):
    ro = pointer(pointer(a + 8 * i) + 32) & ~7
    lists = pointer(ro + 32)
    names = []
    if lists & 1:  # a list of lists: the class's own and its categories'
        lists &= ~1
        entry, n = u32(lists), u32(lists + 4)
        for k in range(n):
            e = struct.unpack("<q", read(lists + 8 + entry * k, 8))[0]
            offset = e >> 16
            try: names += methods(lists + 8 + entry * k + offset)
            except (KeyError, struct.error): pass
    else: names = methods(lists)
    classes[text(pointer(ro + 24))] = set(names)


def required(name, seen=None):
    seen = set() if seen is None else seen
    if name in seen or name in ("NSObject", "NSCopying"): return {}
    seen.add(name)
    p = protocols[name]
    out = {m: name for m in p["must"]}
    for q in p["parents"]: out = {**required(q, seen), **out}
    return out


have = {}
for line in subprocess.run(["llvm-nm", sys.argv[2]], capture_output=True, text=True, check=True).stdout.splitlines():
    if m := re.search(r" -\[(\w+)(?:\(\w+\))? (.+)\]$", line): have.setdefault(m[1], set()).add(m[2])
pairs = {
    "MTLDevice": ["MTLDevice", "MTLDeviceSPI"], "Buffer": ["MTLBuffer", "MTLBufferSPI"], "Texture": ["MTLTexture", "MTLTextureSPI"],
    "CommandQueue": ["MTLCommandQueue", "MTLCommandQueueSPI"], "CommandBuffer": ["MTLCommandBuffer", "MTLCommandBufferSPI"],
    "RenderCommandEncoder": ["MTLRenderCommandEncoder", "MTLRenderCommandEncoderSPI"], "RecEncoder": ["MTLRenderCommandEncoder", "MTLRenderCommandEncoderSPI"],
    "ComputeCommandEncoder": ["MTLComputeCommandEncoder", "MTLComputeCommandEncoderSPI"], "BlitCommandEncoder": ["MTLBlitCommandEncoder", "MTLBlitCommandEncoderSPI"],
    "RenderPipelineState": ["MTLRenderPipelineState", "MTLRenderPipelineStateSPI"], "ComputePipelineState": ["MTLComputePipelineState", "MTLComputePipelineStateSPI"],
    "DepthStencilState": ["MTLDepthStencilState"], "SamplerState": ["MTLSamplerState", "MTLSamplerStateSPI"], "Function": ["MTLFunction", "MTLFunctionSPI"],
    "Library": ["MTLLibrary", "MTLLibrarySPI"], "Heap": ["MTLHeap", "MTLHeapSPI"], "Fence": ["MTLFence", "MTLFenceSPI"], "Event": ["MTLSharedEvent", "MTLSharedEventSPI"],
    "ArgumentEncoder": ["MTLArgumentEncoder", "MTLArgumentEncoderSPI"], "ParallelRenderEncoder": ["MTLParallelRenderCommandEncoder"], "Architecture": [],
}
inherited = classes["_MTLDevice"]
# who sends a selector (to whatever object): [Q]uartzCore, Sky[L]ight, Core[I]mage, [M]etal itself
users = {}
for mark, name in {"[Q]": "QuartzCore", "[L]": "SkyLight", "[I]": "CoreImage", "[M]": "Metal"}.items():
    a, size = sections(dict(images())[name])["__objc_selrefs"]
    users[mark] = {text(pointer(a + 8 * i)) for i in range(size // 8)}
print(f"Metal and its users: {len(protocols)} protocols; Metal: {len(classes)} classes; _MTLDevice has {len(inherited)} methods of its own")
for short, names in pairs.items():
    mine = have.get("MalumV3D" + short, set())
    names = [n for n in names if n in protocols]
    want = {}
    for n in names: want = {**required(n), **want}
    missing = sorted(set(want) - mine - (inherited if short == "MTLDevice" else set()))
    extra = " after what it inherits" if short == "MTLDevice" else ""
    print(f"\nMalumV3D{short}: {len(mine)} methods; {', '.join(names) or 'no protocol'} require {len(want)}, {len(missing)} missing{extra}")
    for n in dict.fromkeys(want[m] for m in missing):
        print(f"  {n}: " + " ".join(m + "".join(k for k, sent in users.items() if m in sent) for m in missing if want[m] == n))
