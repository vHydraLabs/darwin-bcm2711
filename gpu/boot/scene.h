/* The recorded jobs of the boot test (record.c writes them, v3dtest.c runs them): 32-bit words, an operation and its
 * arguments. Addresses are physical and the same for the GPU. */
#pragma once
enum {
    SCENE_END,    /* or the end of the loop */
    SCENE_TEST,   /* length in words, name padded with zeroes: what the next checks belong to */
    SCENE_WRITE,  /* address, words, data */
    SCENE_CSD,    /* cfg[7] */
    SCENE_TFU,    /* icfg, iia, iis, ica, iua, ioa, ios */
    SCENE_CL,     /* bcl start, end, rcl start, end, qma, qms, qts */
    SCENE_EXPECT, /* address, words, data */
    SCENE_PIXEL,  /* address, 0xffRRGGBB, tolerance per channel */
    SCENE_SHOW,   /* address, width, height, bytes per row */
    SCENE_LOOP,   /* from here to the end, again and again */
    SCENE_MAGIC = 0x34443356,
    SCENE_MEMORY = 0x1b000000, /* zeroed before the start */
    SCENE_MEMORY_BYTES = 0x02000000,
};
