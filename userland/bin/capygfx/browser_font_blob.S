.section .rodata
.align 8
.global capybrowser_font_noto_start
.global capybrowser_font_noto_end
capybrowser_font_noto_start:
.incbin "assets/display/font_noto_pack.bin"
capybrowser_font_noto_end:
.section .note.GNU-stack,"",@progbits
