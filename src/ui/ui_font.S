/* The Inter font, built into the app. Its license is assets/fonts/Inter-LICENSE.txt. */
#ifndef CPPDESK_UI_FONT
#define CPPDESK_UI_FONT "assets/fonts/InterVariable.ttf"
#endif

// Mach-O puts a leading underscore on C names
#ifdef __APPLE__
#define SYMBOL(name) _##name
#else
#define SYMBOL(name) name
#endif

#if defined(_WIN32)
    .section .rdata, "dr"
#elif defined(__APPLE__)
    .section __TEXT,__const
#else
    .section .rodata
#endif
    .balign 16
    .globl SYMBOL(kUiFont)
    .globl SYMBOL(kUiFontEnd)
SYMBOL(kUiFont):
    .incbin CPPDESK_UI_FONT
SYMBOL(kUiFontEnd):
    .byte 0

#ifdef __ELF__
    .section .note.GNU-stack, "", %progbits
#endif
