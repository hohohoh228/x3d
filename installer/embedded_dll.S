/* Embeds build/win/cs2-cheat.dll into the Windows installer as read-only data. */
    .section .rdata,"dr"
    .balign 16
    .globl kEmbeddedDll
kEmbeddedDll:
    .incbin "build/win/cs2-cheat.dll"
    .globl kEmbeddedDllEnd
kEmbeddedDllEnd:
