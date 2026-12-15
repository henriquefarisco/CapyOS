#include "internal/uefi_loader_internal.h"

BOOLEAN g_uefi_quiet_boot = FALSE;

static VOID cpuid_leaf(UINT32 leaf, UINT32 subleaf, UINT32 *eax, UINT32 *ebx,
                       UINT32 *ecx, UINT32 *edx) {
  UINT32 a = 0, b = 0, c = 0, d = 0;
  __asm__ __volatile__("cpuid"
                       : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                       : "a"(leaf), "c"(subleaf));
  if (eax) *eax = a;
  if (ebx) *ebx = b;
  if (ecx) *ecx = c;
  if (edx) *edx = d;
}

static BOOLEAN uefi_loader_running_on_hyperv(void) {
  UINT32 eax = 0, ebx = 0, ecx = 0, edx = 0;
  char vendor[13];

  cpuid_leaf(1u, 0u, &eax, &ebx, &ecx, &edx);
  if ((ecx & (1u << 31)) == 0u) {
    return FALSE;
  }

  cpuid_leaf(0x40000000u, 0u, &eax, &ebx, &ecx, &edx);
  vendor[0] = (char)(ebx & 0xFFu);
  vendor[1] = (char)((ebx >> 8) & 0xFFu);
  vendor[2] = (char)((ebx >> 16) & 0xFFu);
  vendor[3] = (char)((ebx >> 24) & 0xFFu);
  vendor[4] = (char)(ecx & 0xFFu);
  vendor[5] = (char)((ecx >> 8) & 0xFFu);
  vendor[6] = (char)((ecx >> 16) & 0xFFu);
  vendor[7] = (char)((ecx >> 24) & 0xFFu);
  vendor[8] = (char)(edx & 0xFFu);
  vendor[9] = (char)((edx >> 8) & 0xFFu);
  vendor[10] = (char)((edx >> 16) & 0xFFu);
  vendor[11] = (char)((edx >> 24) & 0xFFu);
  vendor[12] = '\0';

  return vendor[0] == 'M' && vendor[1] == 'i' && vendor[2] == 'c' &&
         vendor[3] == 'r' && vendor[4] == 'o' && vendor[5] == 's' &&
         vendor[6] == 'o' && vendor[7] == 'f' && vendor[8] == 't' &&
         vendor[9] == ' ' && vendor[10] == 'H' && vendor[11] == 'v';
}

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *systab) {
  InitializeLib(image, systab);
  disable_uefi_watchdog(systab);

  EFI_LOADED_IMAGE *self_image = NULL;
  EFI_STATUS self_st = uefi_call_wrapper(systab->BootServices->HandleProtocol,
                                         3, image, &LoadedImageProtocol,
                                         (VOID **)&self_image);
  EFI_STATUS reserve_st = kernel_reserve_fixed_window(systab);

  // Carrega boot config cedo para detectar instalacao anterior.
  {
    EFI_HANDLE early_fs = NULL;
    EFI_FILE_HANDLE early_root = NULL;
    if (!EFI_ERROR(open_boot_volume(image, systab, &early_fs, &early_root)) &&
        early_root) {
      (void)load_boot_config_from_root(early_root);
      uefi_call_wrapper(early_root->Close, 1, early_root);
    }
  }

  // Modo instalador: ISO de instalacao contem um marcador (CAPYOS.INI).
  // Setup preseedado na propria midia nao prova que o disco alvo foi instalado.
  BOOLEAN install_marker = boot_volume_has_marker(image, systab);
  BOOLEAN install_ro = boot_volume_is_readonly(image, systab);
  BOOLEAN install_cdrom = boot_device_is_cdrom(image, systab);
  g_uefi_quiet_boot =
      !install_marker &&
      (!g_runtime_boot_cfg_valid ||
       !(g_runtime_boot_cfg.flags & BOOT_CONFIG_FLAG_HAS_SETUP_DATA) ||
       g_runtime_boot_cfg.splash_enabled);
  if (g_uefi_quiet_boot && systab->ConOut && systab->ConOut->EnableCursor) {
    (void)uefi_call_wrapper(systab->ConOut->EnableCursor, 2, systab->ConOut,
                            FALSE);
  }
  if (!g_uefi_quiet_boot) {
    Print(L"CapyOS UEFI loader: iniciando\r\n");
    if (!EFI_ERROR(self_st) && self_image) {
      Print(L"[UEFI] Loader image base=0x%lx size=0x%lx\r\n",
            (UINT64)(UINTN)self_image->ImageBase,
            (UINT64)self_image->ImageSize);
    }
  }
  if (EFI_ERROR(reserve_st)) {
    Print(L"[UEFI] Aviso: reserva antecipada do kernel@0x%lx (%lu KiB) falhou: %r\r\n",
          (UINT64)KERNEL_FIXED_RESERVE_BASE,
          (UINT64)(KERNEL_FIXED_RESERVE_BYTES / 1024ULL), reserve_st);
  } else if (!g_uefi_quiet_boot) {
    Print(L"[UEFI] Reserva antecipada do kernel: base=0x%lx size=%lu KiB\r\n",
          (UINT64)g_kernel_reserved_base,
          (UINT64)((UINT64)g_kernel_reserved_pages << 2));
  }
  if (install_marker) {
    kernel_release_fixed_window(systab);
    Print(L"[UEFI] Modo instalador detectado (marker=%d readonly=%d cdrom=%d)\r\n",
          install_marker ? 1 : 0, install_ro ? 1 : 0, install_cdrom ? 1 : 0);
    EFI_STATUS ist = installer_run(image, systab);
    if (!EFI_ERROR(ist)) {
      Print(L"[UEFI] Instalador concluiu; aguardando reinicio do firmware.\r\n");
      for (;;) {
        uefi_call_wrapper(systab->BootServices->Stall, 1, 1000 * 1000);
      }
    }
    if (ist == EFI_ABORTED) {
      Print(L"[UEFI] Instalador cancelado pelo usuario; retornando ao firmware "
            L"para a proxima opcao de boot.\r\n");
      uefi_call_wrapper(systab->BootServices->Stall, 1, 1500 * 1000);
      return ist;
    }

    Print(L"[UEFI] Falha no instalador: %r\r\n", ist);
    Print(L"[UEFI] Permanecendo na tela para diagnostico.\r\n");
    for (;;) {
      uefi_call_wrapper(systab->BootServices->Stall, 1, 1000 * 1000);
    }
  }

  EFI_BLOCK_IO_PROTOCOL *runtime_disk = NULL;
  UINT64 runtime_data_lba = 0;
  UINT64 runtime_data_count = 0;
  EFI_BLOCK_IO_PROTOCOL *runtime_disk_raw = NULL;
  UINT64 runtime_data_lba_raw = 0;
  UINT64 runtime_data_count_raw = 0;
  UINT32 runtime_block_size = 0;
  UINT32 runtime_media_id = 0;
  UINT64 runtime_last_lba = 0;
  UINT32 runtime_media_id_raw = 0;
  UINT64 runtime_last_lba_raw = 0;
  struct boot_disk_identity runtime_identity = {0};
  struct boot_slot_attempt_handoff boot_attempt = {0};
  EFI_STATUS runtime_st = choose_runtime_disk_with_data(
      image, &runtime_media_id_raw, systab, &runtime_disk, &runtime_data_lba, &runtime_data_count,
      &runtime_disk_raw, &runtime_data_lba_raw, &runtime_data_count_raw,
      &runtime_identity);
  EFI_PHYSICAL_ADDRESS entry = 0;
  EFI_STATUS st = EFI_ERROR(runtime_st) || !runtime_disk_raw
                      ? EFI_NOT_FOUND
                      : load_kernel_from_ab_store(
                            systab, runtime_disk_raw, runtime_media_id_raw,
                            &runtime_identity, &entry,
                            &boot_attempt);
  if (EFI_ERROR(st)) {
    Print(L"[UEFI] Falha A/B autoritativa: %r\r\n", st);
    /* `%r` alone cannot be acted on. EFI_SECURITY_VIOLATION means the payload
     * read from the slot did not hash to the digest in its header; anything else
     * is a state/geometry refusal. Say which slot was selected so the operator
     * can tell a corrupted payload apart from a loader built against a different
     * slot layout (see the build-variant guard: a loader linked from objects of
     * another generation refuses perfectly good slots). */
    if (st == EFI_SECURITY_VIOLATION) {
      Print(L"[UEFI] slot=%u geracao=%lu: payload nao casa com o SHA-256 do "
            L"header do slot.\r\n",
            boot_attempt.slot, boot_attempt.generation);
      Print(L"[UEFI] Reinstale a partir de uma ISO construida com este mesmo "
            L"loader; ESP e DATA nao foram alterados.\r\n");
    }
    // NÃƒÂ£o retorne ao firmware em caso de erro: isso vira "boot loader failed"
    // no Hyper-V. Mantemos a tela para facilitar debug.
    uefi_call_wrapper(systab->BootServices->Stall, 1, 5 * 1000 * 1000);
    for (;;) {
      uefi_call_wrapper(systab->BootServices->Stall, 1, 1000 * 1000);
    }
  }
  if (!g_uefi_quiet_boot) {
    Print(L"[UEFI] Kernel A/B slot=%u generation=%lu @ 0x%lx\r\n",
          boot_attempt.slot, boot_attempt.generation, entry);
  }
  dbgcon_putc('L');

  // Captura RSDP e framebuffer antes de sair do BootServices
  UINT64 rsdp = 0;
  const CHAR16 *rsdp_src16 = L"none";
  const char *rsdp_src8 = "none";
  EFI_STATUS rsdp_status = find_rsdp(systab, &rsdp);
  if (rsdp_status == EFI_COMPROMISED_DATA) {
    /* An advertised invalid ACPI root must not silently select an older one. */
    rsdp = 0;
    rsdp_src16 = L"invalid-cfg";
    rsdp_src8 = "invalid-cfg";
  } else if (rsdp && rsdp_is_valid_ptr((const VOID *)(UINTN)rsdp)) {
    rsdp_src16 = L"cfg";
    rsdp_src8 = "cfg";
  } else {
    UINT64 mm = 0;
    if (!EFI_ERROR(find_rsdp_memmap(systab, &mm)) && mm &&
        rsdp_is_valid_ptr((const VOID *)(UINTN)mm)) {
      rsdp = mm;
      rsdp_src16 = L"memmap";
      rsdp_src8 = "memmap";
    } else {
      UINT64 scan = 0;
      if (!EFI_ERROR(scan_rsdp(&scan)) && scan) {
        rsdp = scan;
        rsdp_src16 = L"legacy";
        rsdp_src8 = "legacy";
      }
    }
  }

  BOOLEAN rsdp_ok = (rsdp && rsdp_is_valid_ptr((const VOID *)(UINTN)rsdp));
  BOOLEAN rsdp_copied = FALSE;
  UINT64 rsdp_copy = 0;
  if (rsdp_ok && !EFI_ERROR(copy_rsdp_low(systab, rsdp, &rsdp_copy)) &&
      rsdp_copy) {
    rsdp = rsdp_copy;
    rsdp_copied = TRUE;
  }
  if (rsdp_copied) {
    rsdp_ok = rsdp_is_valid_ptr((const VOID *)(UINTN)rsdp);
  }

  if (!g_uefi_quiet_boot) {
    Print(L"[UEFI] RSDP src=%s copied=%d addr=0x%lx valid=%d\r\n", rsdp_src16,
          rsdp_copied ? 1 : 0, rsdp, rsdp_ok ? 1 : 0);
    if (rsdp_ok) {
      const acpi_rsdp_t *r = (const acpi_rsdp_t *)(UINTN)rsdp;
      Print(L"[UEFI] ACPI rev=%u rsdt=0x%x\r\n", (UINT32)r->revision,
            (UINT32)r->rsdt);
      if (r->revision >= 2) {
        Print(L"[UEFI] ACPI xsdt=0x%lx len=%u\r\n", (UINT64)r->xsdt,
              (UINT32)r->length);
      }
    }
  }

  EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
  struct boot_handoff_fb fb = {0};
  if (!EFI_ERROR(get_gop(systab, &gop)) && gop && gop->Mode &&
      gop->Mode->Info) {
    UINT32 cur_w = gop->Mode->Info->HorizontalResolution;
    UINT32 cur_h = gop->Mode->Info->VerticalResolution;
    if ((cur_w < 1280u || cur_h < 720u || cur_w > 1920u || cur_h > 1080u) &&
        gop->Mode->MaxMode > 1u && gop->QueryMode && gop->SetMode) {
      UINT32 best_mode = gop->Mode->Mode;
      UINT32 best_score = 0u;
      for (UINT32 m = 0u; m < gop->Mode->MaxMode; ++m) {
        UINTN info_sz = 0;
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *minfo = NULL;
        EFI_STATUS qst = uefi_call_wrapper(gop->QueryMode, 4, gop, m, &info_sz,
                                           &minfo);
        if (EFI_ERROR(qst) || !minfo) continue;
        if (minfo->PixelFormat != PixelBltOnly) {
          UINT32 mw = minfo->HorizontalResolution;
          UINT32 mh = minfo->VerticalResolution;
          UINT32 score = 0u;
          if (mw == 1280u && mh == 720u) score = 1000u;
          else if (mw == 1280u && mh == 800u) score = 950u;
          else if ((mw == 1366u && mh == 768u) || (mw == 1440u && mh == 900u))
            score = 900u;
          else if (mw == 1600u && mh == 900u) score = 850u;
          else if (mw == 1920u && mh == 1080u) score = 800u;
          else if (mw >= 1280u && mh >= 720u && mw <= 1920u && mh <= 1080u)
            score = 700u;
          if (score > best_score) {
            best_score = score;
            best_mode = m;
          }
        }
        uefi_call_wrapper(systab->BootServices->FreePool, 1, minfo);
      }
      if (best_score > 0u && best_mode != gop->Mode->Mode) {
        (void)uefi_call_wrapper(gop->SetMode, 2, gop, best_mode);
      }
    }
    fb.base = gop->Mode->FrameBufferBase;
    fb.size = (uint32_t)gop->Mode->FrameBufferSize;
    fb.width = gop->Mode->Info->HorizontalResolution;
    fb.height = gop->Mode->Info->VerticalResolution;
    fb.pitch = gop->Mode->Info->PixelsPerScanLine * 4;
    fb.bpp = 32; // GOP usually 32 bpp in BGRA
    if (g_uefi_quiet_boot && gop->Blt) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL splash_bg = {0x13u, 0x17u, 0x0Au, 0x00u};
      (void)uefi_call_wrapper(gop->Blt, 10, gop, &splash_bg, EfiBltVideoFill,
                              0, 0, 0, 0, (UINTN)fb.width, (UINTN)fb.height, 0);
    }
    if (!g_uefi_quiet_boot) {
      Print(L"[UEFI] GOP fb base=0x%lx size=%u %ux%u pitch=%u bpp=%u\r\n",
            (UINT64)fb.base, (UINT32)fb.size, fb.width, fb.height, fb.pitch,
            fb.bpp);
    }
  } else {
    Print(L"[UEFI] AVISO: GOP indisponivel; kernel sem framebuffer.\r\n");
  }

  BOOLEAN hyperv_hybrid_requested = FALSE;
  BOOLEAN boot_services_kept_active = FALSE;

  if (!EFI_ERROR(runtime_st) && runtime_disk && runtime_disk->Media) {
    runtime_block_size = runtime_disk->Media->BlockSize;
    runtime_media_id = runtime_disk->Media->MediaId;
    runtime_last_lba = (UINT64)runtime_disk->Media->LastBlock;
    if (!g_uefi_quiet_boot) {
      Print(L"[UEFI] Runtime disk detectado: block=%u last_lba=%lu data=%lu+%lu\r\n",
            runtime_block_size, runtime_last_lba, runtime_data_lba,
            runtime_data_count);
    }
    if (runtime_disk_raw && runtime_disk_raw->Media) {
      runtime_media_id_raw = runtime_disk_raw->Media->MediaId;
      runtime_last_lba_raw = (UINT64)runtime_disk_raw->Media->LastBlock;
      if (!g_uefi_quiet_boot) {
        Print(L"[UEFI] Runtime raw fallback: block=%u last_lba=%lu data=%lu+%lu\r\n",
              runtime_disk_raw->Media->BlockSize, runtime_last_lba_raw,
              runtime_data_lba_raw, runtime_data_count_raw);
      }
    }
  } else if (!g_uefi_quiet_boot) {
    Print(L"[UEFI] Runtime disk nao detectado (fallback RAM).\r\n");
  }
  hyperv_hybrid_requested =
      (uefi_loader_running_on_hyperv() && runtime_disk &&
       runtime_data_count != 0);
  if (hyperv_hybrid_requested && !g_uefi_quiet_boot) {
    Print(L"[UEFI] Hyper-V detectado; mantendo BootServices ativo para "
          L"EFI BlockIO/SNP no primeiro boot.\r\n");
  }
  if (!g_uefi_quiet_boot) {
    Print(L"[UEFI] Preparando handoff/runtime...\r\n");
  }

  // Alocar handoff e memory map abaixo de 1GiB (compatÃƒÂ­vel com identity map do
  // kernel atual)
  log_file_t logf = {0};
  EFI_STATUS logst;
  if (!g_uefi_quiet_boot) {
    Print(L"[UEFI] Abrindo log de boot...\r\n");
  }
  logst = log_open(image, systab, &logf);
  if (EFI_ERROR(logst)) {
    Print(L"[UEFI] log_open falhou: %r\r\n", logst);
  } else {
    log_write_ascii(&logf, "\r\n[CAPYOS] boot start\r\n");
    log_write_ascii(&logf, "[CAPYOS] kernel entry=");
    log_write_u64_hex(&logf, (UINT64)entry);
    log_write_ascii(&logf, "\r\n[CAPYOS] rsdp=");
    log_write_u64_hex(&logf, rsdp);
    log_write_ascii(&logf, "\r\n[CAPYOS] rsdp.src=");
    log_write_ascii(&logf, rsdp_src8);
    log_write_ascii(&logf, "\r\n[CAPYOS] rsdp.copied=");
    log_write_u64_hex(&logf, rsdp_copied ? 1 : 0);
    log_write_ascii(&logf, "\r\n[CAPYOS] fb.base=");
    log_write_u64_hex(&logf, fb.base);
    log_write_ascii(&logf, "\r\n");

    log_write_ascii(&logf, "[CAPYOS] rsdp.valid=");
    log_write_u64_hex(&logf,
                      rsdp_is_valid_ptr((const VOID *)(UINTN)rsdp) ? 1 : 0);
    log_write_ascii(&logf, "\r\n");
    if (rsdp && rsdp_is_valid_ptr((const VOID *)(UINTN)rsdp)) {
      const UINT8 *p = (const UINT8 *)(UINTN)rsdp;
      const acpi_rsdp_t *r = (const acpi_rsdp_t *)(UINTN)rsdp;
      log_write_ascii(&logf, "[CAPYOS] rsdp.rev=");
      log_write_u64_hex(&logf, (UINT64)r->revision);
      log_write_ascii(&logf, " chk=");
      log_write_u64_hex(&logf, (UINT64)r->checksum);
      log_write_ascii(&logf, " rsdt=");
      log_write_u64_hex(&logf, (UINT64)r->rsdt);
      log_write_ascii(&logf, "\r\n");
      log_write_ascii(&logf, "[CAPYOS] rsdp.sum20=");
      log_write_u64_hex(&logf, (UINT64)sum8_bytes(p, 20));
      log_write_ascii(&logf, " bytes20=");
      log_write_bytes_hex(&logf, p, 20);

      if (r->revision >= 2) {
        UINT32 len = r->length;
        if (len < 36 || len > 4096)
          len = 36;
        log_write_ascii(&logf, "[CAPYOS] rsdp.len=");
        log_write_u64_hex(&logf, (UINT64)len);
        log_write_ascii(&logf, " xsdt=");
        log_write_u64_hex(&logf, (UINT64)r->xsdt);
        log_write_ascii(&logf, " xchk=");
        log_write_u64_hex(&logf, (UINT64)r->ext_checksum);
        log_write_ascii(&logf, " sumlen=");
        log_write_u64_hex(&logf, (UINT64)sum8_bytes(p, (UINTN)len));
        log_write_ascii(&logf, " bytes36=");
        log_write_bytes_hex(&logf, p, 36);
      }
    }
    // IMPORTANTE: feche o arquivo ANTES do GetMemoryMap/ExitBootServices.
    // Qualquer I/O/alloc apÃƒÂ³s GetMemoryMap pode alterar o map_key e causar
    // EFI_INVALID_PARAMETER.
    log_close(&logf);
  }
  if (!g_uefi_quiet_boot) {
    Print(L"[UEFI] Log de boot finalizado; alocando handoff...\r\n");
  }

  EFI_PHYSICAL_ADDRESS max_low = 0x3FFFFFFF;
  struct boot_handoff *handoff = NULL;
  st = uefi_call_wrapper(systab->BootServices->AllocatePages, 4,
                         AllocateMaxAddress, EfiLoaderData, 1, &max_low);
  if (EFI_ERROR(st)) {
    Print(L"[UEFI] AllocatePages(handoff) falhou: %r\r\n", st);
    log_close(&logf);
    return st;
  }
  handoff = (struct boot_handoff *)(UINTN)max_low;
  for (UINTN i = 0; i < sizeof(*handoff); ++i)
    ((UINT8 *)handoff)[i] = 0;
  handoff->magic = BOOT_HANDOFF_MAGIC;
  handoff->version = BOOT_HANDOFF_VERSION;
  handoff->rsdp = rsdp_ok ? rsdp : 0;
  handoff->fb = fb;
  handoff->memmap = 0;
  handoff->memmap_desc_size = 0;
  handoff->memmap_entries = 0;
  handoff->memmap_size = 0;
  handoff->memmap_capacity = 0;
  handoff->efi_block_io = 0;
  handoff->efi_disk_last_lba = 0;
  handoff->data_lba_start = 0;
  handoff->data_lba_count = 0;
  handoff->efi_block_size = 0;
  handoff->efi_media_id = 0;
  handoff->efi_block_io_raw = 0;
  handoff->efi_disk_last_lba_raw = 0;
  handoff->data_lba_start_raw = 0;
  handoff->data_lba_count_raw = 0;
  handoff->efi_media_id_raw = 0;
  handoff->runtime_flags = 0;
  handoff->boot_cfg_flags = 0;
  for (UINTN i = 0; i < sizeof(handoff->boot_keyboard_layout); ++i) {
    handoff->boot_keyboard_layout[i] = 0;
  }
  for (UINTN i = 0; i < sizeof(handoff->boot_language); ++i) {
    handoff->boot_language[i] = 0;
  }
  for (UINTN i = 0; i < sizeof(handoff->boot_volume_key); ++i) {
    handoff->boot_volume_key[i] = 0;
  }
  for (UINTN i = 0; i < sizeof(handoff->boot_hostname); ++i) {
    handoff->boot_hostname[i] = 0;
  }
  for (UINTN i = 0; i < sizeof(handoff->boot_theme); ++i) {
    handoff->boot_theme[i] = 0;
  }
  for (UINTN i = 0; i < sizeof(handoff->boot_admin_username); ++i) {
    handoff->boot_admin_username[i] = 0;
  }
  for (UINTN i = 0; i < sizeof(handoff->boot_admin_password); ++i) {
    handoff->boot_admin_password[i] = 0;
  }
  handoff->boot_splash_enabled = 0;
  handoff->efi_image_handle = 0;
  handoff->efi_map_key = 0;
  if (g_runtime_boot_cfg_valid && g_runtime_boot_cfg.magic == BOOT_CONFIG_MAGIC) {
    handoff->boot_cfg_flags = (UINT32)g_runtime_boot_cfg.flags;
    for (UINTN i = 0; i < sizeof(handoff->boot_keyboard_layout) - 1 &&
                     g_runtime_boot_cfg.keyboard_layout[i];
         ++i) {
      handoff->boot_keyboard_layout[i] = g_runtime_boot_cfg.keyboard_layout[i];
    }
    for (UINTN i = 0; i < sizeof(handoff->boot_language) - 1 &&
                     g_runtime_boot_cfg.language[i];
         ++i) {
      handoff->boot_language[i] = g_runtime_boot_cfg.language[i];
    }
    for (UINTN i = 0; i < sizeof(handoff->boot_volume_key) - 1 &&
                     g_runtime_boot_cfg.volume_key[i];
         ++i) {
      handoff->boot_volume_key[i] = g_runtime_boot_cfg.volume_key[i];
    }
    if (g_runtime_boot_cfg.flags & BOOT_CONFIG_FLAG_HAS_SETUP_DATA) {
      for (UINTN i = 0; i < sizeof(handoff->boot_hostname) - 1 &&
                       g_runtime_boot_cfg.hostname[i];
           ++i) {
        handoff->boot_hostname[i] = g_runtime_boot_cfg.hostname[i];
      }
      for (UINTN i = 0; i < sizeof(handoff->boot_theme) - 1 &&
                       g_runtime_boot_cfg.theme[i];
           ++i) {
        handoff->boot_theme[i] = g_runtime_boot_cfg.theme[i];
      }
      for (UINTN i = 0; i < sizeof(handoff->boot_admin_username) - 1 &&
                       g_runtime_boot_cfg.admin_username[i];
           ++i) {
        handoff->boot_admin_username[i] = g_runtime_boot_cfg.admin_username[i];
      }
      for (UINTN i = 0; i < sizeof(handoff->boot_admin_password) - 1 &&
                       g_runtime_boot_cfg.admin_password[i];
           ++i) {
        handoff->boot_admin_password[i] = g_runtime_boot_cfg.admin_password[i];
      }
      handoff->boot_splash_enabled = g_runtime_boot_cfg.splash_enabled;
    }
  }

  UINTN map_sz = 0, map_key = 0, desc_sz = 0;
  UINT32 desc_ver = 0;
  if (!g_uefi_quiet_boot) {
    Print(L"[UEFI] Handoff alocado; capturando memory map...\r\n");
  }
  dbgcon_putc('s');
  st = uefi_call_wrapper(systab->BootServices->GetMemoryMap, 5, &map_sz, NULL,
                         &map_key, &desc_sz, &desc_ver);
  if (st != EFI_BUFFER_TOO_SMALL || desc_sz == 0) {
    Print(L"[UEFI] GetMemoryMap falhou: %r\r\n", st);
    log_close(&logf);
    return st;
  }
  dbgcon_putc('t');
  if (!g_uefi_quiet_boot) {
    Print(L"[UEFI] Memory map sizing OK: size=%lu desc=%lu\r\n",
          (UINT64)map_sz, (UINT64)desc_sz);
  }

  VOID *map = NULL;
  EFI_PHYSICAL_ADDRESS map_addr = 0;
  UINTN pages = 0;
  UINTN map_capacity = 0;
  BOOLEAN exited_boot_services = FALSE;
  for (UINTN attempt = 0; attempt < 8 && !exited_boot_services; attempt++) {
    UINTN req = map_sz + desc_sz * 64 + 0x4000;
    pages = (req + 0xFFF) >> 12;
    map_addr = 0x3FFFFFFF;
    dbgcon_putc('m');
    st = uefi_call_wrapper(systab->BootServices->AllocatePages, 4,
                           AllocateMaxAddress, EfiLoaderData, pages, &map_addr);
    if (EFI_ERROR(st)) {
      Print(L"[UEFI] AllocatePages(memmap) falhou: %r\r\n", st);
      log_close(&logf);
      return st;
    }
    map = (VOID *)(UINTN)map_addr;
    map_capacity = pages << 12;
    dbgcon_putc('n');
    if (!g_uefi_quiet_boot) {
      Print(L"[UEFI] Memory map buffer reservado addr=0x%lx pages=%lu cap=%lu\r\n",
            (UINT64)map_addr, (UINT64)pages, (UINT64)map_capacity);
    }
    if (hyperv_hybrid_requested) {
      UINTN got = map_capacity;
      dbgcon_putc('H');
      st = uefi_call_wrapper(systab->BootServices->GetMemoryMap, 5, &got, map,
                             &map_key, &desc_sz, &desc_ver);
      if (st == EFI_BUFFER_TOO_SMALL) {
        map_sz = got;
        uefi_call_wrapper(systab->BootServices->FreePages, 2, map_addr, pages);
        map = NULL;
        map_addr = 0;
        pages = 0;
        map_capacity = 0;
        continue;
      }
      if (EFI_ERROR(st)) {
        Print(L"[UEFI] GetMemoryMap(hybrid) falhou: %r\r\n", st);
        log_close(&logf);
        return st;
      }
      map_sz = got;
      boot_services_kept_active = TRUE;
      exited_boot_services = TRUE;
      if (!g_uefi_quiet_boot) {
        Print(L"[UEFI] Handoff hibrido Hyper-V pronto; ExitBootServices sera "
              L"adiado ao kernel.\r\n");
      }
      break;
    }
    if (attempt == 0) {
      if (!g_uefi_quiet_boot) {
        Print(L"[UEFI] Iniciando ExitBootServices (silencio ate o kernel)...\r\n");
      }
    }

    for (UINTN key_attempt = 0; key_attempt < 8; key_attempt++) {
      UINTN got = map_capacity;
      dbgcon_putc('g');
      st = uefi_call_wrapper(systab->BootServices->GetMemoryMap, 5, &got, map,
                             &map_key, &desc_sz, &desc_ver);
      dbgcon_putc('G');
      if (st == EFI_BUFFER_TOO_SMALL) {
        dbgcon_putc('b');
        map_sz = got;
        break;
      }
      if (EFI_ERROR(st)) {
        // GetMemoryMap nao deveria invalidar nada por si so; aqui ainda e
        // seguro chamar Print para diagnostico.
        Print(L"[UEFI] GetMemoryMap(2) falhou: %r\r\n", st);
        log_close(&logf);
        return st;
      }
      map_sz = got;

      /* Janela critica: NENHUM Print/IO/alloc entre o GetMemoryMap final
       * (acima) e o ExitBootServices (abaixo). Qualquer chamada aqui
       * pode invalidar map_key e fazer o EBS travar/abortar. */

      dbgcon_putc('x');
      st = uefi_call_wrapper(systab->BootServices->ExitBootServices, 2, image,
                             map_key);
      dbgcon_putc('X');
      if (!EFI_ERROR(st)) {
        dbgcon_putc('y');
        exited_boot_services = TRUE;
        break;
      }
      dbgcon_putc('e');

      if (st != EFI_INVALID_PARAMETER) {
        /* O EBS falhou de forma nao recuperavel. Nao chame Print aqui:
         * o memory map foi invalidado pelo proprio EBS e Print pode
         * tocar estruturas internas que ja nao sao seguras. Apenas
         * sinalize via debugcon e mantenha o sistema parado. */
        dbgcon_putc('!');
        dbgcon_putc('E');
        dbgcon_putc('B');
        dbgcon_putc('S');
        uefi_call_wrapper(systab->BootServices->Stall, 1, 5 * 1000 * 1000);
        for (;;) {
          uefi_call_wrapper(systab->BootServices->Stall, 1, 1000 * 1000);
        }
      }
    }

    if (!exited_boot_services) {
      uefi_call_wrapper(systab->BootServices->FreePages, 2, map_addr, pages);
      map = NULL;
      map_addr = 0;
      pages = 0;
      map_capacity = 0;
    }
  }
  if (!exited_boot_services) {
    Print(L"[UEFI] ExitBootServices falhou (tentativas excedidas): %r\r\n", st);
    uefi_call_wrapper(systab->BootServices->Stall, 1, 5 * 1000 * 1000);
    for (;;) {
      uefi_call_wrapper(systab->BootServices->Stall, 1, 1000 * 1000);
    }
  }

  handoff->memmap = (UINT64)(UINTN)map;
  handoff->memmap_desc_size = (UINT32)desc_sz;
  handoff->memmap_entries = (UINT32)(map_sz / desc_sz);
  handoff->memmap_size = (UINT64)map_sz;
  handoff->memmap_capacity = (UINT64)(pages << 12);
  handoff->efi_system_table = (UINT64)(UINTN)systab;
  handoff->efi_image_handle = (UINT64)(UINTN)image;
  handoff->efi_map_key = (UINT64)map_key;
  handoff->runtime_flags =
      boot_services_kept_active
          ? (BOOT_HANDOFF_RUNTIME_BOOT_SERVICES_ACTIVE |
             BOOT_HANDOFF_RUNTIME_FIRMWARE_INPUT |
             BOOT_HANDOFF_RUNTIME_FIRMWARE_BLOCK_IO |
             BOOT_HANDOFF_RUNTIME_HYBRID_BOOT)
          : 0;
  handoff->efi_block_io =
      boot_services_kept_active ? (UINT64)(UINTN)runtime_disk : 0;
  handoff->efi_disk_last_lba = runtime_last_lba;
  handoff->data_lba_start = runtime_data_lba;
  handoff->data_lba_count = runtime_data_count;
  handoff->efi_block_size = runtime_block_size;
  handoff->efi_media_id = runtime_media_id;
  handoff->efi_block_io_raw =
      boot_services_kept_active ? (UINT64)(UINTN)runtime_disk_raw : 0;
  handoff->efi_disk_last_lba_raw = runtime_last_lba_raw;
  handoff->data_lba_start_raw = runtime_data_lba_raw;
  handoff->data_lba_count_raw = runtime_data_count_raw;
  handoff->efi_media_id_raw = runtime_media_id_raw;
  handoff->disk_identity = runtime_identity;
  handoff->slot_attempt = boot_attempt;
  dbgcon_putc('h');

  dbgcon_putc('J');
  /* The jump target is the last thing that can still be wrong before the kernel
   * owns the CPU, and after ExitBootServices there is no console left to print
   * it. Trace it on the debug port so a boot that dies before `_start` emits its
   * own 'S' marker still says WHERE it jumped. */
  dbgcon_hex64((UINT64)entry);
  dbgcon_putc('>');
  /* And the first quadword actually present at that address: `_start` begins
   * with `mov r15, rdi; cli`, so a zero here means the text segment is not in
   * memory even though the copy reported success, which is a completely
   * different failure from jumping somewhere else. */
  dbgcon_hex64(*(const volatile UINT64 *)(UINTN)entry);
  dbgcon_putc('>');
  __asm__ __volatile__(
      "mov %0, %%rdi\n\t"
      "jmp *%1\n\t"
      :
      : "r"(handoff), "r"((UINTN)entry)
      : "rdi", "memory");
  __builtin_unreachable();

  for (;;) {
    __asm__ __volatile__("hlt");
  }
}
