/* Embeds build/win/x3d.exe into the Windows installer as read-only data. */
    .section .rdata,"dr"
    .balign 16
    .globl kEmbeddedX3D
kEmbeddedX3D:
    .incbin "build/win/x3d.exe"
    .globl kEmbeddedX3DEnd
kEmbeddedX3DEnd:
