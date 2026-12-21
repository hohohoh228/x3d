/* Embeds build/win/cs2-cheat.exe into the Windows installer as read-only data. */
    .section .rdata,"dr"
    .balign 16
    .globl kEmbeddedCheat
kEmbeddedCheat:
    .incbin "build/win/cs2-cheat.exe"
    .globl kEmbeddedCheatEnd
kEmbeddedCheatEnd:
