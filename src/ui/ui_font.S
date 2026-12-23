/* The Inter font, built into the app. Its license is assets/fonts/Inter-LICENSE.txt. */
#ifndef CPPDESK_UI_FONT
#define CPPDESK_UI_FONT "assets/fonts/InterVariable.ttf"
#endif

#ifdef _WIN32
    .section .rdata, "dr"
#else
    .section .rodata
#endif
    .balign 16
    .globl kUiFont
    .globl kUiFontEnd
kUiFont:
    .incbin CPPDESK_UI_FONT
kUiFontEnd:
    .byte 0

#ifdef __ELF__
    .section .note.GNU-stack, "", %progbits
#endif
