.section .rodata
.balign 16
.global capyos_wp_igarape_start, capyos_wp_igarape_end
capyos_wp_igarape_start:
#if !defined(CAPYOS_MIGRATION_BRIDGE)
.incbin "assets/display/wallpapers/igarape.jpg"
#endif
capyos_wp_igarape_end:

.balign 16
.global capyos_wp_vazante_start, capyos_wp_vazante_end
capyos_wp_vazante_start:
#if !defined(CAPYOS_MIGRATION_BRIDGE)
.incbin "assets/display/wallpapers/vazante.jpg"
#endif
capyos_wp_vazante_end:

.balign 16
.global capyos_wp_buriti_start, capyos_wp_buriti_end
capyos_wp_buriti_start:
#if !defined(CAPYOS_MIGRATION_BRIDGE)
.incbin "assets/display/wallpapers/buriti.jpg"
#endif
capyos_wp_buriti_end:

.balign 16
.global capyos_icons_pack_start, capyos_icons_pack_end
capyos_icons_pack_start:
#if !defined(CAPYOS_MIGRATION_BRIDGE)
.incbin "assets/display/icons_pack.bin"
#endif
capyos_icons_pack_end:

.balign 16
.global capyos_cursors_pack_start, capyos_cursors_pack_end
capyos_cursors_pack_start:
#if !defined(CAPYOS_MIGRATION_BRIDGE)
.incbin "assets/display/cursors_pack.bin"
#endif
capyos_cursors_pack_end:

.balign 16
.global capyos_font_noto_pack_start, capyos_font_noto_pack_end
capyos_font_noto_pack_start:
#if !defined(CAPYOS_MIGRATION_BRIDGE)
.incbin "assets/display/font_noto_pack.bin"
#endif
capyos_font_noto_pack_end:

.section .note.GNU-stack,"",@progbits
