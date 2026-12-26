"""Behaviour patches for 24G90, applied before translation. Each checks the original word first.

Most follow ProjectMalum's list for 27.2.1 (MIT); addresses were found again in 24G90 by symbol."""
PACIBSP, NOP, RET = 0xD503237F, 0xD503201F, 0xD65F03C0
def ret(v): return (0x52800000 | v << 5, RET)
PATCHES = [
    # SECURITY: corecrypto hashes its own __TEXT_EXEC, which translation changes. The algorithm self-tests stay on.
    (0xFFFFFE000A1627D8, PACIBSP, ret(0), "corecrypto _fipspost_post_integrity -> 0"),
    # SECURITY: sealed-system root hash; the ramdisk and a trimmed system volume carry no valid seal.
    (0xFFFFFE000A04CFAC, PACIBSP, ret(0), "apfs _authenticate_root_hash -> 0"),
    (0xFFFFFE000A04CDEC, PACIBSP, ret(0), "apfs _is_root_hash_authentication_required -> no"),
    # SECURITY: opening a program checks the hash of its first page as cached, and el2/emul.c rewrites cached pages
    # (pointer authentication), so a second open would fail. Pages are still checked when they come from the disk.
    (0xFFFFFE00083B44F8, 0x370000A8, (NOP,), "parse_machfile, first page: ignore 'tainted'"),
    # SECURITY: el2/emul.c and el2/tramp.c rewrite code pages in place for the Cortex-A72 (pointer authentication, atomics,
    # crypto), so when XNU checks such a page again it finds it "tainted" and kills the process: on the Pi it killed
    # Finder, loginwindow and WindowServer. cs_invalid_page (found by its "final status" message) now lets the page be
    # used and kills nothing: *cs_killed = FALSE, return FALSE. Pages are still hashed when they come from the disk.
    (0xFFFFFE00082DE8A4, PACIBSP, (0xB4000041, 0xB900003F, 0x52800000, RET), "cs_invalid_page -> allow, kill nothing"),
    # No Secure Enclave to supply the blob; without this the call waits forever.
    (0xFFFFFE0008AC27D0, PACIBSP, ret(2), "AppleImage4 __darwin_trap_ignition_get_blob -> ENOENT"),
    # AppleKeyStore: nothing below can be answered without a Secure Enclave, and each call would wait forever.
    (0xFFFFFE0008F793D4, PACIBSP, ret(0), "AppleKeyStore::secureRoot -> false"),
    (0xFFFFFE0008F7544C, 0x52800022, (0x52800002,), "_xart_seed_call: do not wait for the function"),
    (0xFFFFFE0008F754E4, 0x52800022, (0x52800002,), "_xart_seed_storage_call: do not wait"),
    (0xFFFFFE0008F7557C, 0x52800022, (0x52800002,), "_xart_seed_status_call: do not wait"),
    (0xFFFFFE0008F75614, 0x52800022, (0x52800002,), "_xart_locker_call: do not wait"),
    # SECURITY: xART seeds stay in memory with an all-zero derivation key.
    (0xFFFFFE000906B28C, PACIBSP, (RET,), "AppleVirtualPlatformXART::initialize_key -> nothing"),
    (0xFFFFFE000906B424, PACIBSP, (RET,), "AppleVirtualPlatformXART::load -> nothing"),
    (0xFFFFFE000906B798, PACIBSP, (RET,), "AppleVirtualPlatformXART::save -> nothing"),
    # The platform expert stands in for the IOAESAccelerator that AppleImage4 only waits for, never uses here.
    (0xFFFFFE0008AC6F48, 0x97E964B5, (0x97E956BA,), "AppleImage4 _kmod_expert_finalize: do not wait for an AES engine"),
    # SECURITY: skips the secure-root check, whose callback waits for the Secure Enclave.
    (0xFFFFFE00082CA3DC, 0x940C6388, (NOP,), "bsd_init: skip IOSecureBSDRoot"),
    (0xFFFFFE0009ACF554, PACIBSP, ret(0), "AppleFairplayTextCrypter::start -> false (30 s wait each pass)"),
    # AppleVirtIOInputKeyboard's table of Linux key code -> HID usage (one byte each, from 0xFFFFFE00073339CE) has no
    # entry for three keys a USB keyboard has: the ISO key next to left shift (86), print screen (99), forward delete (111).
    (0xFFFFFE0007333A24, 0x00454400, (0x00454464,), "virtio keyboard: KEY_102ND -> ISO key (0x64)"),
    (0xFFFFFE0007333A30, 0x00000054, (0x00004654,), "virtio keyboard: KEY_SYSRQ -> print screen (0x46)"),
    (0xFFFFFE0007333A3C, 0x7F000049, (0x7F004C49,), "virtio keyboard: KEY_DELETE -> forward delete (0x4c)"),
    # Each exception from user mode read SCTLR_EL1 to turn on the pointer-authentication keys (EnIA, EnIB, EnDA, EnDB) if
    # they were off. The read is a stop in the monitor (it keeps macOS's view of SCTLR), some 5000 a second; the A72 has
    # no pointer authentication, so those bits do nothing here. Each of the four vectors now jumps past it (x0 is
    # overwritten right after, by mrs x0, tpidr_el1).
    *[(va, 0xD5381000, (0x14000009,), "EL0 vector: skip enabling pointer authentication keys")
      for va in (0xFFFFFE0007D803E8, 0xFFFFFE0007D805C0, 0xFFFFFE0007D8079C, 0xFFFFFE0007D80978)],
]

# Whole functions replaced by one that needs no crypto extension: (function, replacement, note).
# A string names a function of el1/, built into the stub blob.
REPLACE = [
    (0xFFFFFE000A16DE80, 0xFFFFFE000A173700, "SHA256_compress -> corecrypto's arm64neon version"),
    (0xFFFFFE000A1850E0, 0xFFFFFE000A1699E0, "SHA512_compress_hwassist -> corecrypto's plain version"),
    (0xFFFFFE000A1AD5B0, "sha1_compress", "SHA1_compress -> el1/sha1.c"),
    (0xFFFFFE0008F751BC, "hw_crypt", "AppleVPKeyStore _hw_crypt -> el1/hw_crypt.c"),
    # The Pi's framebuffer as a display: el1/display.c
    (0xFFFFFE0008CD9938, "dsp_gpu_start", "AppleParavirtGPU::start"),
    (0xFFFFFE0008CD004C, "dsp_shared", "AppleParavirtDisplay::setupSharedState"),
    (0xFFFFFE0008CCF884, "dsp_online", "AppleParavirtDisplay::handleHostInterrupt"),
    (0xFFFFFE0008CD45EC, "dsp_swap", "AppleParavirtDisplay::program_hardware_swap_gated"),
    (0xFFFFFE0008CD50C4, "dsp_cursor", "AppleParavirtDisplay::program_hardware_cursor_gated"),
    (0xFFFFFE0008CD3064, "dsp_tick", "AppleParavirtDisplay::start_hardware, block of the frame timer"),
]
