.section .rodata
.align 8
.global capybrowser_font_noto_start
.global capybrowser_font_noto_end
capybrowser_font_noto_start:
.incbin "assets/display/font_noto_pack.bin"
capybrowser_font_noto_end:
.align 8
.global capybrowser_font_arabic_start
.global capybrowser_font_arabic_end
capybrowser_font_arabic_start:
.incbin "assets/display/font_noto_arabic.ttf"
capybrowser_font_arabic_end:
.align 8
.global capybrowser_font_cjk_start
.global capybrowser_font_cjk_end
capybrowser_font_cjk_start:
.incbin "assets/display/font_cjk_fallback.bin"
capybrowser_font_cjk_end:
.section .note.GNU-stack,"",@progbits
