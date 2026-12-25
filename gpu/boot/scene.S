    .section .rodata.scene, "a"
    .balign 16
    .globl scene_start, scene_end
scene_start:
    .incbin "scene.bin"
scene_end:
