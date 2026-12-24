/* QEMU plugin: report code executed from cache lines that were written and never cleaned with DC CVAU/CIVAC.
 * QEMU has no caches, so a missing clean only shows up on the real Cortex-A72. TCG translates code again
 * after it is modified, so checking at translation time is enough. */
#include <glib.h>
#include <stdio.h>
#include <string.h>
#include <qemu-plugin.h>
QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
#define TOP 0x80000000ULL
static uint8_t *dirty; static struct qemu_plugin_register *reg[32]; static uint64_t reports, el0;
static void store(unsigned c, qemu_plugin_meminfo_t mi, uint64_t va, void *u) {
    struct qemu_plugin_hwaddr *h = qemu_plugin_get_hwaddr(mi, va);
    if (!h || qemu_plugin_hwaddr_is_io(h)) return;
    uint64_t pa = qemu_plugin_hwaddr_phys_addr(h), n = 1u << qemu_plugin_mem_size_shift(mi);
    if (pa < TOP) { dirty[pa >> 6] = 1; dirty[(pa + n - 1) >> 6] = 1; }
}
static uint64_t xreg(int n) {
    if (n == 31) return 0;
    GByteArray *b = g_byte_array_new(); uint64_t v = 0;
    if (reg[n] && qemu_plugin_read_register(reg[n], b) >= 8) memcpy(&v, b->data, 8);
    g_byte_array_free(b, TRUE); return v;
}
static void clean(unsigned c, void *u) {
    uint64_t pa; if (qemu_plugin_translate_vaddr(xreg((int)(uintptr_t)u), &pa) && pa < TOP) dirty[pa >> 6] = 0;
}
static void tb(qemu_plugin_id_t id, struct qemu_plugin_tb *t) {
    size_t n = qemu_plugin_tb_n_insns(t); uint64_t last = ~0ULL;
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *in = qemu_plugin_tb_get_insn(t, i); uint32_t w = 0; qemu_plugin_insn_data(in, &w, 4);
        qemu_plugin_register_vcpu_mem_cb(in, store, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_W, NULL);
        if ((w & ~31u) == 0xd50b7b20 || (w & ~31u) == 0xd50b7e20)          /* DC CVAU, DC CIVAC */
            qemu_plugin_register_vcpu_insn_exec_cb(in, clean, QEMU_PLUGIN_CB_R_REGS, (void *)(uintptr_t)(w & 31));
        uint64_t va = qemu_plugin_insn_vaddr(in), pa;
        if (va >> 6 == last || !qemu_plugin_translate_vaddr(va, &pa) || pa >= TOP) continue;
        last = va >> 6;
        if (dirty[pa >> 6]) {
            if (!(va >> 55 & 1) && va >= 0x400000) el0++;
            if (reports++ < 8) fprintf(stderr, "[icache] stale code va=%#lx pa=%#lx\n", va, pa);
        }
    }
}
static void vcpu(qemu_plugin_id_t id, unsigned c) {
    if (c) return;
    GArray *a = qemu_plugin_get_registers();
    for (guint i = 0; i < a->len; i++) {
        qemu_plugin_reg_descriptor *d = &g_array_index(a, qemu_plugin_reg_descriptor, i); int n;
        if (d->name[0] == 'x' && sscanf(d->name + 1, "%d", &n) == 1 && n < 31) reg[n] = d->handle;
    }
    g_array_free(a, TRUE);
}
static void end(qemu_plugin_id_t id, void *u) { fprintf(stderr, "[icache] %lu stale lines executed, %lu in user programs\n", reports, el0); }
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv) {
    dirty = calloc(TOP >> 6, 1);
    qemu_plugin_register_vcpu_init_cb(id, vcpu); qemu_plugin_register_vcpu_tb_trans_cb(id, tb); qemu_plugin_register_atexit_cb(id, end, NULL);
    return 0;
}
