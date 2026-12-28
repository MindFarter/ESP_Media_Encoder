/* The test film and sounds, all made with ESP32_Media_Encoder, kept in the board's flash. */
.macro file name, path
    .section .rodata.\name, "a"
    .balign 4
    .global \name
\name:
    .incbin "\path"
    .global \name\()_end
\name\()_end:
    .byte 0
.endm

file media_film,     "media/bunny.lvv"
file media_click,    "media/click.wav"
file media_mp3,      "media/mp3_256.mp3"
file media_variable, "media/mp3_variable.mp3"
file media_flac,     "media/lossless.flac"
