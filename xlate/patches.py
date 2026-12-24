"""Behaviour patches for 24G90, applied before translation. Each checks the original word first.

Most follow ProjectMalum's list for 27.2.1 (MIT); addresses were found again in 24G90 by symbol."""
PACIBSP, NOP, RET = 0xD503237F, 0xD503201F, 0xD65F03C0
def ret(v): return (0x52800000 | v << 5, RET)
PATCHES = [
    # SECURITY: corecrypto hashes its own __TEXT_EXEC, which translation changes. The algorithm self-tests stay on.
    (0xFFFFFE000A1627D8, PACIBSP, ret(0), "corecrypto _fipspost_post_integrity -> 0"),
    # SECURITY: sealed-system root hash; the ramdisk and a trimmed system volume carry no valid seal.
    (0xFFFFFE000A04CFAC, PACIBSP, ret(0), "apfs _authenticate_root_hash -> 0"),
    # No Secure Enclave to supply the blob; without this the call waits forever.
    (0xFFFFFE0008AC27D0, PACIBSP, ret(2), "AppleImage4 __darwin_trap_ignition_get_blob -> ENOENT"),
]

# Whole functions replaced by one that needs no crypto extension: (function, replacement, note).
# A string names a function of el1/, built into the stub blob.
REPLACE = [
    (0xFFFFFE000A16DE80, 0xFFFFFE000A173700, "SHA256_compress -> corecrypto's arm64neon version"),
    (0xFFFFFE000A1850E0, 0xFFFFFE000A1699E0, "SHA512_compress_hwassist -> corecrypto's plain version"),
    (0xFFFFFE000A1AD5B0, "sha1_compress", "SHA1_compress -> el1/sha1.c"),
]
