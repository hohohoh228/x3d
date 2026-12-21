/* Embeds assets/x3d.ico into the Windows installer as read-only data. */
    .section .rdata,"dr"
    .balign 16
    .globl kEmbeddedIcon
kEmbeddedIcon:
    .incbin "assets/x3d.ico"
    .globl kEmbeddedIconEnd
kEmbeddedIconEnd:
