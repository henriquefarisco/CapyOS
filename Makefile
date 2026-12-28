# Diretorios basicos
BUILD     = build
BUILD_GEN = $(BUILD)/generated
SRC_DIR   = src
BEARSSL_DIR = third_party/bearssl
CURRENT_UID := $(shell id -u 2>/dev/null || echo unknown)
CURRENT_GID := $(shell id -g 2>/dev/null || echo unknown)
ALLOW_ROOT_BUILD ?= 0
ifeq ($(CURRENT_UID),0)
  ifneq ($(ALLOW_ROOT_BUILD),1)
    $(error Refusing to run make as root; run as your normal user to avoid root-owned build artifacts)
  endif
endif
ifneq ($(wildcard $(BUILD)),)
  ifneq ($(shell test -w "$(BUILD)" -a -x "$(BUILD)" && echo ok),ok)
    $(error $(BUILD) is not writable by the current user; fix ownership with: sudo chown -R $(CURRENT_UID):$(CURRENT_GID) $(BUILD))
  endif
endif
BEARSSL_SRCS := $(filter-out $(BEARSSL_DIR)/src/rand/sysrng.c,$(shell find $(BEARSSL_DIR)/src -type f -name '*.c' | sort))
BEARSSL_OBJS := $(patsubst $(BEARSSL_DIR)/%.c,$(BUILD)/x86_64/third_party/bearssl/%.o,$(BEARSSL_SRCS))

# Trilhas legadas BIOS/x86_32 removidas: build/release oficiais sao UEFI/x86_64.
CROSS64 ?= x86_64-elf
TOOLCHAIN64 ?= host

# Toolchain 64-bit
# Caminho oficial suportado em Linux/WSL host: make all64 iso-uefi
# No WSL, alguns builds do x86_64-linux-gnu-ld.gold abortam no link do kernel.
# O host toolchain (x86_64-linux-gnu-*) fica como padrao; use TOOLCHAIN64=elf
# apenas quando quiser forcar a toolchain cruzada.
ifeq ($(TOOLCHAIN64),elf)
  ifeq ($(shell which $(CROSS64)-gcc 2>/dev/null),)
    $(error TOOLCHAIN64=elf requires $(CROSS64)-gcc in PATH; run the OS dependency installer or set CROSS64 to an installed cross-toolchain prefix)
  else
    CC64      := $(CROSS64)-gcc
    ifeq ($(origin LD64), undefined)
      LD64 := $(CROSS64)-ld
    endif
    OBJCOPY64 := $(CROSS64)-objcopy
    AR64      := $(CROSS64)-ar
    STACKPROTECT64 := -fstack-protector-strong
    $(info [build] Using $(LD64) for kernel linking; set LD64=$(CROSS64)-ld to force the cross linker)
  endif
else
  CC64      := x86_64-linux-gnu-gcc
  ifeq ($(origin LD64), undefined)
    LD64 := x86_64-linux-gnu-ld
  endif
  OBJCOPY64 := x86_64-linux-gnu-objcopy
  AR64      := x86_64-linux-gnu-ar
  STACKPROTECT64 := -fno-stack-protector
  $(info [build] Using x86_64-linux-gnu host toolchain by default; set TOOLCHAIN64=elf to force x86_64-elf-*)
  $(info [build] Host toolchain disables kernel stack protector; x86_64-linux-gnu emits TLS canary reads via %fs:0x28 in freestanding code)
endif
CFLAGS64  := -ffreestanding -O2 -Wall -Wextra -m64 -march=x86-64 -mtune=generic -mcmodel=small -mno-red-zone -fno-asynchronous-unwind-tables -fno-unwind-tables -fcf-protection=none -fno-pic -fno-pie -fno-plt -fno-omit-frame-pointer -fno-optimize-sibling-calls -fno-strict-aliasing -fno-tree-vectorize -ffunction-sections -fdata-sections $(STACKPROTECT64) -Iinclude -Isrc -I$(BUILD_GEN) -I$(BEARSSL_DIR)/inc -I$(BEARSSL_DIR)/src -Ithird_party/tinf
# Bug fix critico (2026-05-05 sessao 4b): habilita preemptive
# scheduler por default. Sem essa flag, `scheduler_set_running(1)`
# nunca e chamado, `task_yield()` vira no-op, e tasks adicionadas
# ao run_queue NUNCA sao escalonadas. Resultado pre-fix: tasks
# ring 3 spawnadas via scheduler_add permaneciam no run_queue sem
# ser picked. Este comentario fica como justificativa historica
# do default ON para processos userland futuros.
# Ver kernel/scheduler.c::scheduler_yield e
# arch/x86_64/preemptive_boot.c::capyos_preemptive_mark_running.
CFLAGS64  += -DCAPYOS_PREEMPTIVE_SCHEDULER
CFLAGS64  += -DCAPYOS_HAVE_USB_AUDIO_OUTPUT
CAPYOS_LOCAL_MODULES ?= 0
CAPYPKG_LOCAL_BUNDLE_BASE_URL ?= https://local.capyos.invalid/capypkg/
CAPYPKG_LOCAL_INDEX_URL := $(CAPYPKG_LOCAL_BUNDLE_BASE_URL)modules-index.txt
ifeq ($(CAPYOS_LOCAL_MODULES),1)
  CFLAGS64 += -DCAPYOS_LOCAL_CAPYPKG_BUNDLE -DCAPYOS_DEFAULT_MODULES_INDEX_URL=\"$(CAPYPKG_LOCAL_INDEX_URL)\"
  $(info [build] CAPYOS_LOCAL_MODULES=1: embedding local capypkg bundle for lab ISO)
endif
# ── Etapa 8 lab gate: signed A/B update cycle (alpha.319) ───────────────────
# The production update trust anchor is an offline Ed25519 key that can never
# enter an automated gate, so the signed apply/reboot/confirm/rollback cycle is
# proven with a throwaway key generated per run. Setting the hex swaps the
# manifest trust anchor AND relaxes payload_url to plain http:// (the kernel TLS
# stack always verifies the peer, so a hermetic host server cannot serve https).
# A kernel built this way is NOT shippable: iso-uefi refuses the resulting ELF
# unless the caller is the smoke target itself (ISO_REUSE_X64_VARIANT=1), and the
# variant fingerprint in prepare-x64-toolchain forces a rebuild on the way back.
CAPYOS_UPDATE_LAB_TRUST_KEY_HEX ?=
CAPYOS_UPDATE_LAB_MANIFEST_URL ?=
ifneq ($(strip $(CAPYOS_UPDATE_LAB_TRUST_KEY_HEX)),)
  ifeq ($(strip $(CAPYOS_UPDATE_LAB_MANIFEST_URL)),)
    $(error CAPYOS_UPDATE_LAB_TRUST_KEY_HEX requires CAPYOS_UPDATE_LAB_MANIFEST_URL)
  endif
  CFLAGS64 += -DCAPYOS_UPDATE_LAB_TRUST_KEY_HEX=\"$(strip $(CAPYOS_UPDATE_LAB_TRUST_KEY_HEX))\" \
              -DCAPYOS_UPDATE_LAB_MANIFEST_URL=\"$(strip $(CAPYOS_UPDATE_LAB_MANIFEST_URL))\"
  $(info [build] LAB update trust anchor enabled; this kernel must never ship)
endif
# EXTRA_CFLAGS64 is appended last so callers can flip build-time
# feature flags without editing CFLAGS64 in place. Examples:
#   make all64 EXTRA_CFLAGS64='-DCAPYOS_BOOT_RUN_HELLO'
# The build-variant guard in prepare-x64-toolchain fingerprints these flags and
# invalidates x64/userland artifacts whenever the effective configuration moves.
CAPYOS_CAPYPKG_DOWNLOAD_WORKERS ?= 4
CFLAGS64  += -DCAPYOS_CAPYPKG_DOWNLOAD_WORKERS=$(CAPYOS_CAPYPKG_DOWNLOAD_WORKERS)
CFLAGS64  += $(EXTRA_CFLAGS64)
DEPFLAGS64 := -MMD -MP
LDFLAGS64 := -nostdlib -z noexecstack --gc-sections

# ── alpha.241 modular build profile ─────────────────────────────────────────
# PROFILE selects which subsystems are linked into the kernel ELF:
#   full      (default) — kernel + services + desktop session + apps
#   core-only           — kernel + services + capysh only; desktop+apps off
#
# Desktop session, window manager and apps source code is OWNED by the
# sibling CapyUI repo (since alpha.241). When CAPYUI_DIR points at a
# valid sibling checkout the cross-repo compile path is used. When the
# sibling is absent OR the migration has not been applied yet (run
# `python3 tools/scripts/migrate_to_capyui.py --apply` to do it), the
# build falls back to the legacy in-tree copies so existing checkouts
# keep working during the transition.
PROFILE ?= full
ifneq ($(PROFILE),full)
  ifneq ($(PROFILE),core-only)
    $(error Unknown PROFILE=$(PROFILE); expected full or core-only)
  endif
endif

# Keep this path relative by default. GNU Make's path functions split on
# whitespace, and this workspace commonly lives under "Área de trabalho".
CAPYUI_DIR ?= ../CapyUI
ifneq ($(strip $(CAPYUI_DIR)),)
  ifneq ($(wildcard $(CAPYUI_DIR)/src/desktop/desktop_runtime.c),)
    $(info [build] CapyUI sibling detected; sourcing desktop+window+apps from $(CAPYUI_DIR)/src/)
    DESKTOP_SRC_ROOT := $(CAPYUI_DIR)/src/desktop
    WINDOW_SRC_ROOT  := $(CAPYUI_DIR)/src/window
    APPS_SRC_ROOT    := $(CAPYUI_DIR)/src/apps
  else
    $(info [build] CapyUI present but desktop subtree not migrated yet; using in-tree fallback)
    DESKTOP_SRC_ROOT := $(SRC_DIR)/gui/desktop
    WINDOW_SRC_ROOT  := $(SRC_DIR)/gui/window
    APPS_SRC_ROOT    := $(SRC_DIR)/apps
  endif
else
  $(info [build] CapyUI sibling not found at ../CapyUI; using in-tree desktop sources)
  DESKTOP_SRC_ROOT := $(SRC_DIR)/gui/desktop
  WINDOW_SRC_ROOT  := $(SRC_DIR)/gui/window
  APPS_SRC_ROOT    := $(SRC_DIR)/apps
endif

ifeq ($(PROFILE),core-only)
  CFLAGS64 += -DCAPYOS_PROFILE_CORE_ONLY
  $(info [build] PROFILE=core-only: kernel ELF will NOT include desktop+window+apps)
endif

# Etapa 7 / Slice 7.5 (alpha.308): o navegador grafico (blob capygfx) passa a
# ser PADRAO no perfil full. O campo alpha.307 mostrou que a variavel sozinha
# so LINKAVA o blob -- o define C nunca chegava aos TUs do kernel (so os smoke
# targets passavam EXTRA_CFLAGS64), entao `open-browser-graphical` respondia
# "not built into this kernel" mesmo em builds do operador com a variavel
# setada. O wiring correto vive aqui: a variavel liga o define do kernel
# (embedded_progs + kernel_spawn_capygfx_desktop + comando de shell) e o blob
# e linkado mais abaixo (CAPYOS64_OBJS). Para desabilitar explicitamente:
# make ... CAPYOS_DESKTOP_GRAPHICAL_BROWSER= (vazio).
ifneq ($(PROFILE),core-only)
CAPYOS_DESKTOP_GRAPHICAL_BROWSER ?= 1
endif
ifneq (,$(CAPYOS_DESKTOP_GRAPHICAL_BROWSER))
CFLAGS64 += -DCAPYOS_DESKTOP_GRAPHICAL_BROWSER
endif

CAPYUI_WIDGET_DIR :=
CAPYUI_DISPLAY_ADAPTER_OBJS :=
ifneq ($(PROFILE),core-only)
  ifneq ($(strip $(CAPYUI_DIR)),)
    ifneq ($(wildcard $(CAPYUI_DIR)/src/widget/capy_display_list.h),)
      CAPYUI_WIDGET_DIR := $(CAPYUI_DIR)/src/widget
      CAPYUI_DISPLAY_ADAPTER_OBJS := \
        $(BUILD)/x86_64/gui/widgets/context_menu_display_list.o \
        $(BUILD)/x86_64/gui/widgets/inline_prompt_display_list.o \
        $(BUILD)/x86_64/gui/widgets/terminal_display_list.o \
        $(BUILD)/x86_64/gui/widgets/widget_display_list.o
      CFLAGS64 += -DCAPYOS_HAVE_CAPYUI_WIDGET -I$(CAPYUI_WIDGET_DIR)
      $(info [build] CapyUI widget display-list detected at $(CAPYUI_WIDGET_DIR))
    endif
  endif
endif

# ── CapyAI assistant core (capy-ai-core ABI) ───────────────────────────────
# When the ../CapyAI sibling is present, compile its portable freestanding
# inference core (src/core/*.c) INTO THE KERNEL ELF and enable the `capyai`
# shell command + executor adapter (src/services/capyai). Absent sibling ->
# capyai_command.c compiles to a stub. Same decoupling discipline as the
# CapyUI widget / capy-browser-core sibling detection: headers reached via -I,
# never copied into src/; the trained model is a future capypkg override of the
# built-in default (module org.capyos.ai.assistant).
CAPYAI_DIR ?= ../CapyAI
CAPYAI_OBJS :=
ifneq ($(strip $(CAPYAI_DIR)),)
  ifneq ($(wildcard $(CAPYAI_DIR)/src/core/capy_ai_core.h),)
    CFLAGS64 += -DCAPYOS_HAVE_CAPYAI -I$(CAPYAI_DIR)/src/core
    CAPYAI_OBJS := \
        $(BUILD)/x86_64/capyai-core/capy_ai_tokenize.o \
        $(BUILD)/x86_64/capyai-core/capy_ai_predict.o \
        $(BUILD)/x86_64/capyai-core/capy_ai_slots.o \
        $(BUILD)/x86_64/services/capyai/capyai_plan.o \
        $(BUILD)/x86_64/services/capyai/capyai_policy.o \
        $(BUILD)/x86_64/services/capyai/capyai_execute.o \
        $(BUILD)/x86_64/services/capyai/capyai_sequence.o \
        $(BUILD)/x86_64/services/capyai/capyai_native_files.o \
        $(BUILD)/x86_64/services/capyai/capyai_native_ops.o \
        $(BUILD)/x86_64/services/capyai/capyai_summary.o \
        $(BUILD)/x86_64/services/capyai/capyai_async.o
    CAPYAI_FG_CATALOG := $(wildcard $(CAPYAI_DIR)/src/core/capy_functiongemma_catalog.inc)
    ifneq ($(CAPYAI_FG_CATALOG),)
      CAPYAI_FG_BUNDLE_BASE ?= $(strip $(file <.github/release-policy/functiongemma-origin.txt))
      CFLAGS64 += -DCAPYOS_HAVE_FUNCTIONGEMMA
      CAPYAI_OBJS += $(BUILD)/x86_64/services/capyai/capyai_model_store.o \
          $(BUILD)/x86_64/services/capyai/capyai_model_broker.o \
          $(BUILD)/x86_64/services/capyai/capyai_model_slots.o \
          $(BUILD)/x86_64/services/capyai/capyai_model_route.o \
          $(BUILD)/x86_64/capyai-core/capy_functiongemma_lexical.o
      ifneq ($(strip $(CAPYAI_FG_BUNDLE_BASE)),)
        CFLAGS64 += -DCAPYOS_FUNCTIONGEMMA_DELIVERY
        CAPYAI_OBJS += $(BUILD)/x86_64/capyai/selector.json.o $(BUILD)/x86_64/capyai/selector.safetensors.o
        CAPYAI_OBJS += $(BUILD)/x86_64/services/capyai/capyai_model_delivery.o
      endif
    endif
    $(info [build] CapyAI core detected at $(CAPYAI_DIR)/src/core (capyai enabled))
    # When the CapyAI repo has a trained CapyOS model artifact, embed it (objcopy
    # -> .rodata blob) so the kernel uses the real trained model instead of the
    # built-in hand-authored default. Absent -> the built-in default is used.
    CAPYAI_MODEL_SRC := $(CAPYAI_DIR)/capyai/data/model-capyos.capyaicore
    ifneq ($(wildcard $(CAPYAI_MODEL_SRC)),)
      CFLAGS64 += -DCAPYOS_CAPYAI_EMBED_MODEL
      CAPYAI_OBJS += $(BUILD)/x86_64/capyai/capyai_model_blob.o
      $(info [build] CapyAI trained model detected; embedding $(CAPYAI_MODEL_SRC))
    else
      $(info [build] CapyAI trained model absent; capyai uses the built-in default)
    endif
  else
    $(info [build] CapyAI present but core (src/core/capy_ai_core.h) absent; capyai stub only)
  endif
else
  $(info [build] CapyAI sibling not set; capyai stub only)
endif

ifneq ($(strip $(CAPYAI_FG_BUNDLE_BASE)),)
  ifeq ($(strip $(CAPYAI_FG_CATALOG)),)
    $(error CAPYAI_FG_BUNDLE_BASE requires a CapyAI sibling with the pinned FunctionGemma catalogue)
  endif
endif

# Toolchain EFI (gnu-efi)
EFI_PREFIX ?= $(shell if [ -f /usr/include/efi/efi.h ]; then printf /usr; elif command -v brew >/dev/null 2>&1; then brew --prefix gnu-efi 2>/dev/null; elif [ -d /opt/homebrew/opt/gnu-efi ]; then printf /opt/homebrew/opt/gnu-efi; elif [ -d /usr/local/opt/gnu-efi ]; then printf /usr/local/opt/gnu-efi; elif [ -d /opt/brew-master/opt/gnu-efi ]; then printf /opt/brew-master/opt/gnu-efi; fi)
EFI_INCLUDE_DIR := $(EFI_PREFIX)/include/efi
EFI_LIB_DIR := $(EFI_PREFIX)/lib
# The gnu-efi loader is a host ABI artifact, not freestanding kernel code.
# Keep it independent from TOOLCHAIN64=elf: x86_64-elf has no host libc
# headers and cannot compile gnu-efi from a clean tree.
EFI_CC ?= $(HOST_CC)
EFI_LD ?= x86_64-linux-gnu-ld
EFI_OBJCOPY ?= x86_64-linux-gnu-objcopy
# UEFI runs with firmware interrupts enabled. SysV's 128-byte red zone is not
# preserved by hardware interrupt frames, so leaf helpers (SHA/copy included)
# must own real stack storage or their locals are corrupted nondeterministically.
EFI_CFLAGS := -march=x86-64 -mtune=generic -I$(EFI_INCLUDE_DIR) -I$(EFI_INCLUDE_DIR)/x86_64 -Iinclude -Isrc -fno-stack-protector -fcf-protection=none -fpic -fshort-wchar -mno-red-zone -DEFI_FUNCTION_WRAPPER -DCAPYOS_UEFI_LOADER
EFI_LDFLAGS := -nostdlib -znocombreloc -shared -Bsymbolic -L$(EFI_LIB_DIR) -T $(EFI_LIB_DIR)/elf_x86_64_efi.lds
EFI_LIBS := $(EFI_LIB_DIR)/crt0-efi-x86_64.o -lefi -lgnuefi

# --- Host compiler (used by C host tools and unit tests) ---
HOST_CC     ?= gcc
HOST_TOOL_CFLAGS ?= -std=c99 -Wall -Wextra -Iinclude -Itools/host/include -Ithird_party/tinf

# Ferramentas host C (substituem scripts Python).
GEN_MANIFEST_HOST := $(BUILD)/tools/gen_manifest
MK_EFIBOOT_HOST := $(BUILD)/tools/mk_efiboot_img
GEN_BOOT_CONFIG := $(BUILD)/tools/gen_boot_config
MANIFEST64 := $(BUILD)/manifest.bin
BOOT_CONFIG_BIN := $(BUILD)/boot_config.bin

BOOT_LAYOUT ?= us
BOOT_LANGUAGE ?= en
BOOT_HOSTNAME ?=
BOOT_THEME ?=
BOOT_ADMIN_USER ?=
BOOT_ADMIN_PASS ?=
BOOT_SPLASH ?=

# Artefatos 64-bit (UEFI/long mode)
CAPYOS_ELF64    = $(BUILD)/capyos64.bin
UEFI_LOADER     = $(BUILD)/boot/uefi_loader.efi
UEFI_LOADER_ELF = $(BUILD)/boot/uefi_loader.so
LINKER64_SCRIPT = $(SRC_DIR)/arch/x86_64/linker64.ld

# Build 64-bit: entry64 + kernel_main64 + drivers + core + fs + shell + security
CAPYOS64_OBJS = \
	$(BUILD)/x86_64/arch/x86_64/boot/entry64.o \
	$(BUILD)/x86_64/arch/x86_64/boot/realmode.o \
	$(BUILD)/x86_64/arch/x86_64/boot/ap_entry.o \
	$(BUILD)/x86_64/arch/x86_64/boot/s3_wake.o \
	$(BUILD)/x86_64/arch/x86_64/interrupts.o \
	$(BUILD)/x86_64/arch/x86_64/fault_classify.o \
	$(BUILD)/x86_64/arch/x86_64/process_user_mode.o \
	$(BUILD)/x86_64/arch/x86_64/cpu/cpu_local.o \
	$(BUILD)/x86_64/arch/x86_64/cpu/user_mode_entry.o \
	$(BUILD)/x86_64/arch/x86_64/cpu/interrupts_asm.o \
	$(BUILD)/x86_64/arch/x86_64/input_runtime/prelude_ports.o \
	$(BUILD)/x86_64/arch/x86_64/input_runtime/keyboard_decode_probe.o \
	$(BUILD)/x86_64/arch/x86_64/input_runtime/polling.o \
	$(BUILD)/x86_64/arch/x86_64/input_runtime/backend_management.o \
	$(BUILD)/x86_64/arch/x86_64/input_runtime/status_hyperv.o \
	$(BUILD)/x86_64/arch/x86_64/hyperv_input_gate.o \
	$(BUILD)/x86_64/arch/x86_64/hyperv_runtime_coordinator.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_main.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_boot_stages.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_boot_audio_smoke.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_boot_audio_multi_smoke.o \
	$(BUILD)/x86_64/arch/x86_64/preemptive_boot.o \
	$(BUILD)/x86_64/arch/x86_64/preemptive_demo.o \
	$(BUILD)/x86_64/arch/x86_64/tss.o \
	$(BUILD)/x86_64/arch/x86_64/arch_sched_hooks.o \
	$(BUILD)/x86_64/arch/x86_64/framebuffer_console.o \
	$(BUILD)/x86_64/arch/x86_64/boot_splash.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_io_helpers.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_services.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_services_capypkg.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_capypkg_fetch.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_services_work.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_services_recovery.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_runtime_ops.o \
	$(BUILD)/x86_64/arch/x86_64/native_runtime_gate.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_platform_runtime.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_shell_dispatch.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_shell_runtime.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_volume_runtime/io_key_helpers.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_volume_runtime/key_storage_probe.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_volume_runtime/mount_initialize.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_volume_runtime/filesystem_helpers.o \
	$(BUILD)/x86_64/arch/x86_64/kernel_volume_runtime/public_mount_api.o \
	$(BUILD)/x86_64/arch/x86_64/platform_timer.o \
	$(BUILD)/x86_64/arch/x86_64/storage_runtime_gpt.o \
	$(BUILD)/x86_64/arch/x86_64/storage_runtime_hyperv.o \
	$(BUILD)/x86_64/arch/x86_64/storage_runtime_hyperv_plan.o \
	$(BUILD)/x86_64/arch/x86_64/storage_boot_provider_policy.o \
	$(BUILD)/x86_64/arch/x86_64/storage_runtime_native.o \
	$(BUILD)/x86_64/arch/x86_64/storage_runtime.o \
	$(BUILD)/x86_64/arch/x86_64/stubs.o \
	$(BUILD)/x86_64/arch/x86_64/timebase.o \
	$(BUILD)/x86_64/arch/x86_64/kmem64.o \
	$(BUILD)/x86_64/boot/boot_menu.o \
	$(BUILD)/x86_64/boot/boot_ui.o \
	$(BUILD)/x86_64/boot/boot_audio.o \
	$(BUILD)/x86_64/arch/x86_64/boot_audio_runtime.o \
	$(BUILD)/x86_64/arch/x86_64/boot_audio_asset.o \
	$(BUILD)/x86_64/core/kcon.o \
	$(BUILD)/x86_64/lang/localization.o \
	$(BUILD)/x86_64/lang/app_language.o \
	$(BUILD)/x86_64/auth/login_runtime.o \
	$(BUILD)/x86_64/auth/login_runtime/contract_policy.o \
	$(BUILD)/x86_64/auth/login_runtime/credential_buffer.o \
	$(BUILD)/x86_64/auth/login_runtime/credential_input.o \
	$(BUILD)/x86_64/auth/login_runtime/credential_interaction.o \
	$(BUILD)/x86_64/auth/login_runtime/credential_view_model.o \
	$(BUILD)/x86_64/auth/login_runtime/session_pipeline.o \
	$(BUILD)/x86_64/auth/login_runtime/render_action_ui_event.o \
	$(BUILD)/x86_64/auth/login_runtime/route_controller.o \
	$(BUILD)/x86_64/auth/login_runtime/presenter_binding.o \
	$(BUILD)/x86_64/auth/login_runtime/mount_commit.o \
	$(BUILD)/x86_64/auth/login_runtime/handoff_dispatch.o \
	$(BUILD)/x86_64/auth/login_runtime/queue_activation.o \
	$(BUILD)/x86_64/auth/login_runtime/frame_surface.o \
	$(BUILD)/x86_64/auth/login_runtime/compositor_damage.o \
	$(BUILD)/x86_64/auth/login_runtime/present_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/schedule_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/vsync_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/scanout_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/display_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/output_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/blit_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/framebuffer_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/flush_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/barrier_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/fence_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/timeline_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/sync_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/deadline_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/completion_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/ack_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/retire_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/cleanup_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/seal_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/audit_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/record_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/receipt_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/ledger_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/journal_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/archive_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/retention_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/expiry_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/purge_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/tombstone_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/compaction_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/reclaim_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/release_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/gui_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_surface_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_compositor_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_damage_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_present_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_schedule_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_vsync_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_scanout_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_display_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_output_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_blit_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_commit_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_flip_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_vblank_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_event_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/window_input_plan.o \
	$(BUILD)/x86_64/auth/login_runtime/pipeline_safety.o \
	$(BUILD)/x86_64/auth/login_runtime/view_model.o \
	$(BUILD)/x86_64/auth/loginwindow_auth_submit.o \
	$(BUILD)/x86_64/auth/loginwindow_auth_submit_userdb.o \
	$(BUILD)/x86_64/auth/loginwindow_recovery_decision.o \
	$(BUILD)/x86_64/auth/loginwindow_session_handoff.o \
	$(BUILD)/x86_64/auth/login_window_gui_layout.o \
	$(BUILD)/x86_64/net/bootstrap/network_bootstrap_config.o \
	$(BUILD)/x86_64/net/bootstrap/network_bootstrap_diag.o \
	$(BUILD)/x86_64/net/bootstrap/network_bootstrap.o \
	$(BUILD)/x86_64/config/system_setup.o \
	$(BUILD)/x86_64/config/system_setup_wizard.o \
	$(BUILD)/x86_64/config/system_settings.o \
	$(BUILD)/x86_64/config/first_boot/logging.o \
	$(BUILD)/x86_64/config/first_boot/storage_users.o \
	$(BUILD)/x86_64/config/first_boot/policy.o \
	$(BUILD)/x86_64/config/first_boot/program.o \
	$(BUILD)/x86_64/config/first_boot/modules.o \
	$(BUILD)/x86_64/config/first_boot/modules_progress.o \
	$(BUILD)/x86_64/services/update_agent.o \
	$(BUILD)/x86_64/services/update_agent_parse.o \
	$(BUILD)/x86_64/services/update_agent_apply.o \
	$(BUILD)/x86_64/services/update_agent_prepare.o \
	$(BUILD)/x86_64/services/update_agent_transact.o \
	$(BUILD)/x86_64/services/update_payload_cache.o \
	$(BUILD)/x86_64/services/pkg_stream_install.o \
	$(BUILD)/x86_64/services/capypkg/capypkg_state.o \
	$(BUILD)/x86_64/services/capypkg/capypkg_manifest.o \
	$(BUILD)/x86_64/services/capypkg/capypkg_repo.o \
	$(BUILD)/x86_64/services/capypkg/capypkg_install.o \
	$(BUILD)/x86_64/services/capypkg/capypkg_fetch_pool.o \
	$(BUILD)/x86_64/services/capypkg/capypkg_signature.o \
	$(BUILD)/x86_64/services/capypkg/capypkg_persist.o \
	$(BUILD)/x86_64/services/capypkg_local_bundle.o \
	$(BUILD)/x86_64/services/capypkg_bootstrap.o \
	$(BUILD)/x86_64/services/capypkg_network.o \
	$(BUILD)/x86_64/services/install_profile.o \
	$(BUILD)/x86_64/auth/user.o \
	$(BUILD)/x86_64/auth/user_helpers.o \
	$(BUILD)/x86_64/auth/userdb_io.o \
	$(BUILD)/x86_64/auth/userdb_auth.o \
	$(BUILD)/x86_64/auth/user_password_hash.o \
	$(BUILD)/x86_64/auth/user_prefs.o \
	$(BUILD)/x86_64/kernel/log/klog.o \
	$(BUILD)/x86_64/kernel/log/klog_persist.o \
	$(BUILD)/x86_64/services/service_boot_policy.o \
	$(BUILD)/x86_64/services/service_manager.o \
	$(BUILD)/x86_64/services/service_runner.o \
	$(BUILD)/x86_64/auth/session.o \
	$(BUILD)/x86_64/auth/user_home.o \
	$(BUILD)/x86_64/core/work_queue.o \
	$(BUILD)/x86_64/audio/audio_mixer.o \
	$(BUILD)/x86_64/audio/audio_ring.o \
	$(BUILD)/x86_64/audio/audio_service.o \
	$(BUILD)/x86_64/audio/audio_runtime.o \
	$(BUILD)/x86_64/audio/audio_output.o \
	$(BUILD)/x86_64/audio/builtin_music.o \
	$(BUILD)/x86_64/audio/builtin_music_assets.o \
	$(BUILD)/x86_64/arch/x86_64/builtin_music_assets.o \
	$(BUILD)/x86_64/services/capyai/capyai_system_actions.o \
	$(BUILD)/x86_64/drivers/acpi/acpi.o \
	$(BUILD)/x86_64/drivers/acpi/acpi_tables.o \
	$(BUILD)/x86_64/drivers/acpi/acpi_aml.o \
	$(BUILD)/x86_64/drivers/acpi/acpi_aml_eval.o \
	$(BUILD)/x86_64/drivers/acpi/acpi_ec.o \
	$(BUILD)/x86_64/drivers/acpi/acpi_power_devices.o \
	$(BUILD)/x86_64/drivers/acpi/acpi_s3.o \
	$(BUILD)/x86_64/drivers/pcie/pcie.o \
	$(BUILD)/x86_64/drivers/audio/hda_core.o \
	$(BUILD)/x86_64/drivers/audio/hda.o \
	$(BUILD)/x86_64/drivers/audio/ac97_core.o \
	$(BUILD)/x86_64/drivers/audio/ac97.o \
	$(BUILD)/x86_64/drivers/usb/usb_audio_output.o \
	$(BUILD)/x86_64/drivers/net/e1000.o \
	$(BUILD)/x86_64/drivers/net/efi_snp.o \
	$(BUILD)/x86_64/drivers/net/netvsc_backend.o \
	$(BUILD)/x86_64/drivers/net/netvsc_runtime.o \
	$(BUILD)/x86_64/drivers/net/netvsc_session.o \
	$(BUILD)/x86_64/drivers/net/netvsc_vmbus.o \
	$(BUILD)/x86_64/drivers/net/netvsp.o \
	$(BUILD)/x86_64/drivers/net/rndis.o \
	$(BUILD)/x86_64/drivers/net/netvsc.o \
	$(BUILD)/x86_64/drivers/net/tulip.o \
	$(BUILD)/x86_64/drivers/net/virtio_net.o \
	$(BUILD)/x86_64/drivers/net/rtl8139.o \
	$(BUILD)/x86_64/drivers/net/vmxnet3.o \
	$(BUILD)/x86_64/drivers/net/rtl8821ce.o \
	$(BUILD)/x86_64/drivers/net/net_probe.o \
	$(BUILD)/x86_64/drivers/net/netvsc_vmbus_datapath.o \
	$(BUILD)/x86_64/drivers/nvme/nvme.o \
	$(BUILD)/x86_64/drivers/nvme/nvme_commands.o \
	$(BUILD)/x86_64/drivers/nvme/nvme_queues.o \
	$(BUILD)/x86_64/drivers/nvme/nvme_reset.o \
	$(BUILD)/x86_64/drivers/hyperv/hyperv_stage.o \
	$(BUILD)/x86_64/drivers/usb/xhci.o \
	$(BUILD)/x86_64/drivers/usb/xhci_context.o \
	$(BUILD)/x86_64/drivers/usb/xhci_iso_core.o \
	$(BUILD)/x86_64/drivers/usb/xhci_event.o \
	$(BUILD)/x86_64/drivers/usb/xhci_port_slot.o \
	$(BUILD)/x86_64/drivers/usb/xhci_transfer.o \
	$(BUILD)/x86_64/drivers/hyperv/vmbus_core.o \
	$(BUILD)/x86_64/drivers/hyperv/vmbus_offers.o \
	$(BUILD)/x86_64/drivers/hyperv/vmbus_channel_runtime.o \
	$(BUILD)/x86_64/drivers/hyperv/vmbus_keyboard_protocol.o \
	$(BUILD)/x86_64/drivers/hyperv/vmbus_mouse_protocol.o \
	$(BUILD)/x86_64/drivers/hyperv/vmbus_ring.o \
	$(BUILD)/x86_64/drivers/hyperv/vmbus_transport.o \
	$(BUILD)/x86_64/drivers/hyperv/vmbus_keyboard.o \
	$(BUILD)/x86_64/drivers/hyperv/vmbus_mouse.o \
	$(BUILD)/x86_64/drivers/input/keyboard/core.o \
	$(BUILD)/x86_64/drivers/input/keyboard/layouts/us.o \
	$(BUILD)/x86_64/drivers/input/keyboard/layouts/br_abnt2.o \
	$(BUILD)/x86_64/drivers/storage/ahci.o \
	$(BUILD)/x86_64/drivers/storage/ahci_commands.o \
	$(BUILD)/x86_64/drivers/storage/ahci_dispatch.o \
	$(BUILD)/x86_64/drivers/storage/ahci_ncq.o \
	$(BUILD)/x86_64/drivers/storage/ahci_slot_allocator.o \
	$(BUILD)/x86_64/drivers/storage/ata_pio.o \
	$(BUILD)/x86_64/drivers/storage/ata_status.o \
	$(BUILD)/x86_64/drivers/storage/block_error.o \
	$(BUILD)/x86_64/drivers/storage/storage_smoke.o \
	$(BUILD)/x86_64/drivers/storage/storage_smoke_io.o \
	$(BUILD)/x86_64/drivers/storage/efi_block.o \
	$(BUILD)/x86_64/drivers/storage/ramdisk.o \
	$(BUILD)/x86_64/drivers/storage/storvsc_backend.o \
	$(BUILD)/x86_64/drivers/storage/storvsc_runtime.o \
	$(BUILD)/x86_64/drivers/storage/storvsc_scsi.o \
	$(BUILD)/x86_64/drivers/storage/storvsc_io.o \
	$(BUILD)/x86_64/drivers/storage/storvsp.o \
	$(BUILD)/x86_64/drivers/storage/storvsc_session.o \
	$(BUILD)/x86_64/drivers/storage/storvsc_block.o \
	$(BUILD)/x86_64/drivers/storage/storvsc_vmbus.o \
	$(BUILD)/x86_64/net/services/dns.o \
	$(BUILD)/x86_64/net/hyperv/hyperv_runtime.o \
	$(BUILD)/x86_64/net/hyperv/hyperv_runtime_gate.o \
	$(BUILD)/x86_64/net/hyperv/hyperv_runtime_policy.o \
	$(BUILD)/x86_64/net/hyperv/hyperv_platform_diag.o \
	$(BUILD)/x86_64/net/protocols/stack_arp.o \
	$(BUILD)/x86_64/net/core/stack_driver.o \
	$(BUILD)/x86_64/net/protocols/stack_icmp.o \
	$(BUILD)/x86_64/net/protocols/stack_ipv4.o \
	$(BUILD)/x86_64/net/protocols/stack_ipv6.o \
	$(BUILD)/x86_64/net/core/stack_services.o \
	$(BUILD)/x86_64/net/core/dhcp_options.o \
	$(BUILD)/x86_64/net/core/stack_selftest.o \
	$(BUILD)/x86_64/net/core/stack_utils.o \
	$(BUILD)/x86_64/net/core/stack.o \
	$(BUILD)/x86_64/net/wifi/wpa_crypto.o \
	$(BUILD)/x86_64/net/wifi/wifi_ccmp.o \
	$(BUILD)/x86_64/net/wifi/wpa3_sae.o \
	$(BUILD)/x86_64/net/wifi/wpa_supplicant.o \
	$(BUILD)/x86_64/net/wifi/wifi_80211.o \
	$(BUILD)/x86_64/net/wifi/wifi_core.o \
	$(BUILD)/x86_64/fs/cache/buffer_cache.o \
	$(BUILD)/x86_64/fs/storage/block_device.o \
	$(BUILD)/x86_64/fs/storage/offset_wrapper.o \
	$(BUILD)/x86_64/fs/storage/chunk_wrapper.o \
	$(BUILD)/x86_64/fs/storage/partition.o \
	$(BUILD)/x86_64/fs/capyfs/runtime/prelude_ops.o \
	$(BUILD)/x86_64/fs/capyfs/runtime/file_io.o \
	$(BUILD)/x86_64/fs/capyfs/runtime/inode_block_alloc.o \
	$(BUILD)/x86_64/fs/capyfs/runtime/directory_entries.o \
	$(BUILD)/x86_64/fs/capyfs/runtime/namespace_ops.o \
	$(BUILD)/x86_64/fs/capyfs/runtime/format_mount.o \
	$(BUILD)/x86_64/fs/capyfs/capyfs_check.o \
	$(BUILD)/x86_64/fs/capyfs/v3/capyfs_v3_super.o \
	$(BUILD)/x86_64/fs/capyfs/v3/capyfs_v3_ag_alloc.o \
	$(BUILD)/x86_64/fs/capyfs/v3/capyfs_v3_btree.o \
	$(BUILD)/x86_64/fs/capyfs/v3/capyfs_v3_extents.o \
	$(BUILD)/x86_64/fs/capyfs/v3/capyfs_v3_readahead.o \
	$(BUILD)/x86_64/fs/capyfs/v3/capyfs_v3_dir_htree.o \
	$(BUILD)/x86_64/fs/capyfs/v3/capyfs_v3_intent_tx.o \
	$(BUILD)/x86_64/fs/capyfs/v3/capyfs_v3_vfs_ops.o \
	$(BUILD)/x86_64/fs/capyfs/v3/capyfs_migrate.o \
	$(BUILD)/x86_64/fs/vfs/vfs.o \
	$(BUILD)/x86_64/fs/vfs/vfs_lock.o \
	$(BUILD)/x86_64/security/crypt.o \
	$(BUILD)/x86_64/security/crypt_kdf.o \
	$(BUILD)/x86_64/security/crypt_aes_xts.o \
	$(BUILD)/x86_64/security/crypt_hkdf.o \
	$(BUILD)/x86_64/security/volume_header.o \
	$(BUILD)/x86_64/security/volume_provider.o \
	$(BUILD)/x86_64/security/volume_provider_rekey.o \
	$(BUILD)/x86_64/security/volume_provider_rekey_execute.o \
	$(BUILD)/x86_64/security/volume_provider_rekey_copy.o \
	$(BUILD)/x86_64/security/volume_provider_rekey_commit.o \
	$(BUILD)/x86_64/security/volume_provider_rekey_recovery.o \
	$(BUILD)/x86_64/security/volume_provider_rekey_orchestrator.o \
	$(BUILD)/x86_64/security/csprng.o \
	$(BUILD)/x86_64/security/tls_hostname.o \
	$(BUILD)/x86_64/security/tls.o \
	$(BUILD)/x86_64/security/tls_trust_anchors.o \
	$(BEARSSL_OBJS) \
	$(BUILD)/x86_64/util/stack_protector.o \
	$(BUILD)/x86_64/util/kstring.o \
	$(BUILD)/x86_64/util/op_budget.o \
	$(BUILD)/x86_64/shell/core/shell_main/context_commands.o \
	$(BUILD)/x86_64/shell/core/shell_main/string_path_helpers.o \
	$(BUILD)/x86_64/shell/core/shell_main/output_files.o \
	$(BUILD)/x86_64/shell/core/shell_main/diagnostics.o \
	$(BUILD)/x86_64/shell/core/shell_main/run_loop.o \
	$(BUILD)/x86_64/shell/commands/help.o \
	$(BUILD)/x86_64/shell/commands/session.o \
	$(BUILD)/x86_64/shell/commands/system_info/basic_print_commands.o \
	$(BUILD)/x86_64/shell/commands/system_info/service_job_status.o \
	$(BUILD)/x86_64/shell/commands/system_info/update_status.o \
	$(BUILD)/x86_64/shell/commands/system_info/performance_commands.o \
	$(BUILD)/x86_64/shell/commands/system_info/recovery_overview.o \
	$(BUILD)/x86_64/shell/commands/system_info/recovery_storage.o \
	$(BUILD)/x86_64/shell/commands/system_info/recovery_network_registry.o \
	$(BUILD)/x86_64/shell/commands/system_control/service_helpers.o \
	$(BUILD)/x86_64/shell/commands/system_control/config_commands.o \
	$(BUILD)/x86_64/shell/commands/system_control/jobs_updates.o \
	$(BUILD)/x86_64/shell/commands/system_control/updates_arm.o \
	$(BUILD)/x86_64/shell/commands/system_control/service_target_resume.o \
	$(BUILD)/x86_64/shell/commands/system_control/recovery_login_verify.o \
	$(BUILD)/x86_64/shell/commands/system_control/recovery_storage.o \
	$(BUILD)/x86_64/shell/commands/system_control/capypkg_commands.o \
	$(BUILD)/x86_64/shell/commands/system_control/capy_command.o \
	$(BUILD)/x86_64/shell/commands/system_control/power_runtime_registry.o \
	$(BUILD)/x86_64/shell/commands/network_common.o \
	$(BUILD)/x86_64/shell/commands/network_diag.o \
	$(BUILD)/x86_64/shell/commands/network_config.o \
	$(BUILD)/x86_64/shell/commands/network_query.o \
	$(BUILD)/x86_64/shell/commands/network_wifi.o \
	$(BUILD)/x86_64/shell/commands/network.o \
	$(BUILD)/x86_64/shell/commands/user_manage.o \
	$(BUILD)/x86_64/shell/commands/filesystem_navigation.o \
	$(BUILD)/x86_64/shell/commands/filesystem_content.o \
	$(BUILD)/x86_64/shell/commands/filesystem_manage.o \
	$(BUILD)/x86_64/shell/commands/filesystem_search.o \
	$(BUILD)/x86_64/arch/x86_64/panic.o \
	$(BUILD)/x86_64/arch/x86_64/apic.o \
	$(BUILD)/x86_64/arch/x86_64/cpu/context_switch.o \
	$(BUILD)/x86_64/arch/x86_64/syscall/syscall_entry.o \
	$(BUILD)/x86_64/kernel/task.o \
	$(BUILD)/x86_64/kernel/task_iter.o \
	$(BUILD)/x86_64/kernel/scheduler.o \
	$(BUILD)/x86_64/kernel/scheduler_work.o \
	$(BUILD)/x86_64/kernel/scheduler_work_smoke.o \
	$(BUILD)/x86_64/kernel/scheduler_smoke.o \
	$(BUILD)/x86_64/kernel/scheduler_smoke_io.o \
	$(BUILD)/x86_64/kernel/thread_crash_smoke.o \
	$(BUILD)/x86_64/kernel/thread_crash_smoke_io.o \
	$(BUILD)/x86_64/kernel/tls_handshake_smoke.o \
	$(BUILD)/x86_64/kernel/tls_handshake_smoke_io.o \
	$(BUILD)/x86_64/kernel/capybrowse_text_smoke.o \
	$(BUILD)/x86_64/kernel/capybrowse_text_smoke_io.o \
	$(BUILD)/x86_64/kernel/capygfx_smoke.o \
	$(BUILD)/x86_64/kernel/capygfx_smoke_io.o \
	$(BUILD)/x86_64/kernel/capymultifetch_smoke.o \
	$(BUILD)/x86_64/kernel/capymultifetch_smoke_io.o \
	$(BUILD)/x86_64/kernel/capyjs_smoke.o \
	$(BUILD)/x86_64/kernel/capyjs_smoke_io.o \
	$(BUILD)/x86_64/kernel/capylang_smoke.o \
	$(BUILD)/x86_64/kernel/apps_roundtrip_smoke.o \
	$(BUILD)/x86_64/kernel/apps_roundtrip_smoke_io.o \
	$(BUILD)/x86_64/kernel/spinlock.o \
	$(BUILD)/x86_64/kernel/worker.o \
	$(BUILD)/x86_64/kernel/syscall.o \
	$(BUILD)/x86_64/kernel/syscall_net.o \
	$(BUILD)/x86_64/kernel/syscall_net_init.o \
	$(BUILD)/x86_64/kernel/syscall_gfx.o \
	$(BUILD)/x86_64/kernel/syscall_gfx_init.o \
	$(BUILD)/x86_64/kernel/syscall_native.o \
	$(BUILD)/x86_64/kernel/syscall_native_init.o \
	$(BUILD)/x86_64/kernel/syscall_vfs_ext.o \
	$(BUILD)/x86_64/kernel/futex.o \
	$(BUILD)/x86_64/kernel/shm_ipc.o \
	$(BUILD)/x86_64/kernel/shm_ipc_ctrl.o \
	$(BUILD)/x86_64/kernel/syscall_poll.o \
	$(BUILD)/x86_64/net/core/ipv6_addr.o \
	$(BUILD)/x86_64/audio/audio_stream_client.o \
	$(BUILD)/x86_64/audio/audio_stream_syscall.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_syscall.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_clock.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_clock_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_random.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_random_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_devfs.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_process.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_process_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_cpuinfo.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_proc.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_fd.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_fd_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_mmap.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_mmap_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_futex.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_futex_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_eventfd.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_eventfd_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_net.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_net_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_epoll.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_epoll_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_signal.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_memfd.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_memfd_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_inotify.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_clone.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_shm.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_vfs.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_vfs_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_vfs_router.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_procfs.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_procfs_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_tmpfs.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_tmpfs_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_brk.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_brk_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_arch_prctl.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_arch_prctl_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_exit.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_exit_init.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_ioctl.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_fcntl.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_io.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_stat.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_path.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_statx.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_dirent.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_at.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_dup.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_umask.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_wait.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_kill.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_trunc.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_sysinfo.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_priority.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_pgrp.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_fs_mut.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_mlock.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_creds.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_fs_meta.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_link.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_sync.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_utime.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_setid.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_chdir.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_xattr.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_statfs.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_advise.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_rlimit_legacy.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_caps.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_itimer.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_lock.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_sched_prio.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_posix_timer.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_time_legacy.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_sandbox.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_mincore.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_numa.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_settod.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_jit_aux.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_namespace.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_exec_ext.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_pipe_zero.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_proc_vm.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_openat2.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_pkey.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_landlock.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_seccomp.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_fanotify.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_io_uring.o \
	$(BUILD)/x86_64/kernel/linux_compat/linux_modern_misc.o \
	$(BUILD)/x86_64/kernel/elf_loader.o \
	$(BUILD)/x86_64/kernel/elf_stream_policy.o \
	$(BUILD)/x86_64/kernel/elf_stream_loader.o \
	$(BUILD)/x86_64/kernel/elf_stream_smoke.o \
	$(BUILD)/x86_64/kernel/system_browser_store.o \
	$(BUILD)/x86_64/fs/fat_ro.o \
	$(BUILD)/x86_64/kernel/embedded_hello.o \
	$(BUILD)/x86_64/kernel/user_init.o \
	$(BUILD)/x86_64/kernel/user_task_init.o \
	$(BUILD)/x86_64/kernel/process.o \
	$(BUILD)/x86_64/kernel/container.o \
	$(BUILD)/x86_64/kernel/container_oom.o \
	$(BUILD)/x86_64/kernel/antifreeze_smoke.o \
	$(BUILD)/x86_64/kernel/process_iter.o \
	$(BUILD)/x86_64/kernel/embedded_progs.o \
	$(BUILD)/x86_64/kernel/module_gate.o \
	$(HELLO_BLOB_OBJ) \
	$(EXECTARGET_BLOB_OBJ) \
	$(CAPYSH_BLOB_OBJ) \
	$(BUILD)/x86_64/memory/pmm.o \
	$(BUILD)/x86_64/memory/pmm_refcount.o \
	$(BUILD)/x86_64/memory/vmm.o \
	$(BUILD)/x86_64/memory/vmm_active.o \
	$(BUILD)/x86_64/memory/vmm_mmio.o \
	$(BUILD)/x86_64/memory/vmm_cow.o \
	$(BUILD)/x86_64/memory/vmm_fault.o \
	$(BUILD)/x86_64/memory/vmm_protect.o \
	$(BUILD)/x86_64/memory/vmm_protect_policy.o \
	$(BUILD)/x86_64/memory/vmm_regions.o \
	$(BUILD)/x86_64/kernel/vmm_protect_smoke.o \
	$(BUILD)/x86_64/fs/journal/journal.o \
	$(BUILD)/x86_64/fs/fsck/fsck.o \
	$(BUILD)/x86_64/fs/fsck/fsck_v3_streaming.o \
	$(BUILD)/x86_64/fs/fsck/fsck_geometry.o \
	$(BUILD)/x86_64/net/services/socket.o \
	$(BUILD)/x86_64/net/protocols/tcp.o \
	$(BUILD)/x86_64/net/services/dns_cache.o \
	$(BUILD)/x86_64/net/services/http_encoding.o \
	$(BUILD)/x86_64/net/services/http/prelude_headers_encoding.o \
	$(BUILD)/x86_64/net/services/http/http_chunked.o \
	$(BUILD)/x86_64/net/services/http/url_request_builder.o \
	$(BUILD)/x86_64/net/services/http/transport.o \
	$(BUILD)/x86_64/net/services/http/https_stream.o \
	$(BUILD)/x86_64/net/services/http/request_response.o \
	$(BUILD)/x86_64/net/services/http/redirect_download.o \
	$(BUILD)/x86_64/net/services/http/http_cache.o \
	$(BUILD)/x86_64/net/services/http/http_cookies.o \
	$(BUILD)/x86_64/net/services/http/http_session.o \
	$(BUILD)/x86_64/net/services/http/http_fetch_policy.o \
	$(BUILD)/x86_64/net/services/http/http_hsts.o \
	$(BUILD)/x86_64/third_party/tinf/tinflate.o \
	$(BUILD)/x86_64/third_party/tinf/tinfgzip.o \
	$(BUILD)/x86_64/third_party/tinf/tinfzlib.o \
	$(BUILD)/x86_64/third_party/tinf/adler32.o \
	$(BUILD)/x86_64/third_party/tinf/crc32.o \
	$(BUILD)/x86_64/security/ed25519.o \
	$(BUILD)/x86_64/security/ed25519_group.o \
	$(BUILD)/x86_64/security/ed25519_encode.o \
	$(BUILD)/x86_64/security/ed25519_scalar.o \
	$(BUILD)/x86_64/security/fe25519.o \
	$(BUILD)/x86_64/security/sha256.o \
	$(BUILD)/x86_64/security/blake2b.o \
	$(BUILD)/x86_64/security/argon2.o \
	$(BUILD)/x86_64/security/chacha20_poly1305.o \
	$(BUILD)/x86_64/security/x25519.o \
	$(BUILD)/x86_64/boot/boot_slot.o \
	$(BUILD)/x86_64/boot/boot_slot_authorization.o \
	$(BUILD)/x86_64/boot/boot_slot_lifecycle.o \
	$(BUILD)/x86_64/boot/boot_slot_operations.o \
	$(BUILD)/x86_64/boot/boot_slot_status.o \
	$(BUILD)/x86_64/boot/boot_slot_store.o \
	$(BUILD)/x86_64/boot/boot_slot_block_provider.o \
	$(BUILD)/x86_64/boot/gpt_identity.o \
	$(BUILD)/x86_64/drivers/input/mouse.o \
	$(BUILD)/x86_64/gui/core/font8x8_data.o \
	$(BUILD)/x86_64/gui/core/event.o \
	$(BUILD)/x86_64/gui/core/font.o \
	$(BUILD)/x86_64/gui/core/compositor.o \
	$(BUILD)/x86_64/gui/core/compositor_damage.o \
	$(BUILD)/x86_64/gui/core/compositor_smoke.o \
	$(BUILD)/x86_64/gui/core/compositor_smoke_io.o \
	$(BUILD)/x86_64/gui/core/compositor_theme.o \
	$(BUILD)/x86_64/gui/core/compositor_render.o \
	$(BUILD)/x86_64/gui/core/compositor_cursor.o \
	$(BUILD)/x86_64/gui/core/compositor_v2_color.o \
	$(BUILD)/x86_64/gui/core/compositor_v2_effects.o \
	$(BUILD)/x86_64/gui/core/compositor_v2_buffers.o \
	$(BUILD)/x86_64/gui/core/compositor_v2_tiles.o \
	$(BUILD)/x86_64/gui/core/compositor_v2_wallpaper.o \
	$(BUILD)/x86_64/gui/core/compositor_v2_anim.o \
	$(BUILD)/x86_64/gui/core/login_screen_aguas.o \
	$(BUILD)/x86_64/gui/core/compositor_assets.o \
	$(BUILD)/x86_64/gui/core/font_proportional.o \
	$(BUILD)/x86_64/arch/x86_64/display_assets.o \
	$(BUILD)/x86_64/gui/widgets/widget.o \
	$(BUILD)/x86_64/gui/widgets/capyui_display_adapter.o \
	$(BUILD)/x86_64/gui/widgets/context_menu.o \
	$(BUILD)/x86_64/gui/widgets/inline_prompt.o \
	$(CAPYUI_DISPLAY_ADAPTER_OBJS) \
	$(BUILD)/x86_64/gui/terminal/terminal.o \
	$(BUILD)/x86_64/fs/capyfs/capyfs_journal_integration.o \
	$(BUILD)/x86_64/boot/boot_metrics.o \
	$(BUILD)/x86_64/arch/x86_64/smp.o \
	$(BUILD)/x86_64/auth/auth_policy.o \
	$(BUILD)/x86_64/auth/privilege.o \
	$(BUILD)/x86_64/kernel/pipe.o \
	$(BUILD)/x86_64/kernel/stdin_buf.o \
	$(BUILD)/x86_64/drivers/usb/usb_core.o \
	$(BUILD)/x86_64/drivers/usb/usb_descriptors.o \
	$(BUILD)/x86_64/drivers/usb/usb_audio_descriptors.o \
	$(BUILD)/x86_64/drivers/usb/usb_hid.o \
	$(BUILD)/x86_64/drivers/usb/usb_hid_smoke.o \
	$(BUILD)/x86_64/drivers/usb/usb_hid_smoke_io.o \
	$(BUILD)/x86_64/drivers/gpu/gpu_core.o \
	$(BUILD)/x86_64/drivers/gpu/virtio_gpu.o \
	$(BUILD)/x86_64/drivers/gpu/vmware_svga.o \
	$(BUILD)/x86_64/drivers/rtc/rtc.o \
	$(BUILD)/x86_64/drivers/serial/serial_com1.o \
	$(BUILD)/x86_64/security/sha512.o \
	$(BUILD)/x86_64/shell/commands/extended.o \
	$(BUILD)/x86_64/shell/commands/capyai_command.o \
	$(CAPYAI_OBJS) \
	$(DESKTOP_OBJS) \
	$(WINDOW_OBJS) \
	$(APPS_OBJS)
CAPYPKG_LOCAL_BUNDLE_C := $(BUILD_GEN)/capypkg_local_bundle_data.c
CAPYPKG_LOCAL_BUNDLE_H := $(BUILD_GEN)/capypkg_local_bundle_data.h
CAPYPKG_LOCAL_INDEX := $(BUILD)/capypkg/local/modules-index.txt
CAPYPKG_LOCAL_BUNDLE_STAMP := $(BUILD)/capypkg/local/.bundle.stamp
LOCAL_MODULES_WORKSPACE ?= ..
LOCAL_MODULES_REPOS ?= CapyAgent CapyAI CapyBrowser CapyCodecs CapyUI CapyLang CapyBenchmark
ifeq ($(CAPYOS_LOCAL_MODULES),1)
CAPYOS64_OBJS += $(BUILD)/x86_64/generated/capypkg_local_bundle_data.o
endif
CAPYOS64_DEPS = $(CAPYOS64_OBJS:.o=.d)

# ── Desktop / window / apps object lists (alpha.241 modular profile) ────────
# Empty when PROFILE=core-only; populated from CapyUI when sibling repo
# is present (otherwise from the in-tree fallback path under src/gui|apps).
ifeq ($(PROFILE),full)
DESKTOP_OBJS := \
	$(BUILD)/x86_64/capyui-desktop/aguas_shell.o \
	$(BUILD)/x86_64/capyui-desktop/menubar.o \
	$(BUILD)/x86_64/capyui-desktop/capy_menu.o \
	$(BUILD)/x86_64/capyui-desktop/dock.o \
	$(BUILD)/x86_64/capyui-desktop/dock_preview.o \
	$(BUILD)/x86_64/capyui-desktop/control_center.o \
	$(BUILD)/x86_64/capyui-desktop/capy_search.o \
	$(BUILD)/x86_64/capyui-desktop/workspaces.o \
	$(BUILD)/x86_64/capyui-desktop/desktop.o \
	$(BUILD)/x86_64/capyui-desktop/desktop_runtime.o \
	$(BUILD)/x86_64/capyui-desktop/desktop_mouse.o \
	$(BUILD)/x86_64/capyui-desktop/desktop_icons.o \
	$(BUILD)/x86_64/capyui-desktop/desktop_icons_context.o \
	$(BUILD)/x86_64/capyui-desktop/desktop_smoke_readiness.o \
	$(BUILD)/x86_64/capyui-desktop/taskbar.o \
	$(BUILD)/x86_64/capyui-desktop/taskbar_menu.o \
	$(BUILD)/x86_64/capyui-desktop/taskbar_menu_input.o
ifdef CAPYOS_COMPOSITOR_V2_SMOKE
DESKTOP_OBJS += $(BUILD)/x86_64/capyui-desktop/aguas_smoke.o
endif
ifneq ($(strip $(CAPYUI_WIDGET_DIR)),)
DESKTOP_OBJS += $(BUILD)/x86_64/capyui-desktop/taskbar_display_list.o \
                $(BUILD)/x86_64/capyui-desktop/taskbar_menu_display_list.o \
                $(BUILD)/x86_64/capyui-desktop/desktop_icons_display_list.o
endif
WINDOW_OBJS := \
	$(BUILD)/x86_64/capyui-window/window_manager.o \
	$(BUILD)/x86_64/capyui-window/window_dispatcher.o \
	$(BUILD)/x86_64/capyui-window/notification.o
ifneq ($(strip $(CAPYUI_WIDGET_DIR)),)
WINDOW_OBJS += $(BUILD)/x86_64/capyui-window/notification_display_list.o
endif
APPS_OBJS := \
	$(BUILD)/x86_64/capyui-apps/calculator.o \
	$(BUILD)/x86_64/capyui-apps/apps_smoke.o \
	$(BUILD)/x86_64/capyui-apps/file_manager.o \
	$(BUILD)/x86_64/capyui-apps/file_manager_view.o \
	$(BUILD)/x86_64/capyui-apps/file_manager_aguas.o \
	$(BUILD)/x86_64/capyui-apps/file_manager_dnd.o \
	$(BUILD)/x86_64/capyui-apps/text_editor.o \
	$(BUILD)/x86_64/capyui-apps/text_editor_save_dialog.o \
	$(BUILD)/x86_64/capyui-apps/task_manager.o \
	$(BUILD)/x86_64/capyui-apps/task_manager_aguas.o \
	$(BUILD)/x86_64/capyui-apps/task_manager_containers.o \
	$(BUILD)/x86_64/capyui-apps/capyai_chat.o \
	$(BUILD)/x86_64/capyui-apps/capyai_chat_plan.o \
	$(BUILD)/x86_64/capyui-apps/software_center.o \
	$(BUILD)/x86_64/capyui-apps/media_player.o \
	$(BUILD)/x86_64/capyui-apps/settings.o \
	$(BUILD)/x86_64/capyui-apps/settings_view.o \
	$(BUILD)/x86_64/capyui-apps/settings_aguas.o \
	$(BUILD)/x86_64/capyui-apps/settings_actions.o
ifneq ($(strip $(CAPYUI_WIDGET_DIR)),)
APPS_OBJS += $(BUILD)/x86_64/capyui-apps/app_display_list_bridge.o \
             $(BUILD)/x86_64/capyui-apps/file_manager_display_list.o \
             $(BUILD)/x86_64/capyui-apps/settings_display_list.o \
             $(BUILD)/x86_64/capyui-apps/task_manager_display_list.o
endif
else
DESKTOP_OBJS :=
WINDOW_OBJS :=
APPS_OBJS :=
endif

EFI_LOADER_SRCS = \
	$(SRC_DIR)/boot/uefi_loader/prelude_boot_files.c \
	$(SRC_DIR)/boot/uefi_loader/kernel_loader.c \
	$(SRC_DIR)/boot/uefi_loader/kernel_discovery_streaming.c \
	$(SRC_DIR)/boot/uefi_loader/installer_disk_selection.c \
	$(SRC_DIR)/boot/uefi_loader/recovery_gpt_layout.c \
	$(SRC_DIR)/boot/uefi_loader/fat32_writer.c \
	$(SRC_DIR)/boot/uefi_loader/installer_run.c \
	$(SRC_DIR)/boot/uefi_loader/acpi_log_gop.c \
	$(SRC_DIR)/boot/uefi_loader/efi_main.c
EFI_LOADER_POLICY_OBJ = $(BUILD)/boot/uefi_loader/installer_disk_policy.o
EFI_LOADER_INPUT_POLICY_OBJ = $(BUILD)/boot/uefi_loader/installer_input_policy.o
EFI_LOADER_GPT_IDENTITY_OBJ = $(BUILD)/boot/uefi_loader/gpt_identity.o
EFI_LOADER_BOOT_SLOT_OBJ = $(BUILD)/boot/uefi_loader/boot_slot_core.o
EFI_LOADER_BOOT_SLOT_OPS_OBJ = $(BUILD)/boot/uefi_loader/boot_slot_operations_core.o
EFI_LOADER_BOOT_SLOT_LIFECYCLE_OBJ = $(BUILD)/boot/uefi_loader/boot_slot_lifecycle_core.o
EFI_LOADER_BOOT_SLOT_STORE_OBJ = $(BUILD)/boot/uefi_loader/boot_slot_store_core.o
EFI_LOADER_SHA256_OBJ = $(BUILD)/boot/uefi_loader/sha256_core.o
EFI_LOADER_OBJS = $(patsubst $(SRC_DIR)/boot/uefi_loader/%.c,$(BUILD)/boot/uefi_loader/%.o,$(EFI_LOADER_SRCS)) $(EFI_LOADER_POLICY_OBJ) $(EFI_LOADER_INPUT_POLICY_OBJ) $(EFI_LOADER_GPT_IDENTITY_OBJ) $(EFI_LOADER_BOOT_SLOT_OBJ) $(EFI_LOADER_BOOT_SLOT_OPS_OBJ) $(EFI_LOADER_BOOT_SLOT_LIFECYCLE_OBJ) $(EFI_LOADER_BOOT_SLOT_STORE_OBJ) $(EFI_LOADER_SHA256_OBJ)
UEFI_LOADER_DEPS = $(EFI_LOADER_OBJS:.o=.d)

all: all64

$(BUILD)/x86_64/services/capyai/capyai_model_delivery.o: CFLAGS64 += -DCAPYAI_FG_BUNDLE_BASE='"$(CAPYAI_FG_BUNDLE_BASE)"'

# Create build directories if they don't exist.
$(BUILD):
	mkdir -p $(BUILD)

$(BUILD_GEN):
	mkdir -p $(BUILD_GEN)

$(BUILD)/boot:
	mkdir -p $(BUILD)/boot

$(BUILD)/x86_64/%.o: $(SRC_DIR)/%.c | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@

$(BUILD)/x86_64/generated/%.o: $(BUILD_GEN)/%.c $(BUILD_GEN)/%.h | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@

# ── alpha.241: cross-repo compile rules for CapyUI-owned subtrees ───────────
# These pattern rules build desktop/window/apps from whatever source
# directory CAPYUI_DIR resolved to above (either the sibling CapyUI repo
# after migration, or the in-tree fallback). The object output paths
# (`capyui-desktop/`, `capyui-window/`, `capyui-apps/`) deliberately do
# NOT match the in-tree source tree under `src/` to make the modular
# boundary obvious in build logs.
$(BUILD)/x86_64/capyui-desktop/%.o: $(DESKTOP_SRC_ROOT)/%.c | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) -I$(DESKTOP_SRC_ROOT) -I$(DESKTOP_SRC_ROOT)/internal $(DEPFLAGS64) -c $< -o $@

$(BUILD)/x86_64/capyui-window/%.o: $(WINDOW_SRC_ROOT)/%.c | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@

$(BUILD)/x86_64/capyui-apps/%.o: $(APPS_SRC_ROOT)/%.c | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) -I$(APPS_SRC_ROOT)/internal $(DEPFLAGS64) -c $< -o $@

# CapyAI core TUs compiled for the KERNEL (freestanding). CFLAGS64 carries the
# sibling -I + -DCAPYOS_HAVE_CAPYAI set when the core was detected above.
$(BUILD)/x86_64/capyai-core/%.o: $(CAPYAI_DIR)/src/core/%.c | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@

# Embed the trained CapyOS model artifact as a .rodata blob (objcopy). The input
# is copied to a file literally named `capyai_model` so the symbols are
# `_binary_capyai_model_start/_end` regardless of the source filename.
$(BUILD)/x86_64/capyai/selector.%.o: $(CAPYAI_DIR)/capyai/data/selector-full-v2/selector.%
	@mkdir -p $(dir $@)
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 -B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents '$(notdir $<)' '$(abspath $@)'

$(BUILD)/x86_64/capyai/capyai_model_blob.o: $(CAPYAI_MODEL_SRC)
	@mkdir -p $(BUILD)/x86_64/capyai
	cp '$<' $(BUILD)/x86_64/capyai/capyai_model
	cd $(BUILD)/x86_64/capyai && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		capyai_model '$(abspath $(BUILD)/x86_64/capyai/capyai_model_blob.o)'

$(BUILD)/x86_64/%.o: $(SRC_DIR)/%.S | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@

# ── Userland (capylibc) build rules ─────────────────────────────────
# capylibc's asm sources live under userland/. We reuse the kernel
# toolchain (CC64) and a subset of CFLAGS64 because the static
# library has the same freestanding requirements as the kernel: no
# stdlib, no PIE, x86_64 SysV ABI. M4 phase 5a only assembles the
# files (proving they parse and link); phase 5b will archive them
# into libcapylibc.a and link a real user binary.
USERLAND_DIR = userland
# Workspace quirk: some sandboxed checkouts can read existing build/
# subdirectories but cannot create new ones (SMB / network mounts).
# CAPYLIBC_BUILD_DIR is overridable so the developer can redirect
# the artifacts elsewhere, e.g.
#   make capylibc CAPYLIBC_BUILD_DIR=/tmp/capyos_capylibc
CAPYLIBC_BUILD_DIR ?= $(BUILD)/userland
BEARSSL_USERLAND_OBJS := $(patsubst $(BEARSSL_DIR)/%.c,$(CAPYLIBC_BUILD_DIR)/third_party/bearssl/%.o,$(BEARSSL_SRCS))
# BearSSL remains on its constant-time scalar implementations until a separate
# CPUID-dispatched acceleration gate exists. The scheduler now preserves XMM
# state, but that alone does not prove AES-NI/PCLMUL availability on every VM.
BEARSSL_USERLAND_CFLAGS := -DBR_AES_X86NI=0 -DBR_SSE2=0

# User-space C flags: drop -mno-red-zone (user code can use the red
# zone; SYSCALL itself does not clobber it) and add the userland
# include path so user binaries can `#include <capylibc/capylibc.h>`.
# AMD64 user code may use scalar SSE2 floating point. The scheduler owns a
# 16-byte-aligned FXSAVE area per task and restores it on every switch; x87 and
# MMX stay disabled so the supported compiler contract remains narrow.
USERLAND_CFLAGS = -ffreestanding -O2 -Wall -Wextra -m64 -march=x86-64 -mtune=generic -mcmodel=small \
                  -fno-asynchronous-unwind-tables -fno-unwind-tables \
                  -fcf-protection=none -fno-pic -fno-pie -fno-plt \
                  -fno-omit-frame-pointer -fno-strict-aliasing \
                  -fno-stack-protector -msse2 -mfpmath=sse -mno-mmx \
                  -mno-80387 -ffunction-sections -fdata-sections \
                  -Iinclude -Iuserland/include -Ithird_party/bearssl/inc

$(CAPYLIBC_BUILD_DIR)/%.o: $(USERLAND_DIR)/%.S
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@

# Phase 5f: EXTRA_USERLAND_CFLAGS lets a smoke target inject extra
# preprocessor flags (e.g. `-DCAPYOS_HELLO_FAULT`) without editing
# USERLAND_CFLAGS in place. Mirrors the EXTRA_CFLAGS64 contract used
# by the kernel rules. The default is empty so production builds are
# unaffected.
EXTRA_USERLAND_CFLAGS ?=

$(CAPYLIBC_BUILD_DIR)/%.o: $(USERLAND_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(DEPFLAGS64) -c $< -o $@

CAPYLIBC_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc/crt0.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc/syscall_stubs.o

# Freestanding <string.h> for ring-3 (userland/include/string.h +
# userland/lib/capylibc/string.c). Kept as a SEPARATE object group so the
# deliberately-minimal binaries (hello, capysh) are not forced to link unused
# string code; only binaries that embed a decoupled core needing <string.h>
# (e.g. capybrowse over the CapyBrowser text core, Etapa 6 / Slice 6.4) link
# $(CAPYLIBC_STRING_OBJS). The dedicated rule adds -fno-builtin
# -fno-tree-loop-distribute-patterns so GCC's loop-idiom recognition does not
# rewrite a core's own loop (e.g. strlen) into a self-call (infinite recursion);
# the word-at-a-time memcpy/memset are unaffected, matching the kernel stub.
CAPYLIBC_STRING_OBJS = $(CAPYLIBC_BUILD_DIR)/lib/capylibc/string.o
CAPYLIBC_RT_OBJS = $(CAPYLIBC_BUILD_DIR)/lib/capylibc/capy_rt.o

$(CAPYLIBC_BUILD_DIR)/lib/capylibc/string.o: $(USERLAND_DIR)/lib/capylibc/string.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -fno-builtin -fno-tree-loop-distribute-patterns $(DEPFLAGS64) -c $< -o $@

CAPYAI_FG_WORKER_ELF := $(CAPYLIBC_BUILD_DIR)/bin/capyai_model/capyai_model.elf
CAPYAI_FG_WORKER_OBJS := $(CAPYLIBC_BUILD_DIR)/capyai_model/main.o \
	$(CAPYLIBC_BUILD_DIR)/capyai_model/capy_functiongemma.o \
	$(CAPYLIBC_BUILD_DIR)/capyai_model/capy_functiongemma_tokenize.o
CAPYAI_FG_WORKER_FLAGS = $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -std=c11 \
	-DCAPY_FG_FREESTANDING_X64 -I$(CAPYAI_DIR)/src/core

$(CAPYLIBC_BUILD_DIR)/capyai_model/main.o: $(USERLAND_DIR)/bin/capyai_model/main.c
	@mkdir -p $(dir $@)
	$(CC64) $(CAPYAI_FG_WORKER_FLAGS) $(DEPFLAGS64) -c $< -o $@

$(CAPYLIBC_BUILD_DIR)/capyai_model/%.o: $(CAPYAI_DIR)/src/core/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(CAPYAI_FG_WORKER_FLAGS) $(DEPFLAGS64) -c $< -o $@

$(CAPYAI_FG_WORKER_ELF): $(CAPYAI_FG_WORKER_OBJS) $(CAPYLIBC_OBJS) $(CAPYLIBC_STRING_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -e _start -o $@ $^

.PHONY: capyai-model-elf
capyai-model-elf: $(CAPYAI_FG_WORKER_ELF)

ifneq ($(CAPYAI_FG_CATALOG),)
CAPYAI_FG_WORKER_BLOB := $(CAPYLIBC_BUILD_DIR)/bin/capyai_model/capyai_model_blob.o
$(CAPYAI_FG_WORKER_BLOB): $(CAPYAI_FG_WORKER_ELF)
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 -B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents '$(notdir $<)' '$(abspath $@)'
CAPYOS64_OBJS += $(CAPYAI_FG_WORKER_BLOB)
endif

# ── Etapa 6 / Slice 6.4: CapyBrowser text core (capy-browser-core) ──────────
# The ring-3 CapyBrowse Text app (userland/bin/capybrowse, Slice 6.4b) consumes
# the PUBLISHED text subset of capy-browser-core (CapyBrowser v0.6.0, package
# org.capyos.browser.text) by compiling the sibling's pure core TUs into the
# binary — the same build-time sibling-detection used for the CapyUI desktop/
# widget subtree (above). Authoritative source list = the CapyBrowser Makefile's
# URL_SRC + TEXT_SRC (its `STAGE=text` / `test-text` set): url parse/normalize/
# origin + html entities/tokenizer/text_emit. The DOM/CSS/layout/display-list
# graphical core (Etapa 7, which pulls image codecs) is intentionally excluded —
# that is why org.capyos.browser.text ships with `depends=` empty. The core uses
# only <string.h> (now provided by $(CAPYLIBC_STRING_OBJS)) + <stddef/stdint.h>,
# so it compiles freestanding. Consumption is through the versioned contract
# docs/reference/integration/browser-core-integration-contract.md; these headers
# are NEVER imported into src/ or include/ (kernel) — only into the ring-3
# binary. When the sibling is absent (CapyOS-only checkout) the app is simply not
# built (CAPYBROWSER_TEXT_AVAILABLE stays unset).
CAPYBROWSER_DIR ?= ../CapyBrowser
CAPYBROWSER_TEXT_OBJS :=
ifneq ($(strip $(CAPYBROWSER_DIR)),)
  ifneq ($(wildcard $(CAPYBROWSER_DIR)/src/text/html_text.h),)
    CAPYBROWSER_TEXT_AVAILABLE := 1
    CAPYBROWSER_TEXT_CFLAGS := -DCAPYOS_HAVE_CAPYBROWSER_TEXT \
                               -I$(CAPYBROWSER_DIR)/src/text \
                               -I$(CAPYBROWSER_DIR)/src/url
    # capy-browser-core's URL parser is named capy_url_parse, which collides
    # with capylibc-net's own capy_url_parse (used by capy_http_get). Rename the
    # CORE's symbol so the two coexist at compile + link. Applied ONLY to the
    # core TUs below (and matched by an in-source #define in capybrowse main.c);
    # deliberately NOT added to HOST_CFLAGS, which must keep capylibc-net's
    # capy_url_parse intact for the net tests.
    CAPYBROWSER_TEXT_RENAME := -Dcapy_url_parse=capybrowse_core_url_parse
    CAPYBROWSER_TEXT_OBJS := \
        $(CAPYLIBC_BUILD_DIR)/capybrowser-core/url_parse.o \
        $(CAPYLIBC_BUILD_DIR)/capybrowser-core/url_normalize.o \
        $(CAPYLIBC_BUILD_DIR)/capybrowser-core/origin.o \
        $(CAPYLIBC_BUILD_DIR)/capybrowser-core/html_entities.o \
        $(CAPYLIBC_BUILD_DIR)/capybrowser-core/html_tokenizer.o \
        $(CAPYLIBC_BUILD_DIR)/capybrowser-core/text_emit.o
    $(info [build] CapyBrowser text core detected at $(CAPYBROWSER_DIR)/src (capybrowse enabled))
  else
    $(info [build] CapyBrowser present but text core (src/text/html_text.h) absent; capybrowse skipped)
  endif
else
  $(info [build] CapyBrowser sibling not set; capybrowse text core unavailable)
endif

# ── Etapa 7 / Slice 7.1: CapyBrowser graphical core (display list) ──────────
# The CapyOS-side render backend (userland/bin/capybrowse/browser_render.c) and
# its host test consume the DECOUPLED capy-browser-core display list (struct
# capy_dl, src/displaylist/display_list.h, which pulls dom/css/layout headers).
# Detected separately from the text core: when present, host-test + ring-3 builds
# add -DCAPYOS_HAVE_CAPYBROWSER_CORE + the four sibling include paths. Only the
# headers are consumed for Slice 7.1 (the renderer walks the plain-data display
# list); no extra sibling TUs are linked yet (those arrive with the pipeline
# wiring slice). Same decoupling discipline as the text core: never imported
# into src/ or include/ (kernel) -- only the ring-3 binary + host tests.
CAPYBROWSER_CORE_CFLAGS :=
ifneq ($(strip $(CAPYBROWSER_DIR)),)
  ifneq ($(wildcard $(CAPYBROWSER_DIR)/src/displaylist/display_list.h),)
    CAPYBROWSER_CORE_AVAILABLE := 1
    CAPYBROWSER_CORE_CFLAGS := -DCAPYOS_HAVE_CAPYBROWSER_CORE \
                               -I$(CAPYBROWSER_DIR)/src/displaylist \
                               -I$(CAPYBROWSER_DIR)/src/css \
                               -I$(CAPYBROWSER_DIR)/src/html \
                               -I$(CAPYBROWSER_DIR)/src/js \
                               -I$(CAPYBROWSER_DIR)/src/layout \
                               -I$(CAPYBROWSER_DIR)/src/page
    $(info [build] CapyBrowser graphical core (display list) detected; browser_render enabled)
  endif
endif

# ── Etapa 7 / Slice 7.3: CapyBrowser graphical PIPELINE TUs (HTML->display-list) ──
# When the graphical core sibling is present, the 11 pure core TUs (DOM + CSS +
# cascade + layout + display-list + their url/text deps) are compiled as ring-3
# userland objects so a binary (capygfx) can drive the full pipeline via the
# CapyOS adapter (browser_pipeline.c). Built into a DEDICATED object dir, into a
# separate build tree from HOST_CFLAGS/browser_pipeline_tests (whose own
# TEST_PIPELINE_INCLUDES do NOT include this rename, so the host pipeline test
# is unaffected either way). Never linked into the kernel. The pipeline cflags
# add the url/ + text/ include paths the core TUs need on top of the
# display-list include set (CAPYBROWSER_CORE_CFLAGS), PLUS the same
# `capy_url_parse` -> `capybrowse_core_url_parse` rename the text core uses
# (CAPYBROWSER_TEXT_RENAME), applied here to ALL 6 graphical-core source dirs
# uniformly (url/text/html/css/layout/displaylist) so their internal
# cross-references to the core's OWN url-resolution function stay consistent.
# Etapa 7 / Slice 7.5 (alpha.303): this is what lets a ring-3 binary link BOTH
# this core AND capylibc-net (real, unrenamed `capy_url_parse`) in the same
# ELF -- e.g. capygfx linking browser_fetch for network image fetch. Neither
# browser_pipeline.c, browser_render_pixel.c nor capygfx/main.c reference
# `capy_url_parse` directly (confirmed by grep), so the rename is a no-op for
# them and only changes the graphical core's own exported symbol name.
ifneq ($(strip $(CAPYBROWSER_CORE_AVAILABLE)),)
CAPYBROWSER_GFX_RENAME := -Dcapy_url_parse=capybrowse_core_url_parse
CAPYBROWSER_PIPELINE_CFLAGS := $(CAPYBROWSER_CORE_CFLAGS) \
                               -I$(CAPYBROWSER_DIR)/src/url \
                               -I$(CAPYBROWSER_DIR)/src/text \
                               $(CAPYBROWSER_GFX_RENAME)
CAPYBROWSER_PIPELINE_OBJS := \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/url_parse.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/url_normalize.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/origin.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/html_entities.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/html_tokenizer.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/text_shape.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/dom.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/html_parse.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/html_parse_stream.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/css_parse.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/css_style.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/css_style_at.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/css_style_apply.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/css_style_match.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/cascade.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/layout.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/layout_px.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/layout_px_inline.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/layout_px_extra.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/display_list.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js_lexer.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js_bridge.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js_vm.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js_eval.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js_builtins.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js_canvas.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js_canvas2d.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js_expr.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js_runtime.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_heap.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_env.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_regex.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_stdlib.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_stdlib_extra.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_stdlib_es.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_dom.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_dom_call.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_webapi.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_modules.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_ce_shadow.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_worker.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_mod_run.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_edit.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_lexer.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_bc_emit.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_bc_stmt.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_bc_ext.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_bc_run.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_tokbuf.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_eval.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_eval_fn.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/capy_js2_stmt.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/page_render.o

# One rule per sibling source dir feeding the shared output dir; Make selects the
# rule whose source exists for each (unique) stem.
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYBROWSER_DIR)/src/url/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYBROWSER_DIR)/src/text/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYBROWSER_DIR)/src/html/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYBROWSER_DIR)/src/js/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYBROWSER_DIR)/src/css/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYBROWSER_DIR)/src/layout/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYBROWSER_DIR)/src/displaylist/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYBROWSER_DIR)/src/page/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) $(DEPFLAGS64) -c $< -o $@

# CapyOS-side pipeline adapter + pixel rasterizer + shared console font, built as
# ring-3 objects with the pipeline cflags (for the capygfx graphical render path).
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_pipeline.o: $(USERLAND_DIR)/bin/capybrowse/browser_pipeline.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) -Iuserland/bin/capybrowse $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_render_pixel.o: $(USERLAND_DIR)/bin/capybrowse/browser_render_pixel.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) -Iuserland/bin/capybrowse $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_resources.o: $(USERLAND_DIR)/bin/capybrowse/browser_resources.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) -Iuserland/bin/capybrowse $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_navigation.o: $(USERLAND_DIR)/bin/capybrowse/browser_navigation.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_PIPELINE_CFLAGS) -Iuserland/bin/capybrowse $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_downloads.o: $(USERLAND_DIR)/bin/capybrowse/browser_downloads.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Iuserland/bin/capybrowse $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_history.o: $(USERLAND_DIR)/bin/capybrowse/browser_history.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Iuserland/bin/capybrowse $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/font8x8_data.o: src/gui/core/font8x8_data.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(DEPFLAGS64) -c $< -o $@
endif

# ── Etapa 7 / Slice 7.4: CapyCodecs image-decode core (capy-codec-image v2) ──
# When the CapyCodecs sibling is present, its pure image decoders + the in-tree
# tinf inflater compile alongside the CapyOS adapter (browser_image.c) so a ring-3
# binary / focused host test can decode BMP/PNG/JPEG/QOI/ICO -> ARGB32. Pure, no
# host libc; no symbol collision with the CapyBrowser core (distinct prefixes).
# Never linked into the kernel. CAPYCODECS_IMAGE_SRCS / TINF_IMAGE_SRCS are reused
# by the focused host test and (Slice 7.4b) the ring-3 capygfx link.
CAPYCODECS_DIR ?= ../CapyCodecs
CAPYCODECS_IMAGE_CFLAGS :=
ifneq ($(strip $(CAPYCODECS_DIR)),)
  ifneq ($(wildcard $(CAPYCODECS_DIR)/src/image/capy_image.h),)
    CAPYCODECS_IMAGE_AVAILABLE := 1
    CAPYCODECS_IMAGE_CFLAGS := -DCAPYOS_HAVE_CAPYCODECS_IMAGE \
                               -I$(CAPYCODECS_DIR)/src/image -Ithird_party/tinf
    $(info [build] CapyCodecs image core (capy-codec-image) detected; image decode enabled)
  endif
endif
CAPYCODECS_IMAGE_SRCS := \
	$(CAPYCODECS_DIR)/src/image/image.c \
	$(CAPYCODECS_DIR)/src/image/detect.c \
	$(CAPYCODECS_DIR)/src/image/metadata.c \
	$(CAPYCODECS_DIR)/src/image/bmp_decode.c \
	$(CAPYCODECS_DIR)/src/image/png_decode.c \
	$(CAPYCODECS_DIR)/src/image/jpeg_decode.c \
	$(CAPYCODECS_DIR)/src/image/qoi_decode.c \
	$(CAPYCODECS_DIR)/src/image/ico_decode.c \
	$(CAPYCODECS_DIR)/src/image/gif_decode.c \
	$(CAPYCODECS_DIR)/src/image/webp_decode.c \
	$(CAPYCODECS_DIR)/src/image/webp_vp8l.c \
	$(CAPYCODECS_DIR)/src/image/webp_vp8.c

CAPYCODECS_VIDEO_AVAILABLE :=
CAPYCODECS_VIDEO_CFLAGS :=
ifneq ($(strip $(CAPYCODECS_DIR)),)
  ifneq ($(wildcard $(CAPYCODECS_DIR)/src/video/capy_video.h),)
    CAPYCODECS_VIDEO_AVAILABLE := 1
    CAPYCODECS_VIDEO_CFLAGS := -DCAPYOS_HAVE_CAPYCODECS_VIDEO \
                               -I$(CAPYCODECS_DIR)/src/video
    include $(CAPYCODECS_DIR)/src/video/sources.mk
    CAPYCODECS_VIDEO_SRCS := $(addprefix $(CAPYCODECS_DIR)/src/video/,$(CAPY_VIDEO_SOURCE_NAMES))
    ifneq ($(strip $(CAPY_VIDEO_VP9_SRCS)),)
      CAPYCODECS_VIDEO_CFLAGS += -DCAPYOS_HAVE_CAPYCODECS_VP9
      CAPYCODECS_VIDEO_SRCS += $(addprefix $(CAPYCODECS_DIR)/src/video/,$(CAPY_VIDEO_VP9_SRCS))
    endif
    $(info [build] CapyCodecs video core (capy-codec-video v1) detected; video decode enabled)
  endif
endif

# Etapa 10: pure bounded WAV codec consumed by the CapyOS audio service. The
# codec owns no file/device I/O; CapyOS supplies the allocator, policy and HDA
# output. The source inventory remains owned by the pinned codec repository.
CAPYCODECS_AUDIO_AVAILABLE :=
ifneq ($(strip $(CAPYCODECS_DIR)),)
  ifneq ($(wildcard $(CAPYCODECS_DIR)/src/audio/capy_audio.h),)
    CAPYCODECS_AUDIO_AVAILABLE := 1
    CFLAGS64 += -DCAPYOS_HAVE_CAPYCODECS_AUDIO -I$(CAPYCODECS_DIR)/src/audio
    include $(CAPYCODECS_DIR)/src/audio/sources.mk
    CAPYCODECS_AUDIO_SRCS := $(addprefix $(CAPYCODECS_DIR)/src/audio/,$(CAPY_AUDIO_SOURCE_NAMES))
    CAPYOS64_OBJS += $(addprefix $(BUILD)/x86_64/capycodecs-audio/,$(CAPY_AUDIO_SOURCE_NAMES:.c=.o))
    $(info [build] CapyCodecs audio core (capy-codec-audio v1) detected)
  endif
endif

$(BUILD)/x86_64/capycodecs-audio/%.o: $(CAPYCODECS_DIR)/src/audio/%.c | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@

ifneq ($(strip $(CAPYCODECS_IMAGE_AVAILABLE)),)
  CFLAGS64 += -DCAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE -I$(CAPYCODECS_DIR)/src/image
  CAPYOS64_OBJS += \
	$(BUILD)/x86_64/capycodecs-image/image.o \
	$(BUILD)/x86_64/capycodecs-image/bmp_decode.o \
	$(BUILD)/x86_64/capycodecs-image/png_decode.o \
	$(BUILD)/x86_64/capycodecs-image/jpeg_decode.o
endif

$(BUILD)/x86_64/capycodecs-image/%.o: $(CAPYCODECS_DIR)/src/image/%.c | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@
TINF_IMAGE_SRCS := \
	third_party/tinf/tinflate.c \
	third_party/tinf/tinfzlib.c \
	third_party/tinf/adler32.c
TINF_ALL_SRCS := \
	third_party/tinf/tinflate.c \
	third_party/tinf/tinfzlib.c \
	third_party/tinf/tinfgzip.c \
	third_party/tinf/adler32.c \
	third_party/tinf/crc32.c
CAPYLIBC_TINF_OBJS := \
	$(CAPYLIBC_BUILD_DIR)/third_party/tinf/tinflate.o \
	$(CAPYLIBC_BUILD_DIR)/third_party/tinf/tinfzlib.o \
	$(CAPYLIBC_BUILD_DIR)/third_party/tinf/tinfgzip.o \
	$(CAPYLIBC_BUILD_DIR)/third_party/tinf/adler32.o \
	$(CAPYLIBC_BUILD_DIR)/third_party/tinf/crc32.o

$(CAPYLIBC_BUILD_DIR)/third_party/tinf/%.o: third_party/tinf/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Ithird_party/tinf $(DEPFLAGS64) -c $< -o $@

# Slice 7.4b (ring-3): the same decode adapter + CapyCodecs decoders + tinf,
# compiled as ring-3 userland objects (CC64, freestanding) into the shared
# capybrowser-gfx/ dir, so the capygfx binary can decode an inline image IN
# RING-3. browser_image.o additionally needs the capybrowse include; all codec/
# tinf TUs take the CapyCodecs include set. Distinct stems from the CapyBrowser
# core TUs -> no pattern-rule collision. Never linked into the kernel.
ifneq ($(strip $(CAPYCODECS_IMAGE_AVAILABLE)),)
CAPYCODECS_IMAGE_GFX_OBJS := \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_image.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/image.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/detect.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/metadata.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/bmp_decode.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/png_decode.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/jpeg_decode.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/qoi_decode.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/ico_decode.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/gif_decode.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/webp_decode.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/webp_vp8l.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/webp_vp8.o

$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_image.o: $(USERLAND_DIR)/bin/capybrowse/browser_image.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Iuserland/bin/capybrowse $(CAPYCODECS_IMAGE_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYCODECS_DIR)/src/image/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Os $(CAPYCODECS_IMAGE_CFLAGS) $(DEPFLAGS64) -c $< -o $@
endif

ifneq ($(strip $(CAPYCODECS_VIDEO_AVAILABLE)),)
CAPYCODECS_VIDEO_GFX_OBJS := \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_video.o \
	$(addprefix $(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/,$(CAPY_VIDEO_SOURCE_NAMES:.c=.o)) \
	$(addprefix $(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/,$(CAPY_VIDEO_VP9_SRCS:.c=.o))

$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_video.o: $(USERLAND_DIR)/bin/capybrowse/browser_video.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Os -Iuserland/bin/capybrowse $(CAPYCODECS_IMAGE_CFLAGS) $(CAPYCODECS_VIDEO_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYCODECS_DIR)/src/video/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Os $(CAPYCODECS_IMAGE_CFLAGS) $(CAPYCODECS_VIDEO_CFLAGS) $(DEPFLAGS64) -c $< -o $@
endif

# Browser/userland-only AAC-LC decoder (NEVER linked into kernel capyos64.bin).
CAPYCODECS_AAC_AVAILABLE :=
CAPYCODECS_AAC_CFLAGS :=
CAPYCODECS_AAC_GFX_OBJ :=
CAPYCODECS_AAC_SRCS :=
ifneq ($(strip $(CAPYCODECS_DIR)),)
  ifneq ($(wildcard $(CAPYCODECS_DIR)/src/audio/aac_decode.h),)
    CAPYCODECS_AAC_AVAILABLE := 1
    CAPYCODECS_AAC_CFLAGS := -DCAPYOS_HAVE_CAPYCODECS_AAC -I$(CAPYCODECS_DIR)/src/audio
    CAPYCODECS_AAC_SRCS := $(addprefix $(CAPYCODECS_DIR)/src/audio/,$(CAPY_AUDIO_AAC_SRCS))
    CAPYCODECS_AAC_GFX_OBJ := $(addprefix $(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/,$(CAPY_AUDIO_AAC_SRCS:.c=.o))
$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/aac_%.o: $(CAPYCODECS_DIR)/src/audio/aac_%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Os $(CAPYCODECS_IMAGE_CFLAGS) $(CAPYCODECS_VIDEO_CFLAGS) $(CAPYCODECS_AAC_CFLAGS) $(DEPFLAGS64) -c $< -o $@
  endif
endif

# Cross-repo compile rules: build the CapyBrowser text-core TUs as ring-3
# userland objects under USERLAND_CFLAGS + the sibling include paths. The linked
# binary supplies the freestanding <string.h> via $(CAPYLIBC_STRING_OBJS). Two
# rules (url/ and text/) feed one output dir; Make selects the rule whose sibling
# source exists for each stem.
$(CAPYLIBC_BUILD_DIR)/capybrowser-core/%.o: $(CAPYBROWSER_DIR)/src/url/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_TEXT_CFLAGS) $(CAPYBROWSER_TEXT_RENAME) $(DEPFLAGS64) -c $< -o $@

$(CAPYLIBC_BUILD_DIR)/capybrowser-core/%.o: $(CAPYBROWSER_DIR)/src/text/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_TEXT_CFLAGS) $(CAPYBROWSER_TEXT_RENAME) $(DEPFLAGS64) -c $< -o $@

# F4 seção c parte 2/2 (2026-05-08): libcapy-net high-level userland
# TCP client façade. Built as a separate object set so binaries that
# don't need network I/O (hello, capysh) aren't forced to link the
# extra ~6 KB. Future libcapy-net users (browser adapters,
# update-agent fetch path) will pull this in via $(CAPYLIBC_NET_OBJS).
CAPYLIBC_NET_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_endian.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_inet.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_tcp.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_error.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_resolve.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_url.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_tls.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http_chunked.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http_request.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http_pool.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http2.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http2_huffman.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http2_client.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http_transport.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http_client.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_brotli_tables.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_brotli_huff.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_brotli.o \
	$(CAPYLIBC_BUILD_DIR)/third_party/brotli/rfc7932_dict.o \
	$(CAPYLIBC_TINF_OBJS) \
	$(CAPYLIBC_TLS_OBJS)

$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_brotli.o \
$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_brotli_tables.o \
$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_brotli_huff.o: \
$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/%.o: $(USERLAND_DIR)/lib/capylibc-net/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Ithird_party/brotli $(DEPFLAGS64) -c $< -o $@

$(CAPYLIBC_BUILD_DIR)/third_party/brotli/rfc7932_dict.o: third_party/brotli/rfc7932_dict.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Ithird_party/brotli $(DEPFLAGS64) -c $< -o $@

$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http_transport.o: $(USERLAND_DIR)/lib/capylibc-net/capy_net_http_transport.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Ithird_party/tinf $(DEPFLAGS64) -c $< -o $@

$(CAPYLIBC_BUILD_DIR)/lib/capylibc-net/capy_net_http_client.o: $(USERLAND_DIR)/lib/capylibc-net/capy_net_http_client.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Ithird_party/tinf $(DEPFLAGS64) -c $< -o $@

CAPYLIBC_TLS_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_config.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_context.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_trust.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_trust_bundle.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_backend_plan.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_bearssl_state.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_bearssl_adapter.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_backend.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_session_cache.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls.o

# Etapa 5 / Slices 5.4+5.6: REAL userland TLS handshake. PROMOTED TO DEFAULT in
# alpha.264 after the Etapa 5 external gate passed (flag-on build +
# `make smoke-x64-vmware-tls-handshake` + `release-check`). The standard build
# now does real userland TLS (capy_tls_is_supported()==1). Opt out with
# `make ... CAPYOS_TLS_USERLAND_HANDSHAKE=0` to restore the legacy fail-closed
# userland TLS (e.g. for size-constrained or diagnostic builds). Only affects
# the ring-3 USERLAND_CFLAGS build; HOST_CFLAGS unit tests are unchanged.
# BearSSL has a dedicated userland object set. Reusing $(BEARSSL_OBJS) would
# leak kernel-only flags (notably stack-canary references) into ring-3 static
# binaries and break the freestanding link. The separate objects consistently
# inherit USERLAND_CFLAGS, including the task-local SSE2 contract. The in-tree trust
# anchors are compiled as userland too; br_prng_seeder_system is provided by
# capy_tls_backend.c.
CAPYOS_TLS_USERLAND_HANDSHAKE ?= 1
ifneq ($(CAPYOS_TLS_USERLAND_HANDSHAKE),0)
USERLAND_CFLAGS += -DCAPYOS_TLS_USERLAND_HANDSHAKE
CAPYLIBC_TLS_OBJS += \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls_handshake.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls13_kdf.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls13_rec.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc-tls/capy_tls13_hs.o \
	$(CAPYLIBC_BUILD_DIR)/security/tls_trust_anchors.o \
	$(BEARSSL_USERLAND_OBJS)
$(CAPYLIBC_BUILD_DIR)/security/%.o: src/security/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/third_party/bearssl/%.o: $(BEARSSL_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(BEARSSL_USERLAND_CFLAGS) \
		-I$(BEARSSL_DIR)/src $(DEPFLAGS64) -c $< -o $@
endif

.PHONY: capylibc capylibc-net capylibc-tls
capylibc: $(CAPYLIBC_OBJS)
	@echo "[ok] capylibc objects assembled: $(CAPYLIBC_OBJS)"

capylibc-net: $(CAPYLIBC_NET_OBJS)
	@echo "[ok] capylibc-net objects assembled: $(CAPYLIBC_NET_OBJS)"

# Fast host gate for the userland network facade. It deliberately uses a tiny
# TLS fail-closed stub; the full `make test` gate still covers real capylibc-tls.
TEST_CAPYLIBC_NET_BIN := $(BUILD)/tests/test_capylibc_net_focused
TEST_CAPYLIBC_NET_SRCS := \
	tests/userland/test_capylibc_net_focused_main.c \
	tests/userland/test_capylibc_net.c \
	tests/userland/test_capylibc_net_url.c \
	tests/userland/test_capylibc_net_http.c \
	tests/userland/test_capylibc_net_chunked.c \
	userland/lib/capylibc-net/capy_net_endian.c \
	userland/lib/capylibc-net/capy_net_inet.c \
	userland/lib/capylibc-net/capy_net_tcp.c \
	userland/lib/capylibc-net/capy_net_error.c \
	userland/lib/capylibc-net/capy_net_resolve.c \
	userland/lib/capylibc-net/capy_net_url.c \
	userland/lib/capylibc-net/capy_net_tls.c \
	userland/lib/capylibc-net/capy_net_http.c \
	userland/lib/capylibc-net/capy_net_http_chunked.c \
	userland/lib/capylibc-net/capy_net_http_request.c \
	userland/lib/capylibc-net/capy_net_http_pool.c \
	userland/lib/capylibc-net/capy_net_http2.c \
	userland/lib/capylibc-net/capy_net_http2_huffman.c \
	userland/lib/capylibc-net/capy_net_http2_client.c \
	userland/lib/capylibc-net/capy_net_http_transport.c \
	userland/lib/capylibc-net/capy_net_http_client.c \
	$(TINF_ALL_SRCS)

$(TEST_CAPYLIBC_NET_BIN): $(TEST_CAPYLIBC_NET_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Itests/userland -Iuserland/lib/capylibc-net \
		-o $@ $(TEST_CAPYLIBC_NET_SRCS)

.PHONY: test-capylibc-net
test-capylibc-net: $(TEST_CAPYLIBC_NET_BIN)
	$(TEST_CAPYLIBC_NET_BIN)

TEST_BROWSER_FETCH_BIN := $(BUILD)/tests/test_browser_fetch_focused
TEST_BROWSER_FETCH_SRCS := \
	tests/net/test_browser_fetch_focused_main.c \
	tests/net/test_browser_fetch.c \
	userland/bin/capybrowse/browser_fetch.c \
	userland/bin/capybrowse/browser_fetch_cors.c \
	userland/bin/capybrowse/page_budget.c \
	src/net/services/http/http_cache.c \
	src/net/services/http/http_cookies.c \
	src/net/services/http/http_session.c \
	src/net/services/http/http_fetch_policy.c \
	src/net/services/http/http_hsts.c \
	src/net/services/http/http_privacy.c \
	src/net/services/http/http_csp.c \
	userland/lib/capylibc-net/capy_net_url.c \
	userland/lib/capylibc-net/capy_net_error.c

$(TEST_BROWSER_FETCH_BIN): $(TEST_BROWSER_FETCH_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capybrowse \
		-o $@ $(TEST_BROWSER_FETCH_SRCS)

.PHONY: test-browser-fetch
test-browser-fetch: $(TEST_BROWSER_FETCH_BIN)
	$(TEST_BROWSER_FETCH_BIN)

capylibc-tls: $(CAPYLIBC_TLS_OBJS)
	@echo "[ok] capylibc-tls objects assembled: $(CAPYLIBC_TLS_OBJS)"

# ── User binary: hello (M4 phase 5b) ────────────────────────────────
# The first CapyOS user binary. Statically linked at the default
# x86_64 base address (0x400000), entry symbol `_start` from crt0.
# Phase 5c (this file) wraps the linked ELF into a kernel-linkable
# `.rodata` blob via objcopy; phase 5d will call
# `process_enter_user_mode` on it during boot.
HELLO_ELF = $(CAPYLIBC_BUILD_DIR)/bin/hello/hello.elf
HELLO_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/bin/hello/main.o \
	$(CAPYLIBC_OBJS)

$(HELLO_ELF): $(HELLO_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -e _start -o $@ $(HELLO_OBJS)

.PHONY: hello-elf
hello-elf: $(HELLO_ELF)
	@echo "[ok] user binary linked: $(HELLO_ELF)"

# Wrap the static ELF into an x86_64 ELF object the kernel linker
# can consume. objcopy with `-I binary -O elf64-x86-64` generates
# the magic symbols `_binary_hello_elf_start/_end/_size`; the
# `--rename-section` step moves the bytes into `.rodata` so the
# kernel image keeps the user code in read-only memory and so the
# section attributes match the kernel's other constant data. The
# objcopy input file MUST be named `hello.elf` (lowercase, no path
# components in the symbol stem) because the symbol stem is derived
# from the input basename verbatim. `cd` into the directory before
# running objcopy so the symbol prefix stays `_binary_hello_elf_`.
HELLO_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/hello/hello_elf_blob.o

$(HELLO_BLOB_OBJ): $(HELLO_ELF)
	@mkdir -p '$(dir $@)'
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		--add-section .note.GNU-stack=/dev/null \
		--set-section-flags .note.GNU-stack=noload,readonly \
		'$(notdir $<)' '$(abspath $@)'

.PHONY: hello-blob
hello-blob: $(HELLO_BLOB_OBJ)
	@echo "[ok] hello blob ready for kernel link: $(HELLO_BLOB_OBJ)"

# M5 phase B.1/B.2: second canonical user binary that exists only
# to be the target of an exec(). It writes "[exec-ok]\n" once and
# exits. Mirrors the hello rules verbatim except for the basename:
# the objcopy input file MUST be `exectarget.elf` so the magic
# symbols come out as `_binary_exectarget_elf_start/_end/_size`.
EXECTARGET_ELF = $(CAPYLIBC_BUILD_DIR)/bin/exectarget/exectarget.elf
EXECTARGET_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/bin/exectarget/main.o \
	$(CAPYLIBC_OBJS)

$(EXECTARGET_ELF): $(EXECTARGET_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -e _start -o $@ $(EXECTARGET_OBJS)

.PHONY: exectarget-elf
exectarget-elf: $(EXECTARGET_ELF)
	@echo "[ok] user binary linked: $(EXECTARGET_ELF)"

EXECTARGET_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/exectarget/exectarget_elf_blob.o

$(EXECTARGET_BLOB_OBJ): $(EXECTARGET_ELF)
	@mkdir -p '$(dir $@)'
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		'$(notdir $<)' '$(abspath $@)'

.PHONY: exectarget-blob
exectarget-blob: $(EXECTARGET_BLOB_OBJ)
	@echo "[ok] exectarget blob ready for kernel link: $(EXECTARGET_BLOB_OBJ)"

# M5 phase E.5: third canonical user binary, the interactive shell.
# Same template as exectarget; embeds /bin/capysh.elf into the kernel
# image as a third blob discovered through embedded_progs_lookup.
CAPYSH_ELF = $(CAPYLIBC_BUILD_DIR)/bin/capysh/capysh.elf
CAPYSH_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/bin/capysh/main.o \
	$(CAPYLIBC_OBJS)

$(CAPYSH_ELF): $(CAPYSH_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -e _start -o $@ $(CAPYSH_OBJS)

.PHONY: capysh-elf
capysh-elf: $(CAPYSH_ELF)
	@echo "[ok] user binary linked: $(CAPYSH_ELF)"

CAPYSH_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/capysh/capysh_elf_blob.o

$(CAPYSH_BLOB_OBJ): $(CAPYSH_ELF)
	@mkdir -p '$(dir $@)'
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		'$(notdir $<)' '$(abspath $@)'

.PHONY: capysh-blob
capysh-blob: $(CAPYSH_BLOB_OBJ)
	@echo "[ok] capysh blob ready for kernel link: $(CAPYSH_BLOB_OBJ)"

# Etapa 5 / Slice 5.6: userland TLS handshake smoke binary. Mirrors the
# capysh template, but TLS_SMOKE_OBJS additionally links $(CAPYLIBC_NET_OBJS)
# (which pulls in $(CAPYLIBC_TLS_OBJS); under CAPYOS_TLS_USERLAND_HANDSHAKE
# that includes the real BearSSL handshake + trust anchors) so the program
# can drive capy_http_get over HTTPS. The blob is embedded into the kernel
# image only under CAPYOS_TLS_HANDSHAKE_SMOKE (gated block below + the
# smoke-x64-vmware-tls-handshake target), so the default image is unchanged.
TLS_SMOKE_ELF = $(CAPYLIBC_BUILD_DIR)/bin/tls_smoke/tls_smoke.elf
TLS_SMOKE_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/bin/tls_smoke/main.o \
	$(CAPYLIBC_OBJS) \
	$(CAPYLIBC_NET_OBJS) \
	$(CAPYLIBC_STRING_OBJS)

$(TLS_SMOKE_ELF): $(TLS_SMOKE_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -e _start -o $@ $(TLS_SMOKE_OBJS)

.PHONY: tls-smoke-elf
tls-smoke-elf: $(TLS_SMOKE_ELF)
	@echo "[ok] user binary linked: $(TLS_SMOKE_ELF)"

# objcopy input MUST be `tls_smoke.elf` so the magic symbols come out as
# `_binary_tls_smoke_elf_start/_end` (consumed by embedded_progs.c).
TLS_SMOKE_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/tls_smoke/tls_smoke_elf_blob.o

$(TLS_SMOKE_BLOB_OBJ): $(TLS_SMOKE_ELF)
	@mkdir -p '$(dir $@)'
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		'$(notdir $<)' '$(abspath $@)'

.PHONY: tls-smoke-blob
tls-smoke-blob: $(TLS_SMOKE_BLOB_OBJ)
	@echo "[ok] tls_smoke blob ready for kernel link: $(TLS_SMOKE_BLOB_OBJ)"

# Gate: embed the tls_smoke blob into the kernel image only when the smoke
# is being built. The matching -DCAPYOS_TLS_HANDSHAKE_SMOKE (kernel TUs:
# embedded_progs.c registration + user_init boot hook + kernel_main branch)
# is passed via EXTRA_CFLAGS64 by the smoke target. Default OFF = unchanged.
ifdef CAPYOS_TLS_HANDSHAKE_SMOKE
CAPYOS64_OBJS += $(TLS_SMOKE_BLOB_OBJ)
endif

# ── User binary: capybrowse (Etapa 6 / Slice 6.4, ring-3 CapyBrowse Text) ───
# Built only when the CapyBrowser text core sibling is present (the 6.4a
# detection above set CAPYBROWSER_TEXT_AVAILABLE). Mirrors the tls_smoke
# template: a ring-3 ELF linking capylibc + capylibc-net (Etapa 5 HTTPS fetch) +
# the freestanding <string.h> ($(CAPYLIBC_STRING_OBJS), used by the core) + the
# published capy-browser-core text objects ($(CAPYBROWSER_TEXT_OBJS)) + the
# CapyOS-side view formatter. main.o and capybrowse_view.o compile with
# $(CAPYBROWSER_TEXT_CFLAGS) so they see the sibling html_text.h. CAPYBROWSE_OBJS
# is deferred (`=`) because $(CAPYLIBC_NET_OBJS) is defined earlier but expands
# fully at link time. The blob + boot-embedding for
# `make smoke-x64-vmware-capybrowse-text` are a follow-up slice (kernel-side
# registration, like tls_smoke); this block only produces the linkable ELF
# (verify with `make capybrowse-elf`).
ifdef CAPYBROWSER_TEXT_AVAILABLE
CAPYBROWSE_ELF = $(CAPYLIBC_BUILD_DIR)/bin/capybrowse/capybrowse.elf
CAPYBROWSE_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/bin/capybrowse/main.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capybrowse/capybrowse_view.o \
	$(CAPYLIBC_OBJS) \
	$(CAPYLIBC_NET_OBJS) \
	$(CAPYLIBC_STRING_OBJS) \
	$(CAPYBROWSER_TEXT_OBJS)

$(CAPYLIBC_BUILD_DIR)/bin/capybrowse/%.o: $(USERLAND_DIR)/bin/capybrowse/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYBROWSER_TEXT_CFLAGS) $(DEPFLAGS64) -c $< -o $@

$(CAPYBROWSE_ELF): $(CAPYBROWSE_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -e _start -o $@ $(CAPYBROWSE_OBJS)

.PHONY: capybrowse-elf
capybrowse-elf: $(CAPYBROWSE_ELF)
	@echo "[ok] user binary linked: $(CAPYBROWSE_ELF)"

# objcopy input MUST be `capybrowse.elf` so the magic symbols come out as
# `_binary_capybrowse_elf_start/_end` (consumed by embedded_progs.c).
CAPYBROWSE_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/capybrowse/capybrowse_elf_blob.o

$(CAPYBROWSE_BLOB_OBJ): $(CAPYBROWSE_ELF)
	@mkdir -p '$(dir $@)'
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		'$(notdir $<)' '$(abspath $@)'

.PHONY: capybrowse-blob
capybrowse-blob: $(CAPYBROWSE_BLOB_OBJ)
	@echo "[ok] capybrowse blob ready for kernel link: $(CAPYBROWSE_BLOB_OBJ)"

# Embed the capybrowse blob into the kernel image only under the smoke gate.
# The matching -DCAPYOS_CAPYBROWSE_SMOKE (kernel TUs: embedded_progs.c
# registration + user_init boot hook + kernel_main branch + process_exit latch)
# is passed via EXTRA_CFLAGS64 by the smoke target. Default OFF = unchanged.
ifdef CAPYOS_CAPYBROWSE_SMOKE
CAPYOS64_OBJS += $(CAPYBROWSE_BLOB_OBJ)
endif
endif

# ── User binary: capywpa (Etapa 11E, ring-3 WPA2-PSK/WPA3-SAE supplicant) ───
CAPYWPA_ELF = $(CAPYLIBC_BUILD_DIR)/bin/capywpa/capywpa.elf
CAPYWPA_BEARSSL_OBJS = $(patsubst $(BEARSSL_DIR)/%.c,$(CAPYLIBC_BUILD_DIR)/third_party/bearssl/%.o,$(WIFI_TEST_BEARSSL))
CAPYWPA_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/bin/capywpa/capywpa.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capywpa/wpa_crypto.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capywpa/wifi_ccmp.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capywpa/wpa3_sae.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capywpa/wpa_supplicant.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capywpa/wifi_80211.o \
	$(CAPYLIBC_OBJS) \
	$(CAPYLIBC_STRING_OBJS) \
	$(CAPYWPA_BEARSSL_OBJS)

$(CAPYLIBC_BUILD_DIR)/bin/capywpa/capywpa.o: $(USERLAND_DIR)/bin/capywpa/capywpa.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(BEARSSL_USERLAND_CFLAGS) $(DEPFLAGS64) -c $< -o $@

$(CAPYLIBC_BUILD_DIR)/bin/capywpa/%.o: $(SRC_DIR)/net/wifi/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(BEARSSL_USERLAND_CFLAGS) $(DEPFLAGS64) -c $< -o $@

$(CAPYWPA_ELF): $(CAPYWPA_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -e _start -o $@ $(CAPYWPA_OBJS)

.PHONY: capywpa-elf
capywpa-elf: $(CAPYWPA_ELF)
	@echo "[ok] user binary linked: $(CAPYWPA_ELF)"

# ── User binary: capymultifetch (Etapa 7 / Slice 7.5, ring-3 multi-fetch) ──────
# Ring-3 ELF proving the persistent multi-fetch runtime (browser_fetch.c) builds
# and links FREESTANDING: capylibc + capylibc-net (Etapa 5 TLS) + the CapyOS
# fetch-policy suite (http_cache/cookies/session/fetch_policy/hsts) compiled as
# ring-3 objects + browser_fetch + page_budget. NO CapyBrowser core (uses
# capylibc-net's capy_url_parse, no symbol rename). Always buildable (all sources
# in-tree). Verify with `make capymultifetch-elf`; the kernel boot hook + a
# `smoke-x64-*-browser-multifetch` against a cacheable controlled server are a
# follow-up slice (kernel-side registration, like capybrowse_text_smoke).
CAPYMULTIFETCH_ELF = $(CAPYLIBC_BUILD_DIR)/bin/capymultifetch/capymultifetch.elf
# One rule per source dir feeding the shared object dir; make selects the rule
# whose source exists for each (unique) stem. All freestanding CC64 +
# -Iuserland/bin/capybrowse for the browser_fetch/page_budget headers.
$(CAPYLIBC_BUILD_DIR)/capymultifetch/%.o: $(USERLAND_DIR)/bin/capymultifetch/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Iuserland/bin/capybrowse $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capymultifetch/%.o: $(USERLAND_DIR)/bin/capybrowse/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Iuserland/bin/capybrowse $(DEPFLAGS64) -c $< -o $@
$(CAPYLIBC_BUILD_DIR)/capymultifetch/%.o: src/net/services/http/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Iuserland/bin/capybrowse $(DEPFLAGS64) -c $< -o $@
CAPYMULTIFETCH_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/main.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/browser_fetch.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/browser_fetch_cors.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/page_budget.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_cache.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_cookies.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_session.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_fetch_policy.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_hsts.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_privacy.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_csp.o \
	$(CAPYLIBC_OBJS) \
	$(CAPYLIBC_NET_OBJS) \
	$(CAPYLIBC_STRING_OBJS)

$(CAPYMULTIFETCH_ELF): $(CAPYMULTIFETCH_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -e _start -o $@ $(CAPYMULTIFETCH_OBJS)

.PHONY: capymultifetch-elf
capymultifetch-elf: $(CAPYMULTIFETCH_ELF)
	@echo "[ok] user binary linked: $(CAPYMULTIFETCH_ELF)"

# objcopy input MUST be `capymultifetch.elf` so the magic symbols come out as
# `_binary_capymultifetch_elf_start/_end` (consumed by embedded_progs.c).
CAPYMULTIFETCH_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/capymultifetch/capymultifetch_elf_blob.o

$(CAPYMULTIFETCH_BLOB_OBJ): $(CAPYMULTIFETCH_ELF)
	@mkdir -p '$(dir $@)'
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		'$(notdir $<)' '$(abspath $@)'

.PHONY: capymultifetch-blob
capymultifetch-blob: $(CAPYMULTIFETCH_BLOB_OBJ)
	@echo "[ok] capymultifetch blob ready for kernel link: $(CAPYMULTIFETCH_BLOB_OBJ)"

# Embed the capymultifetch blob into the kernel image only under the smoke
# gate. The matching -DCAPYOS_MULTIFETCH_SMOKE (kernel TUs: embedded_progs.c
# registration + user_init boot hook + kernel_main branch + process_exit
# latch) is passed via EXTRA_CFLAGS64 by the smoke target. Default OFF =
# unchanged image.
ifdef CAPYOS_MULTIFETCH_SMOKE
CAPYOS64_OBJS += $(CAPYMULTIFETCH_BLOB_OBJ)
endif

# ── User binary: capyjs_smoke (Etapa 12, ring-3 CapyJS + DOM bridge gate) ────
CAPYJS_SMOKE_ELF = $(CAPYLIBC_BUILD_DIR)/bin/capyjs_smoke/capyjs_smoke.elf
CAPYJS_SMOKE_CFLAGS := $(CAPYBROWSER_PIPELINE_CFLAGS) -Iuserland/bin/capybrowse
CAPYJS_SMOKE_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/capyjs_smoke/main.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_pipeline.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_render_pixel.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/font8x8_data.o \
	$(CAPYBROWSER_PIPELINE_OBJS) \
	$(CAPYLIBC_OBJS) \
	$(CAPYLIBC_STRING_OBJS)
ifneq ($(strip $(CAPYCODECS_IMAGE_AVAILABLE)),)
CAPYJS_SMOKE_CFLAGS += $(CAPYCODECS_IMAGE_CFLAGS)
CAPYJS_SMOKE_OBJS += $(CAPYCODECS_IMAGE_GFX_OBJS) $(CAPYLIBC_TINF_OBJS)
endif
ifneq ($(strip $(CAPYCODECS_VIDEO_AVAILABLE)),)
CAPYJS_SMOKE_CFLAGS += $(CAPYCODECS_VIDEO_CFLAGS)
CAPYJS_SMOKE_OBJS += $(CAPYCODECS_VIDEO_GFX_OBJS)
endif
$(CAPYLIBC_BUILD_DIR)/capyjs_smoke/%.o: $(USERLAND_DIR)/bin/capyjs_smoke/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYJS_SMOKE_CFLAGS) $(DEPFLAGS64) -c $< -o $@

$(CAPYJS_SMOKE_ELF): $(CAPYJS_SMOKE_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -e _start -o $@ $(CAPYJS_SMOKE_OBJS)

.PHONY: capyjs-smoke-elf capyjs-smoke-blob
capyjs-smoke-elf: $(CAPYJS_SMOKE_ELF)
	@echo "[ok] user binary linked: $(CAPYJS_SMOKE_ELF)"

CAPYJS_SMOKE_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/capyjs_smoke/capyjs_smoke_elf_blob.o

$(CAPYJS_SMOKE_BLOB_OBJ): $(CAPYJS_SMOKE_ELF)
	@mkdir -p '$(dir $@)'
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		'$(notdir $<)' '$(abspath $@)'

capyjs-smoke-blob: $(CAPYJS_SMOKE_BLOB_OBJ)
	@echo "[ok] capyjs_smoke blob ready for kernel link: $(CAPYJS_SMOKE_BLOB_OBJ)"

ifdef CAPYOS_BROWSER_JS_DOM_SMOKE
CAPYOS64_OBJS += $(CAPYJS_SMOKE_BLOB_OBJ)
endif

CAPY_STRESS_ELF = $(CAPYLIBC_BUILD_DIR)/bin/capy_stress/capy_stress.elf
CAPY_STRESS_OBJS = $(CAPYLIBC_BUILD_DIR)/bin/capy_stress/main.o $(CAPYLIBC_OBJS)
$(CAPY_STRESS_ELF): $(CAPY_STRESS_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -z noexecstack -e _start -o $@ $(CAPY_STRESS_OBJS)

CAPY_STRESS_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/capy_stress/capy_stress_elf_blob.o
$(CAPY_STRESS_BLOB_OBJ): $(CAPY_STRESS_ELF)
	@mkdir -p '$(dir $@)'
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		--add-section .note.GNU-stack=/dev/null \
		--set-section-flags .note.GNU-stack=noload,readonly \
		'$(notdir $<)' '$(abspath $@)'

ifdef CAPYOS_ANTIFREEZE_SMOKE
CAPYOS64_OBJS += $(CAPY_STRESS_BLOB_OBJ)
endif

CAPYLANG_ELF := $(CAPYLIBC_BUILD_DIR)/bin/capylang/capylang.elf
CAPYLANG_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/capylang/capylang_elf_blob.o
$(CAPYLANG_BLOB_OBJ): $(CAPYLANG_ELF)
	@mkdir -p '$(dir $@)'
	cd '$(dir $<)' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		--add-section .note.GNU-stack=/dev/null \
		--set-section-flags .note.GNU-stack=noload,readonly \
		'$(notdir $<)' '$(abspath $@)'

ifdef CAPYOS_CAPYLANG_SMOKE
CAPYOS64_OBJS += $(CAPYLANG_BLOB_OBJ)
endif

# ── User binary: capygfx (Etapa 7 / Slice 7.2.2, ring-3 graphical surface smoke) ──
# Self-contained ring-3 ELF (capylibc only; NO CapyBrowser dependency) that
# exercises the Slice 7.2 graphical syscalls (window/fill/blit/present/poll)
# against the real kernel compositor. The blob is embedded into the kernel image
# only under CAPYOS_GFX_SMOKE (gated block below + the smoke-x64-*-capygfx
# targets), so the default image is unchanged.
CAPYGFX_ELF = $(CAPYLIBC_BUILD_DIR)/bin/capygfx/capygfx.elf
CAPYGFX_OBJS = \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/main.o \
	$(CAPYLIBC_OBJS)
# Etapa 7 / Slice 7.3: when the CapyBrowser graphical core is present, capygfx
# renders a REAL embedded HTML page via the pipeline (adapter browser_pipeline.c
# + the 11 core TUs + the 7.2 rasterizer); main.c is compiled with
# -DCAPYOS_HAVE_CAPYBROWSER_CORE (from the pipeline cflags) + the core includes,
# and the pipeline objects + freestanding <string.h> are linked. Absent the
# core, capygfx stays the self-contained pattern smoke (no CapyBrowser, no
# capylibc-net). Etapa 7 / Slice 7.5 (alpha.303): when the core IS present, its
# own `capy_url_parse` is compiled renamed (CAPYBROWSER_GFX_RENAME, see
# CAPYBROWSER_PIPELINE_CFLAGS), so capylibc-net's real `capy_url_parse` no
# longer collides and capygfx also links the multi-fetch runtime (below).
CAPYGFX_EXTRA_CFLAGS :=
ifneq ($(strip $(CAPYBROWSER_CORE_AVAILABLE)),)
CAPYGFX_EXTRA_CFLAGS := $(CAPYBROWSER_PIPELINE_CFLAGS) -Iuserland/bin/capybrowse -DCAPYOS_HAVE_BROWSER_FONT_BLOB
CAPYGFX_OBJS += \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_app.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_app_input.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_app_runtime.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_app_modules.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_app_sandbox_idb.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_app_rt_storage.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_app_smoke.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_ime_clipboard.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_font.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_font_ttf.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_font_blob.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_svg.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_render_px.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_media.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_media_audio.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_media_stream.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_media_mse.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_pages.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_ui_forms.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_pipeline.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_navigation.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_downloads.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_history.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_render_pixel.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/browser_resources.o \
	$(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/font8x8_data.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/toolbar.o \
	$(CAPYLIBC_BUILD_DIR)/bin/capygfx/toolbar_render.o \
	$(CAPYLIBC_STRING_OBJS) \
	$(CAPYLIBC_RT_OBJS) \
	$(CAPYBROWSER_PIPELINE_OBJS)
# Slice 7.4b: when CapyCodecs is also present, link the decode adapter + codecs +
# tinf and compile main.c with -DCAPYOS_HAVE_CAPYCODECS_IMAGE, so capygfx decodes
# an inline image IN RING-3 and blits it (else the IMAGE node stays a placeholder).
ifneq ($(strip $(CAPYCODECS_IMAGE_AVAILABLE)),)
CAPYGFX_EXTRA_CFLAGS += $(CAPYCODECS_IMAGE_CFLAGS)
CAPYGFX_OBJS += $(CAPYCODECS_IMAGE_GFX_OBJS)
endif
ifneq ($(strip $(CAPYCODECS_VIDEO_AVAILABLE)),)
CAPYGFX_EXTRA_CFLAGS += $(CAPYCODECS_VIDEO_CFLAGS)
CAPYGFX_OBJS += $(CAPYCODECS_VIDEO_GFX_OBJS)
endif
# Browser/userland-only FLAC + WebM A_VORBIS decoders (NEVER linked into kernel capyos64.bin).
CAPYCODECS_EXT_AUDIO_AVAILABLE :=
CAPYCODECS_EXT_AUDIO_CFLAGS :=
CAPYCODECS_EXT_AUDIO_GFX_OBJS :=
CAPYCODECS_EXT_AUDIO_SRCS :=
ifneq ($(strip $(CAPYCODECS_DIR)),)
  ifneq ($(wildcard $(CAPYCODECS_DIR)/src/audio/flac_decode.h),)
    ifneq ($(wildcard $(CAPYCODECS_DIR)/src/audio/webm_vorbis.h),)
      CAPYCODECS_EXT_AUDIO_AVAILABLE := 1
      CAPYCODECS_EXT_AUDIO_CFLAGS := -DCAPYOS_HAVE_CAPYCODECS_FLAC -DCAPYOS_HAVE_CAPYCODECS_WEBM_VORBIS -I$(CAPYCODECS_DIR)/src/audio
      CAPYCODECS_EXT_AUDIO_NAMES := $(CAPY_AUDIO_SOURCE_NAMES) $(CAPY_AUDIO_FLAC_SRCS) $(CAPY_AUDIO_WEBM_VORBIS_SRCS)
      CAPYCODECS_EXT_AUDIO_SRCS := $(addprefix $(CAPYCODECS_DIR)/src/audio/,$(CAPYCODECS_EXT_AUDIO_NAMES))
      CAPYCODECS_EXT_AUDIO_GFX_OBJS := $(addprefix $(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/,$(CAPYCODECS_EXT_AUDIO_NAMES:.c=.o))
$(CAPYCODECS_EXT_AUDIO_GFX_OBJS): $(CAPYLIBC_BUILD_DIR)/capybrowser-gfx/%.o: $(CAPYCODECS_DIR)/src/audio/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Os $(CAPYCODECS_IMAGE_CFLAGS) $(CAPYCODECS_VIDEO_CFLAGS) $(CAPYCODECS_AAC_CFLAGS) $(CAPYCODECS_EXT_AUDIO_CFLAGS) $(DEPFLAGS64) -c $< -o $@
    endif
  endif
endif

ifneq ($(strip $(CAPYCODECS_AAC_AVAILABLE)),)
CAPYGFX_EXTRA_CFLAGS += $(CAPYCODECS_AAC_CFLAGS)
CAPYGFX_OBJS += $(CAPYCODECS_AAC_GFX_OBJ)
endif
ifneq ($(strip $(CAPYCODECS_EXT_AUDIO_AVAILABLE)),)
CAPYGFX_EXTRA_CFLAGS += $(CAPYCODECS_EXT_AUDIO_CFLAGS)
CAPYGFX_OBJS += $(CAPYCODECS_EXT_AUDIO_GFX_OBJS)
endif
# Etapa 7 / Slice 7.5 (alpha.303): now that the graphical core's own
# `capy_url_parse` is renamed (CAPYBROWSER_GFX_RENAME, above), capygfx can also
# link capylibc-net (real, unrenamed `capy_url_parse`) + the multi-fetch
# runtime, for network image/sub-resource fetch through the mixed-content gate.
# Reuses the exact objects built for capymultifetch (same no-rename compile
# rules: $(CAPYLIBC_BUILD_DIR)/capymultifetch/%.o), so nothing here needs a
# dedicated object dir -- Make just links the same .o into both binaries.
$(CAPYLIBC_BUILD_DIR)/capygfx-net/browser_fetch.o: $(USERLAND_DIR)/bin/capybrowse/browser_fetch.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Iuserland/bin/capybrowse -DCAPYOS_HTTP_CLIENT_EX $(DEPFLAGS64) -c $< -o $@

$(CAPYLIBC_BUILD_DIR)/capygfx-net/%.o: $(USERLAND_DIR)/bin/capybrowse/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Iuserland/bin/capybrowse -DCAPYOS_HTTP_CLIENT_EX $(DEPFLAGS64) -c $< -o $@

CAPYGFX_EXTRA_CFLAGS += -DCAPYOS_HAVE_CAPYGFX_NET
CAPYGFX_OBJS += \
	$(CAPYLIBC_BUILD_DIR)/capygfx-net/browser_fetch.o \
	$(CAPYLIBC_BUILD_DIR)/capygfx-net/browser_fetch_cors.o \
	$(CAPYLIBC_BUILD_DIR)/capygfx-net/browser_iframe_sandbox.o \
	$(CAPYLIBC_BUILD_DIR)/capygfx-net/browser_indexeddb.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/page_budget.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_cache.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_cookies.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_session.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_fetch_policy.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_hsts.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_privacy.o \
	$(CAPYLIBC_BUILD_DIR)/capymultifetch/http_csp.o \
	$(CAPYLIBC_NET_OBJS)
endif

# Etapa 7 / Slice 7.5 (alpha.308): lancado de uma sessao de desktop viva
# (menu iniciar / open-browser-graphical), o capygfx precisa FICAR ABERTO --
# o loop interativo (poll ate WINDOW_CLOSE, com fail-safe de iteracoes) vira
# padrao no blob de producao. Os smokes boot-exclusivos (CAPYOS_GFX_SMOKE /
# CAPYOS_DESKTOP_GRAPHICAL_BROWSER_SMOKE) ficam FORA: seus markers COM1
# dependem do exit-0 imediato pos-present (alpha.290/294/303/304 inalterados).
ifneq (,$(CAPYOS_DESKTOP_GRAPHICAL_BROWSER))
ifeq (,$(CAPYOS_GFX_SMOKE)$(CAPYOS_DESKTOP_GRAPHICAL_BROWSER_SMOKE)$(CAPYOS_CAPYGFX_LIFECYCLE_SMOKE))
CAPYGFX_EXTRA_CFLAGS += -DCAPYGFX_DESKTOP_INTERACTIVE
endif
endif

$(CAPYLIBC_BUILD_DIR)/bin/capygfx/%.o: $(USERLAND_DIR)/bin/capygfx/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) $(CAPYGFX_EXTRA_CFLAGS) $(DEPFLAGS64) -c $< -o $@

$(CAPYLIBC_BUILD_DIR)/bin/capygfx/browser_font_blob.o: $(USERLAND_DIR)/bin/capygfx/browser_font_blob.S assets/display/font_noto_pack.bin assets/display/font_noto_arabic.ttf assets/display/font_cjk_fallback.bin
	@mkdir -p $(dir $@)
	$(CC64) -m64 -c $< -o $@

$(CAPYGFX_ELF): $(CAPYGFX_OBJS)
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -z noexecstack --gc-sections -e _start -o $@ $(CAPYGFX_OBJS)

.PHONY: capygfx-elf
capygfx-elf: $(CAPYGFX_ELF)
	@echo "[ok] user binary linked: $(CAPYGFX_ELF)"

# objcopy input MUST be `capygfx.elf` so the magic symbols come out as
# `_binary_capygfx_elf_start/_end` (consumed by embedded_progs.c).
CAPYGFX_BLOB_OBJ = $(CAPYLIBC_BUILD_DIR)/bin/capygfx/capygfx_elf_blob.o

$(CAPYGFX_BLOB_OBJ): $(CAPYGFX_ELF)
	@mkdir -p '$(dir $@)/stripped'
	$(OBJCOPY64) --strip-all '$<' '$(dir $@)/stripped/capygfx.elf'
	cd '$(dir $@)/stripped' && $(OBJCOPY64) -I binary -O elf64-x86-64 \
		-B i386:x86-64 \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents \
		--add-section .note.GNU-stack=/dev/null \
		--set-section-flags .note.GNU-stack=noload,readonly \
		'capygfx.elf' '$(abspath $@)'

.PHONY: capygfx-blob
capygfx-blob: $(CAPYGFX_BLOB_OBJ)
	@echo "[ok] capygfx blob ready for kernel link: $(CAPYGFX_BLOB_OBJ)"

# Embed the capygfx blob into the kernel image only under the smoke gate. The
# matching -DCAPYOS_GFX_SMOKE (kernel TUs: embedded_progs.c registration +
# user_init boot hook + kernel_main branch (compositor_init +
# syscall_gfx_install_default_ops) + process_exit latch) is passed via
# EXTRA_CFLAGS64 by the smoke target. Default OFF = unchanged.
#
# Etapa 7 / Slice 7.5 (alpha.304): CAPYOS_DESKTOP_GRAPHICAL_BROWSER embeds the
# SAME blob for a completely different (non-boot-exclusive) purpose: launching
# capygfx as an ordinary process from a shell command WHILE the normal
# login->desktop flow runs untouched (kernel_spawn_capygfx_desktop, see
# include/kernel/user_init.h). Either gate is sufficient; embedding the blob
# twice is avoided by the single combined check below.
# P04 (Etapa 16B): embed capygfx blob ONLY for the standalone CAPYOS_GFX_SMOKE
# gate. Production desktop builds stage CAPYBRW.ELF + NOTO.BIN + BRWMAN.CFG on
# the ESP, verify and install them into encrypted CapyFS v3, and stream from
# disk with zero redundant copy inside capyos64.bin.
ifneq (,$(CAPYOS_GFX_SMOKE))
CAPYOS64_OBJS += $(CAPYGFX_BLOB_OBJ)
endif

SYSTEM_PKG_DIR := $(BUILD)/system-pkg
SYSTEM_PKG_MANIFEST := $(SYSTEM_PKG_DIR)/BRWMAN.CFG
.PHONY: system-browser-pkg
system-browser-pkg: $(CAPYGFX_ELF) assets/display/font_noto_pack.bin
	@mkdir -p "$(SYSTEM_PKG_DIR)/stripped"
	$(OBJCOPY64) --strip-all "$(CAPYGFX_ELF)" "$(SYSTEM_PKG_DIR)/stripped/capybrowser.elf"
	@ver=$$(cat "$(CAPYBROWSER_DIR)/VERSION" 2>/dev/null || echo "0.8.2"); \
	python3 tools/scripts/gen_browser_manifest.py \
		--elf "$(SYSTEM_PKG_DIR)/stripped/capybrowser.elf" \
		--font "assets/display/font_noto_pack.bin" \
		--version "$$ver" \
		--out-dir "$(SYSTEM_PKG_DIR)"

# Sessao 6 (2026-05-05): regras do navegador legado erradicadas.
# Serao reabertas somente por adaptador versionado na etapa correta.

$(BUILD)/x86_64/third_party/bearssl/%.o: $(BEARSSL_DIR)/%.c | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@

$(BUILD)/x86_64/third_party/tinf/%.o: third_party/tinf/%.c | $(BUILD) $(BUILD_GEN)
	@mkdir -p $(dir $@)
	$(CC64) $(CFLAGS64) $(DEPFLAGS64) -c $< -o $@

.PHONY: check-desktop-sources
check-desktop-sources:
	@set -e; for source in \
	  $(patsubst $(BUILD)/x86_64/capyui-desktop/%.o,$(DESKTOP_SRC_ROOT)/%.c,$(DESKTOP_OBJS)) \
	  $(patsubst $(BUILD)/x86_64/capyui-window/%.o,$(WINDOW_SRC_ROOT)/%.c,$(WINDOW_OBJS)) \
	  $(patsubst $(BUILD)/x86_64/capyui-apps/%.o,$(APPS_SRC_ROOT)/%.c,$(APPS_OBJS)); do \
	    test -f "$$source" || { echo "[err] incomplete desktop source integration: $$source"; exit 2; }; \
	  done

# An existing object/kernel must not hide missing sibling sources.
$(CAPYOS_ELF64): $(CAPYOS64_OBJS) $(SRC_DIR)/arch/x86_64/linker64.ld | $(BUILD) check-desktop-sources
	$(LD64) -T $(LINKER64_SCRIPT) $(LDFLAGS64) -o $@ $(CAPYOS64_OBJS)

X64_BUILD_VARIANT_FILE := $(BUILD)/.x64-build-variant

.PHONY: prepare-x64-toolchain
prepare-x64-toolchain: check-desktop-sources | $(BUILD)
	@mkdir -p $(BUILD)/x86_64
	@{ \
		printf '%s\n' 'toolchain=$(TOOLCHAIN64)'; \
		printf '%s\n' 'cc=$(CC64)'; \
		printf '%s\n' 'profile=$(PROFILE)'; \
		printf '%s\n' 'cflags=$(CFLAGS64)'; \
		printf '%s\n' 'efi-cflags=$(EFI_CFLAGS)'; \
		printf '%s\n' 'userland-extra=$(EXTRA_USERLAND_CFLAGS)'; \
		printf '%s\n' 'desktop-root=$(DESKTOP_SRC_ROOT)'; \
		printf '%s\n' 'window-root=$(WINDOW_SRC_ROOT)'; \
		printf '%s\n' 'apps-root=$(APPS_SRC_ROOT)'; \
		printf '%s\n' 'capyai-dir=$(CAPYAI_DIR)'; \
		printf '%s\n' 'capyai-fg-bundle-base=$(CAPYAI_FG_BUNDLE_BASE)'; \
		printf '%s\n' 'capybrowser-dir=$(CAPYBROWSER_DIR)'; \
		printf '%s\n' 'capycodecs-dir=$(CAPYCODECS_DIR)'; \
	} > "$(X64_BUILD_VARIANT_FILE).tmp"
	@if [ ! -f "$(X64_BUILD_VARIANT_FILE)" ] || \
	    ! cmp -s "$(X64_BUILD_VARIANT_FILE).tmp" "$(X64_BUILD_VARIANT_FILE)"; then \
		echo "[build] x64 build variant changed; rebuilding kernel, loader and userland artifacts."; \
		rm -rf "$(BUILD)/x86_64" "$(BUILD)/userland" "$(BUILD)/boot" "$(CAPYOS_ELF64)"; \
		mkdir -p "$(BUILD)/x86_64"; \
		mv "$(X64_BUILD_VARIANT_FILE).tmp" "$(X64_BUILD_VARIANT_FILE)"; \
	else \
		rm -f "$(X64_BUILD_VARIANT_FILE).tmp"; \
	fi
	@printf '%s\n' "$(TOOLCHAIN64)" > "$(BUILD)/x86_64/.toolchain"

.PHONY: all64
ifeq ($(X64_TOOLCHAIN_PREPARED),1)
all64: $(CAPYOS_ELF64)
else
all64: prepare-x64-toolchain
	$(MAKE) $(CAPYOS_ELF64) TOOLCHAIN64=$(TOOLCHAIN64) X64_TOOLCHAIN_PREPARED=1
endif

# UEFI loader (stub) ÃƒÂ¢Ã¢â€šÂ¬Ã¢â‚¬Â compila sÃƒÆ’Ã‚Â³ quando iso-uefi for chamado e gnu-efi estiver presente
$(EFI_LOADER_POLICY_OBJ): $(SRC_DIR)/boot/installer_disk_policy.c | $(BUILD) $(BUILD)/boot
	@mkdir -p $(dir $@)
	@if [ ! -f "$(EFI_INCLUDE_DIR)/efi.h" ]; then echo "gnu-efi headers ausentes. Instale gnu-efi ou defina EFI_PREFIX=/caminho/gnu-efi."; exit 1; fi
	$(EFI_CC) $(EFI_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(EFI_LOADER_INPUT_POLICY_OBJ): $(SRC_DIR)/boot/installer_input_policy.c | $(BUILD) $(BUILD)/boot
	@mkdir -p $(dir $@)
	@if [ ! -f "$(EFI_INCLUDE_DIR)/efi.h" ]; then echo "gnu-efi headers ausentes. Instale gnu-efi ou defina EFI_PREFIX=/caminho/gnu-efi."; exit 1; fi
	$(EFI_CC) $(EFI_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(EFI_LOADER_GPT_IDENTITY_OBJ): $(SRC_DIR)/boot/gpt_identity.c | $(BUILD) $(BUILD)/boot
	@mkdir -p $(dir $@)
	@if [ ! -f "$(EFI_INCLUDE_DIR)/efi.h" ]; then echo "gnu-efi headers ausentes. Instale gnu-efi ou defina EFI_PREFIX=/caminho/gnu-efi."; exit 1; fi
	$(EFI_CC) $(EFI_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(EFI_LOADER_BOOT_SLOT_OBJ): $(SRC_DIR)/boot/boot_slot.c | $(BUILD) $(BUILD)/boot
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(EFI_LOADER_BOOT_SLOT_OPS_OBJ): $(SRC_DIR)/boot/boot_slot_operations.c | $(BUILD) $(BUILD)/boot
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(EFI_LOADER_BOOT_SLOT_LIFECYCLE_OBJ): $(SRC_DIR)/boot/boot_slot_lifecycle.c | $(BUILD) $(BUILD)/boot
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(EFI_LOADER_BOOT_SLOT_STORE_OBJ): $(SRC_DIR)/boot/boot_slot_store.c | $(BUILD) $(BUILD)/boot
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(EFI_LOADER_SHA256_OBJ): $(SRC_DIR)/security/sha256.c | $(BUILD) $(BUILD)/boot
	@mkdir -p $(dir $@)
	$(EFI_CC) $(EFI_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(BUILD)/boot/uefi_loader/%.o: $(SRC_DIR)/boot/uefi_loader/%.c | $(BUILD) $(BUILD)/boot
	@mkdir -p $(dir $@)
	@if [ ! -f "$(EFI_INCLUDE_DIR)/efi.h" ]; then echo "gnu-efi headers ausentes. Instale gnu-efi ou defina EFI_PREFIX=/caminho/gnu-efi."; exit 1; fi
	$(EFI_CC) $(EFI_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c $< -o $@

$(UEFI_LOADER_ELF): $(EFI_LOADER_OBJS) | $(BUILD) $(BUILD)/boot
	@if [ ! -f "$(EFI_INCLUDE_DIR)/efi.h" ]; then echo "gnu-efi headers ausentes. Instale gnu-efi ou defina EFI_PREFIX=/caminho/gnu-efi."; exit 1; fi
	$(EFI_LD) $(EFI_LDFLAGS) -o $(UEFI_LOADER_ELF) $(EFI_LOADER_OBJS) $(EFI_LIBS)

$(UEFI_LOADER): $(UEFI_LOADER_ELF) | $(BUILD) $(BUILD)/boot
	# UEFI espera PE/COFF (nÃƒÆ’Ã‚Â£o ELF). Converte o ELF gerado pelo gnu-efi em BOOTX64.EFI.
	$(EFI_OBJCOPY) --subsystem=efi-app \
	  -j .text -j .rodata -j .sdata -j .data -j .dynamic -j .dynsym -j .rel -j .rela -j .reloc \
	  -O pei-x86-64 $(UEFI_LOADER_ELF) $(UEFI_LOADER)

ISO_REUSE_X64_VARIANT ?= 0
.PHONY: iso-uefi iso-uefi-build
# Official Linux/WSL host path: make all64 iso-uefi
ifeq ($(ISO_REUSE_X64_VARIANT),1)
iso-uefi: iso-uefi-build
else
iso-uefi: prepare-x64-toolchain
	$(MAKE) iso-uefi-build TOOLCHAIN64="$(TOOLCHAIN64)" X64_TOOLCHAIN_PREPARED=1
endif

iso-uefi-build: $(UEFI_LOADER) $(CAPYOS_ELF64) $(MANIFEST64) $(BOOT_CONFIG_BIN) $(MK_EFIBOOT_HOST) system-browser-pkg
	@if strings "$(CAPYOS_ELF64)" | grep -Fq '[music] deferred by migration bridge'; then \
		echo "[err] migration bridge is OTA-only; refusing installer ISO"; exit 2; \
	fi
	python3 tools/scripts/verify_official_boot_config.py $(BOOT_CONFIG_BIN)
	python3 tools/scripts/verify_installer_variant.py --kernel "$(CAPYOS_ELF64)" \
		--variant "$(X64_BUILD_VARIANT_FILE)" --iso "$(ISO_IMG_EFI)" \
		--last-built "$(ISO_LAST_BUILT_FILE)" --reuse "$(ISO_REUSE_X64_VARIANT)"
	@if [ "$(ISO_REUSE_X64_VARIANT)" != "1" ] && \
	    [ "$(CAPYOS_LOCAL_MODULES)" != "1" ] && \
	    strings "$(CAPYOS_ELF64)" | grep -Fq '[smoke] capyai-gui-async ready'; then \
		echo "[err] production ISO contains CAPYOS_CAPYAI_GUI_ASYNC_SMOKE"; exit 2; \
	fi
	@if [ "$(ISO_REUSE_X64_VARIANT)" != "1" ] && \
	    [ "$(CAPYOS_LOCAL_MODULES)" != "1" ] && \
	    strings "$(CAPYOS_ELF64)" | grep -Fq '[lab] update trust anchor overridden'; then \
		echo "[err] production ISO contains CAPYOS_UPDATE_LAB_TRUST_KEY_HEX"; exit 2; \
	fi
	mkdir -p $(EFI_BOOT)
	cp $(UEFI_LOADER) $(BOOTX64)
	mkdir -p $(ISO_DIR_EFI)/boot
	printf 'INSTALLER=1\n' > $(ISO_DIR_EFI)/CAPYOS.INI
	cp $(CAPYOS_ELF64) $(ISO_DIR_EFI)/boot/capyos64.bin
	cp $(MANIFEST64) $(ISO_DIR_EFI)/boot/manifest.bin
	cp $(BOOT_CONFIG_BIN) $(ISO_DIR_EFI)/boot/capycfg.bin
	cp $(SYSTEM_PKG_DIR)/CAPYBRW.ELF $(ISO_DIR_EFI)/boot/CAPYBRW.ELF
	cp $(SYSTEM_PKG_DIR)/NOTO.BIN $(ISO_DIR_EFI)/boot/NOTO.BIN
	cp $(SYSTEM_PKG_DIR)/BRWMAN.CFG $(ISO_DIR_EFI)/boot/BRWMAN.CFG
	@efiboot_bytes=$$(( $$(stat -c%s "$(UEFI_LOADER)") + $$(stat -c%s "$(CAPYOS_ELF64)") + $$(stat -c%s "$(MANIFEST64)") + $$(stat -c%s "$(BOOT_CONFIG_BIN)") + $$(stat -c%s "$(SYSTEM_PKG_DIR)/CAPYBRW.ELF") + $$(stat -c%s "$(SYSTEM_PKG_DIR)/NOTO.BIN") + $$(stat -c%s "$(SYSTEM_PKG_DIR)/BRWMAN.CFG") )); \
	efiboot_mb=$$(( (efiboot_bytes / (1024 * 1024)) + 48 )); \
	efiboot_mb=$$(( ((efiboot_mb + 15) / 16) * 16 )); \
	if [ "$$efiboot_mb" -lt 64 ]; then efiboot_mb=64; fi; \
	echo "[iso] efiboot dynamic size: $${efiboot_mb}M (payload=$${efiboot_bytes}B)"; \
	$(MK_EFIBOOT_HOST) --out $(EFI_BOOT)/efiboot.img --size "$${efiboot_mb}M" --spc 4 --label EFIBOOT --bootx64 $(UEFI_LOADER) --kernel $(CAPYOS_ELF64) --manifest $(MANIFEST64) --bootcfg $(BOOT_CONFIG_BIN) --extra "CAPYBRW.ELF=$(SYSTEM_PKG_DIR)/CAPYBRW.ELF" --extra "NOTO.BIN=$(SYSTEM_PKG_DIR)/NOTO.BIN" --extra "BRWMAN.CFG=$(SYSTEM_PKG_DIR)/BRWMAN.CFG"
	@set -e; ISO_OUT="$(ISO_IMG_EFI)"; LAST_BUILT="$(ISO_LAST_BUILT_FILE)"; mkdir -p "$$(dirname "$$ISO_OUT")" "$$(dirname "$$LAST_BUILT")"; if [ -e "$$ISO_OUT" ] && ! rm -f "$$ISO_OUT" 2>/dev/null; then ISO_OUT_ALT="$$ISO_OUT.$$(date +%s).iso"; echo "[warn] Nao foi possivel sobrescrever $$ISO_OUT (provavel lock/perm). Gerando $$ISO_OUT_ALT"; ISO_OUT="$$ISO_OUT_ALT"; fi; xorriso -as mkisofs -R -f -e EFI/BOOT/efiboot.img -no-emul-boot -o "$$ISO_OUT" $(ISO_DIR_EFI); test -s "$$ISO_OUT"; printf '%s\n' "$$ISO_OUT" > "$$LAST_BUILT.tmp"; mv "$$LAST_BUILT.tmp" "$$LAST_BUILT"; echo "[ok] ISO UEFI gerada em $$ISO_OUT"; echo "[ok] Ultima ISO registrada em $$LAST_BUILT"

# Manifest 64-bit (para BOOT partition GPT) - LBA relativo default = 1 (logo apÃƒÆ’Ã‚Â³s o manifest)
$(MANIFEST64): $(CAPYOS_ELF64) | $(BUILD)
	@mkdir -p $(BUILD)/tools
	$(HOST_CC) $(HOST_TOOL_CFLAGS) -o $(GEN_MANIFEST_HOST) tools/host/src/gen_manifest.c
	$(GEN_MANIFEST_HOST) --kernel $(CAPYOS_ELF64) --out $(MANIFEST64) --kernel-lba 1

.PHONY: manifest64
manifest64: $(MANIFEST64)

.PHONY: release-checksums
release-checksums:
	@ISO_OUT="$$(cat $(BUILD)/CapyOS-Installer-UEFI.last-built.txt)"; \
	if [ ! -f "$$ISO_OUT" ]; then echo "[err] ISO nao encontrada: $$ISO_OUT"; exit 1; fi; \
	sha256sum "$(CAPYOS_ELF64)" "$(UEFI_LOADER)" "$(MANIFEST64)" "$(BOOT_CONFIG_BIN)" "$$ISO_OUT" > "$(RELEASE_SHA256)"; \
	echo "[ok] Checksums de release gravados em $(RELEASE_SHA256)"

.PHONY: verify-release-checksums
verify-release-checksums: release-checksums
	sha256sum -c "$(RELEASE_SHA256)"

.PHONY: sign-release-checksums
sign-release-checksums: release-checksums
	@if [ -z "$(RELEASE_PRIVATE_KEY)" ]; then echo "[err] informe RELEASE_PRIVATE_KEY=/caminho/offline/ed25519.pem"; exit 2; fi
	@if [ -n "$(RELEASE_PUBLIC_KEY)" ]; then \
		python3 tools/scripts/sign_release.py --input "$(RELEASE_SHA256)" --private-key "$(RELEASE_PRIVATE_KEY)" --signature "$(RELEASE_SIGNATURE)" --public-key-out "$(RELEASE_PUBLIC_KEY)" --force; \
	else \
		python3 tools/scripts/sign_release.py --input "$(RELEASE_SHA256)" --private-key "$(RELEASE_PRIVATE_KEY)" --signature "$(RELEASE_SIGNATURE)" --force; \
	fi

.PHONY: verify-release-signature
verify-release-signature:
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -n "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then \
		python3 tools/scripts/verify_release_signature.py --input "$(RELEASE_SHA256)" --signature "$(RELEASE_SIGNATURE)" --public-key "$(RELEASE_PUBLIC_KEY)" --expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)"; \
	else \
		python3 tools/scripts/verify_release_signature.py --input "$(RELEASE_SHA256)" --signature "$(RELEASE_SIGNATURE)" --public-key "$(RELEASE_PUBLIC_KEY)"; \
	fi

.PHONY: verify-release-signature-selftest
verify-release-signature-selftest:
	python3 tools/scripts/verify_release_signature.py --self-test $(RELEASE_VERIFY_SELFTEST_ARGS)

.PHONY: smoke-marker-policy-selftest
smoke-marker-policy-selftest:
	python3 tools/scripts/smoke_marker_policy.py
	python3 tools/scripts/smoke_x64_vmware.py --self-test
	python3 tools/scripts/release_ci_smoke_evidence.py --self-test

.PHONY: hyperv-baseline-evidence-selftest
hyperv-baseline-evidence-selftest:
	python3 tools/scripts/test_hyperv_baseline_evidence_summary.py
	python3 tools/scripts/test_hyperv_baseline_evidence_schema.py
	python3 tools/scripts/test_hyperv_baseline_evidence_ci_actions.py
	python3 tools/scripts/test_hyperv_baseline_evidence_core.py
	python3 tools/scripts/test_hyperv_quiet_input_policy.py
	python3 tools/scripts/test_hyperv_persistent_boot_policy.py
	python3 tools/scripts/test_hyperv_compat_storage_stack.py
	python3 tools/scripts/test_hyperv_hybrid_firmware_runtime_policy.py
	python3 tools/scripts/check_hyperv_baseline_evidence.py --self-test

.PHONY: uefi-kernel-load-contract-selftest
uefi-kernel-load-contract-selftest:
	python3 tools/scripts/test_uefi_kernel_load_contract.py

.PHONY: hyperv-baseline-evidence
hyperv-baseline-evidence:
	@if [ -z "$(HYPERV_BASELINE_LOG)" ] && [ -z "$(HYPERV_BASELINE_BUNDLE_DIR)" ]; then echo "[err] informe HYPERV_BASELINE_LOG=/caminho/hyperv-baseline.log ou HYPERV_BASELINE_BUNDLE_DIR=/caminho/evidencias"; exit 2; fi
	@REQ_ARGS=""; \
	if [ -n "$(HYPERV_BASELINE_LOG)" ]; then REQ_ARGS="$$REQ_ARGS --log $(HYPERV_BASELINE_LOG)"; fi; \
	if [ -n "$(HYPERV_BASELINE_BUNDLE_DIR)" ]; then REQ_ARGS="$$REQ_ARGS --bundle-dir $(HYPERV_BASELINE_BUNDLE_DIR)"; fi; \
	if [ "$(HYPERV_BASELINE_REQUIRE_INSPECT_DISK)" = "1" ]; then REQ_ARGS="$$REQ_ARGS --require-inspect-disk"; fi; \
	for log in $(HYPERV_BASELINE_EXTRA_LOGS); do REQ_ARGS="$$REQ_ARGS --extra-log $$log"; done; \
	if [ -n "$(HYPERV_BASELINE_MIN_VMBUS_STAGE)" ]; then REQ_ARGS="$$REQ_ARGS --min-vmbus-stage $(HYPERV_BASELINE_MIN_VMBUS_STAGE)"; fi; \
	if [ -n "$(HYPERV_BASELINE_MIN_RUNTIME_STAGE)" ]; then REQ_ARGS="$$REQ_ARGS --min-runtime-stage $(HYPERV_BASELINE_MIN_RUNTIME_STAGE)"; fi; \
	if [ -n "$(HYPERV_BASELINE_PROFILE)" ]; then REQ_ARGS="$$REQ_ARGS --profile $(HYPERV_BASELINE_PROFILE)"; fi; \
	if [ "$(HYPERV_BASELINE_STRICT_COMMANDS)" = "1" ]; then REQ_ARGS="$$REQ_ARGS --strict-commands"; fi; \
	if [ "$(HYPERV_BASELINE_REQUIRE_HOST_PREFLIGHT)" = "1" ]; then REQ_ARGS="$$REQ_ARGS --require-host-preflight"; fi; \
	if [ "$(HYPERV_BASELINE_REQUIRE_HOST_SERIAL_CONSOLE)" = "1" ]; then REQ_ARGS="$$REQ_ARGS --require-host-serial-console"; fi; \
	if [ "$(HYPERV_BASELINE_REQUIRE_HOST_NETWORK_ADAPTER)" = "1" ]; then REQ_ARGS="$$REQ_ARGS --require-host-network-adapter"; fi; \
	if [ "$(HYPERV_BASELINE_REQUIRE_HOST_STORAGE_DISK)" = "1" ]; then REQ_ARGS="$$REQ_ARGS --require-host-storage-disk"; fi; \
	if [ -n "$(HYPERV_BASELINE_HOST_PREFLIGHT_PROFILE)" ]; then REQ_ARGS="$$REQ_ARGS --host-preflight-profile $(HYPERV_BASELINE_HOST_PREFLIGHT_PROFILE)"; fi; \
	if [ -n "$(HYPERV_BASELINE_VALIDATION_PROFILE)" ]; then REQ_ARGS="$$REQ_ARGS --validation-profile $(HYPERV_BASELINE_VALIDATION_PROFILE)"; fi; \
	for group in $(HYPERV_BASELINE_REQUIRE_BUNDLE_FILES); do REQ_ARGS="$$REQ_ARGS --require-bundle-file $$group"; done; \
	if [ -n "$(HYPERV_BASELINE_EXPECT_NEXT)" ]; then REQ_ARGS="$$REQ_ARGS --expect-next-slice $(HYPERV_BASELINE_EXPECT_NEXT)"; fi; \
	if [ -n "$(HYPERV_BASELINE_EXPECT_FOCUS)" ]; then REQ_ARGS="$$REQ_ARGS --expect-focus $(HYPERV_BASELINE_EXPECT_FOCUS)"; fi; \
	if [ -n "$(HYPERV_BASELINE_SUMMARY)" ]; then \
		python3 tools/scripts/check_hyperv_baseline_evidence.py --summary "$(HYPERV_BASELINE_SUMMARY)" $$REQ_ARGS; \
	else \
		python3 tools/scripts/check_hyperv_baseline_evidence.py $$REQ_ARGS; \
	fi

.PHONY: release-public-key-fingerprint
release-public-key-fingerprint:
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	python3 tools/scripts/release_public_key_fingerprint.py --public-key "$(RELEASE_PUBLIC_KEY)" $(RELEASE_PUBLIC_KEY_FINGERPRINT_ARGS)

.PHONY: release-public-key-manifest
release-public-key-manifest:
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	python3 tools/scripts/release_public_key_manifest.py \
		--public-key "$(RELEASE_PUBLIC_KEY)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		--output "$(RELEASE_PUBLIC_KEY_MANIFEST)" \
		$(RELEASE_PUBLIC_KEY_MANIFEST_ARGS)

.PHONY: release-public-materials-check
release-public-materials-check:
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	python3 tools/scripts/release_public_materials_check.py \
		--checksums "$(RELEASE_SHA256)" \
		--signature "$(RELEASE_SIGNATURE)" \
		--public-key "$(RELEASE_PUBLIC_KEY)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		--public-key-manifest "$(RELEASE_PUBLIC_KEY_MANIFEST)" \
		$(RELEASE_PUBLIC_MATERIALS_CHECK_ARGS)

.PHONY: release-publication-manifest
release-publication-manifest:
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	python3 tools/scripts/release_publication_manifest.py \
		--checksums "$(RELEASE_SHA256)" \
		--signature "$(RELEASE_SIGNATURE)" \
		--public-key "$(RELEASE_PUBLIC_KEY)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		--public-key-manifest "$(RELEASE_PUBLIC_KEY_MANIFEST)" \
		--output "$(RELEASE_PUBLICATION_MANIFEST)" \
		$(RELEASE_PUBLICATION_MANIFEST_ARGS)

.PHONY: verify-release-publication-manifest
verify-release-publication-manifest:
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	python3 tools/scripts/verify_release_publication_manifest.py \
		--manifest "$(RELEASE_PUBLICATION_MANIFEST)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		$(RELEASE_PUBLICATION_VERIFY_ARGS)

.PHONY: release-ci-publication-contract
release-ci-publication-contract:
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_publication_contract.py \
		--checksums "$(RELEASE_SHA256)" \
		--signature "$(RELEASE_SIGNATURE)" \
		--public-key "$(RELEASE_PUBLIC_KEY)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		--public-key-manifest "$(RELEASE_PUBLIC_KEY_MANIFEST)" \
		--publication-manifest "$(RELEASE_PUBLICATION_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		$(RELEASE_CI_PUBLICATION_CONTRACT_ARGS)

.PHONY: release-publication-gate
release-publication-gate:
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	python3 tools/scripts/release_publication_gate.py \
		--checksums "$(RELEASE_SHA256)" \
		--signature "$(RELEASE_SIGNATURE)" \
		--public-key "$(RELEASE_PUBLIC_KEY)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		--public-key-manifest "$(RELEASE_PUBLIC_KEY_MANIFEST)" \
		--publication-manifest "$(RELEASE_PUBLICATION_MANIFEST)" \
		$(RELEASE_PUBLICATION_GATE_ARGS)

.PHONY: release-official-handoff-manifest
release-official-handoff-manifest:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_official_handoff_manifest.py \
		--release-tag "$(RELEASE_TAG)" \
		--checksums "$(RELEASE_SHA256)" \
		--signature "$(RELEASE_SIGNATURE)" \
		--public-key "$(RELEASE_PUBLIC_KEY)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		--public-key-manifest "$(RELEASE_PUBLIC_KEY_MANIFEST)" \
		--publication-manifest "$(RELEASE_PUBLICATION_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		--output "$(RELEASE_OFFICIAL_HANDOFF_MANIFEST)" \
		$(RELEASE_OFFICIAL_HANDOFF_ARGS)

.PHONY: verify-release-official-handoff-manifest
verify-release-official-handoff-manifest:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_official_handoff_manifest.py \
		--verify \
		--release-tag "$(RELEASE_TAG)" \
		--checksums "$(RELEASE_SHA256)" \
		--signature "$(RELEASE_SIGNATURE)" \
		--public-key "$(RELEASE_PUBLIC_KEY)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		--public-key-manifest "$(RELEASE_PUBLIC_KEY_MANIFEST)" \
		--publication-manifest "$(RELEASE_PUBLICATION_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		--output "$(RELEASE_OFFICIAL_HANDOFF_MANIFEST)" \
		$(RELEASE_OFFICIAL_HANDOFF_VERIFY_ARGS)

.PHONY: release-ci-smoke-readiness
release-ci-smoke-readiness:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_smoke_readiness.py \
		--release-tag "$(RELEASE_TAG)" \
		--handoff-manifest "$(RELEASE_OFFICIAL_HANDOFF_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		$(RELEASE_CI_SMOKE_READINESS_ARGS)

.PHONY: release-ci-smoke-evidence
release-ci-smoke-evidence:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_smoke_evidence.py \
		--release-tag "$(RELEASE_TAG)" \
		--handoff-manifest "$(RELEASE_OFFICIAL_HANDOFF_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		--output "$(RELEASE_SMOKE_EVIDENCE_MANIFEST)" \
		$(RELEASE_CI_SMOKE_EVIDENCE_ARGS)

.PHONY: verify-release-ci-smoke-evidence
verify-release-ci-smoke-evidence:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_smoke_evidence.py \
		--verify \
		--release-tag "$(RELEASE_TAG)" \
		--handoff-manifest "$(RELEASE_OFFICIAL_HANDOFF_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		--output "$(RELEASE_SMOKE_EVIDENCE_MANIFEST)" \
		$(RELEASE_CI_SMOKE_EVIDENCE_VERIFY_ARGS)

.PHONY: release-ci-smoke-acceptance
release-ci-smoke-acceptance:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_smoke_acceptance.py \
		--release-tag "$(RELEASE_TAG)" \
		--handoff-manifest "$(RELEASE_OFFICIAL_HANDOFF_MANIFEST)" \
		--smoke-evidence-manifest "$(RELEASE_SMOKE_EVIDENCE_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		--output "$(RELEASE_SMOKE_ACCEPTANCE_MANIFEST)" \
		$(RELEASE_CI_SMOKE_ACCEPTANCE_ARGS)

.PHONY: verify-release-ci-smoke-acceptance
verify-release-ci-smoke-acceptance:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_smoke_acceptance.py \
		--verify \
		--release-tag "$(RELEASE_TAG)" \
		--handoff-manifest "$(RELEASE_OFFICIAL_HANDOFF_MANIFEST)" \
		--smoke-evidence-manifest "$(RELEASE_SMOKE_EVIDENCE_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		--output "$(RELEASE_SMOKE_ACCEPTANCE_MANIFEST)" \
		$(RELEASE_CI_SMOKE_ACCEPTANCE_VERIFY_ARGS)

.PHONY: release-ci-smoke-promotion
release-ci-smoke-promotion:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_smoke_promotion.py \
		--release-tag "$(RELEASE_TAG)" \
		--publication-manifest "$(RELEASE_PUBLICATION_MANIFEST)" \
		--handoff-manifest "$(RELEASE_OFFICIAL_HANDOFF_MANIFEST)" \
		--smoke-evidence-manifest "$(RELEASE_SMOKE_EVIDENCE_MANIFEST)" \
		--smoke-acceptance-manifest "$(RELEASE_SMOKE_ACCEPTANCE_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		--output "$(RELEASE_SMOKE_PROMOTION_MANIFEST)" \
		$(RELEASE_CI_SMOKE_PROMOTION_ARGS)

.PHONY: verify-release-ci-smoke-promotion
verify-release-ci-smoke-promotion:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_smoke_promotion.py \
		--verify \
		--release-tag "$(RELEASE_TAG)" \
		--publication-manifest "$(RELEASE_PUBLICATION_MANIFEST)" \
		--handoff-manifest "$(RELEASE_OFFICIAL_HANDOFF_MANIFEST)" \
		--smoke-evidence-manifest "$(RELEASE_SMOKE_EVIDENCE_MANIFEST)" \
		--smoke-acceptance-manifest "$(RELEASE_SMOKE_ACCEPTANCE_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		--output "$(RELEASE_SMOKE_PROMOTION_MANIFEST)" \
		$(RELEASE_CI_SMOKE_PROMOTION_VERIFY_ARGS)

.PHONY: release-ci-official-provisioning-contract
release-ci-official-provisioning-contract:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=0.8.0-alpha.N+YYYYMMDD ou v0.8.0-alpha.N+YYYYMMDD"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_official_provisioning_contract.py \
		--release-tag "$(RELEASE_TAG)" \
		--public-key "$(RELEASE_PUBLIC_KEY)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		--public-key-manifest "$(RELEASE_PUBLIC_KEY_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		$(RELEASE_CI_OFFICIAL_PROVISIONING_ARGS)

.PHONY: release-ci-tag-gate
release-ci-tag-gate:
	@if [ -z "$(RELEASE_TAG)" ]; then echo "[err] informe RELEASE_TAG=<versao+data> ou v<versao+data>"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY=/caminho/publico/ed25519.pub.pem"; exit 2; fi
	@if [ -z "$(RELEASE_PUBLIC_KEY_SHA256)" ]; then echo "[err] informe RELEASE_PUBLIC_KEY_SHA256=<fingerprint esperado>"; exit 2; fi
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=..."; exit 2; fi
	python3 tools/scripts/release_ci_tag_gate.py \
		--release-tag "$(RELEASE_TAG)" \
		--checksums "$(RELEASE_SHA256)" \
		--signature "$(RELEASE_SIGNATURE)" \
		--public-key "$(RELEASE_PUBLIC_KEY)" \
		--expected-public-key-sha256 "$(RELEASE_PUBLIC_KEY_SHA256)" \
		--public-key-manifest "$(RELEASE_PUBLIC_KEY_MANIFEST)" \
		--publication-manifest "$(RELEASE_PUBLICATION_MANIFEST)" \
		--smoke-vmware-args "$(SMOKE_X64_VMWARE_ARGS)" \
		$(RELEASE_CI_TAG_GATE_ARGS)

.PHONY: release-ci-preflight
release-ci-preflight:
	RELEASE_PUBLIC_KEY="$(RELEASE_PUBLIC_KEY)" \
	RELEASE_PUBLIC_KEY_SHA256="$(RELEASE_PUBLIC_KEY_SHA256)" \
	RELEASE_PUBLIC_KEY_MANIFEST="$(RELEASE_PUBLIC_KEY_MANIFEST)" \
	SMOKE_X64_VMWARE_ARGS="$(SMOKE_X64_VMWARE_ARGS)" \
	python3 tools/scripts/release_ci_preflight.py $(RELEASE_CI_PREFLIGHT_ARGS)

# GPT disk image helper (ESP FAT32 + BOOT raw + DATA). NÃƒÆ’Ã‚Â£o requer sudo.
DISK_GPT_IMG ?= build/disk-gpt.img
DISK_GPT_SIZE ?= 2G

.PHONY: disk-gpt
disk-gpt: $(UEFI_LOADER) $(CAPYOS_ELF64) $(MANIFEST64)
	python3 tools/scripts/provision_gpt.py --img $(DISK_GPT_IMG) --size $(DISK_GPT_SIZE) --bootx64 $(UEFI_LOADER) --kernel $(CAPYOS_ELF64) --manifest $(MANIFEST64) --allow-existing --confirm

# Provision an existing Hyper-V fixed VHD (or raw .img) with GPT/ESP/BOOT using the current build artifacts.
# Usage (inside WSL): make provision-vhd IMG=/mnt/c/ProgramData/Microsoft/Windows/Virtual\\ Hard\\ Disks/CapyOSGenII.vhd
.PHONY: provision-vhd
provision-vhd: $(UEFI_LOADER) $(CAPYOS_ELF64)
	@if [ -z "$(IMG)" ]; then echo "Usage: make provision-vhd IMG=/mnt/c/ProgramData/Microsoft/Windows/Virtual\\ Hard\\ Disks/CapyOSGenII.vhd"; exit 2; fi
	python3 tools/scripts/provision_gpt.py --img "$(IMG)" --bootx64 $(UEFI_LOADER) --kernel $(CAPYOS_ELF64) --auto-manifest --allow-existing --confirm

LEGACY_DISABLED_MSG = "[legacy] Caminho BIOS/x86_32 foi removido. Use apenas UEFI/x86_64."

.PHONY: legacy-disabled
legacy-disabled:
	@echo $(LEGACY_DISABLED_MSG)
	@echo "[legacy] Alvos suportados: all64, iso-uefi, disk-gpt, provision-vhd, inspect-disk, smoke-x64-cli, smoke-x64-vmware-mouse-events, smoke-x64-iso, test"
	@exit 2

$(GEN_MANIFEST_HOST): tools/host/src/gen_manifest.c | $(BUILD)
	@mkdir -p $(BUILD)/tools
	$(HOST_CC) $(HOST_TOOL_CFLAGS) -o $@ $<

$(MK_EFIBOOT_HOST): tools/host/src/mk_efiboot_img.c | $(BUILD)
	@mkdir -p $(BUILD)/tools
	$(HOST_CC) $(HOST_TOOL_CFLAGS) -o $@ $<

# Ferramentas host legadas (mantidas para compatibilidade de testes).
GRUB_CFG_GEN := $(BUILD)/tools/gen_grub_cfg
GRUB_CFG_ISO := $(BUILD)/grub.iso.cfg
GRUB_CFG_DISK := $(BUILD)/grub.disk.cfg

ISO_DIR_EFI ?= build/iso-uefi-root
SMOKE_ISO_IMG_EFI := $(BUILD)/ci/CapyOS-Smoke-UEFI.iso
SMOKE_ISO_LAST_BUILT_FILE := $(BUILD)/ci/CapyOS-Smoke-UEFI.last-built.txt
# Reusing a diagnostic kernel must never publish it as the installer, even
# when a legacy smoke target does not supply its own output names.
ifeq ($(ISO_REUSE_X64_VARIANT),1)
ISO_IMG_EFI ?= $(SMOKE_ISO_IMG_EFI)
ISO_LAST_BUILT_FILE ?= $(SMOKE_ISO_LAST_BUILT_FILE)
else
ISO_IMG_EFI ?= build/CapyOS-Installer-UEFI.iso
ISO_LAST_BUILT_FILE ?= $(BUILD)/CapyOS-Installer-UEFI.last-built.txt
endif
RELEASE_SHA256 := $(BUILD)/release-artifacts.sha256
RELEASE_SIGNATURE := $(RELEASE_SHA256).sig
RELEASE_PUBLIC_KEY_MANIFEST := $(BUILD)/release-public-key.manifest
RELEASE_PUBLICATION_MANIFEST := $(BUILD)/release-publication.manifest
RELEASE_OFFICIAL_HANDOFF_MANIFEST := $(BUILD)/release-official-handoff.manifest
RELEASE_SMOKE_EVIDENCE_MANIFEST := $(BUILD)/release-smoke-evidence.manifest
RELEASE_SMOKE_ACCEPTANCE_MANIFEST := $(BUILD)/release-smoke-acceptance.manifest
RELEASE_SMOKE_PROMOTION_MANIFEST := $(BUILD)/release-smoke-promotion.manifest
RELEASE_PRIVATE_KEY ?=
RELEASE_PUBLIC_KEY ?=
RELEASE_PUBLIC_KEY_SHA256 ?=
RELEASE_TAG ?=
RELEASE_PUBLIC_KEY_FINGERPRINT_ARGS ?= --format env
RELEASE_PUBLIC_KEY_MANIFEST_ARGS ?= --force
RELEASE_PUBLIC_MATERIALS_CHECK_ARGS ?=
RELEASE_PUBLICATION_MANIFEST_ARGS ?= --force
RELEASE_PUBLICATION_VERIFY_ARGS ?=
RELEASE_PUBLICATION_GATE_ARGS ?=
RELEASE_CI_PUBLICATION_CONTRACT_ARGS ?=
RELEASE_CI_TAG_GATE_ARGS ?=
RELEASE_CI_OFFICIAL_PROVISIONING_ARGS ?=
RELEASE_OFFICIAL_HANDOFF_ARGS ?= --force
RELEASE_OFFICIAL_HANDOFF_VERIFY_ARGS ?=
RELEASE_CI_SMOKE_READINESS_ARGS ?=
RELEASE_CI_SMOKE_EVIDENCE_ARGS ?= --force
RELEASE_CI_SMOKE_EVIDENCE_VERIFY_ARGS ?=
RELEASE_CI_SMOKE_ACCEPTANCE_ARGS ?= --force
RELEASE_CI_SMOKE_ACCEPTANCE_VERIFY_ARGS ?=
RELEASE_CI_SMOKE_PROMOTION_ARGS ?= --force
RELEASE_CI_SMOKE_PROMOTION_VERIFY_ARGS ?=
RELEASE_VERIFY_SELFTEST_ARGS ?=
RELEASE_CI_PREFLIGHT_ARGS ?=
EFI_BOOT := $(ISO_DIR_EFI)/EFI/BOOT
BOOTX64 := $(EFI_BOOT)/BOOTX64.EFI
EFI_STUB := $(BUILD)/boot/uefi_loader.efi

run run-disk run-installer-iso iso disk-img disk-bootable run-disk-boot install-grub-device \
all32 iso-bios iso-bios-legacy bios legacy mbr: legacy-disabled
# --- Host-side unit tests (gcc) ---
HOST_CFLAGS ?= -std=c99 -Wall -Wextra -Iinclude -Isrc -Iuserland/include -Itools/host/include -Ithird_party/tinf -Ithird_party/bearssl/inc -Ithird_party/bearssl/src -DUNIT_TEST
# Etapa 7 / Slice 7.5: the multi-fetch runtime browser_fetch.{c,h} is CapyOS-side
# (net/http + capylibc-net only) and does NOT depend on the CapyBrowser sibling,
# but lives under userland/bin/capybrowse, so its directory must ALWAYS be on the
# host include path (the sibling-gated adds below would otherwise only set it when
# the sibling is present, breaking CapyOS-only clones). capy_url_parse stays the
# capylibc-net one in host builds (the sibling rename is never in HOST_CFLAGS).
HOST_CFLAGS += -Iuserland/bin/capybrowse
ifneq ($(strip $(CAPYUI_WIDGET_DIR)),)
HOST_CFLAGS += -DCAPYOS_HAVE_CAPYUI_WIDGET -I$(CAPYUI_WIDGET_DIR)
endif
# Etapa 6 / Slice 6.4: host tests of the CapyBrowse Text adapter see the
# published capy-browser-core text headers (struct capy_text_doc) only when the
# CapyBrowser sibling is present. $(CAPYBROWSER_TEXT_CFLAGS) carries
# -DCAPYOS_HAVE_CAPYBROWSER_TEXT + the sibling include paths (defined above).
ifneq ($(strip $(CAPYBROWSER_TEXT_AVAILABLE)),)
HOST_CFLAGS += $(CAPYBROWSER_TEXT_CFLAGS) -Iuserland/bin/capybrowse
endif
# Etapa 7 / Slice 7.1: host tests of the CapyOS display-list render backend see
# the sibling display_list.h (+ its dom/css/layout includes) only when the
# CapyBrowser graphical core is present.
ifneq ($(strip $(CAPYBROWSER_CORE_AVAILABLE)),)
HOST_CFLAGS += $(CAPYBROWSER_CORE_CFLAGS) -Iuserland/bin/capybrowse
endif
TEST_BIN    := $(BUILD)/tests/unit_tests
# --- Host test sources, organized by domain to mirror the
#     tests/<domain>/ folder layout introduced on 2026-05-15.
TEST_SRCS   := \
               tests/test_runner.c \
               tests/audio/test_audio_mixer.c src/audio/audio_mixer.c \
               \
               tests/stubs/stub_kmem.c \
               tests/stubs/stub_context_switch.c \
               tests/stubs/stub_vga.c \
               tests/stubs/stub_usb_core.c \
               tests/stubs/stub_vmm.c \
               tests/stubs/stub_syscall_deps.c \
               tests/stubs/stub_arch_sched_hooks.c \
               \
               tests/auth/test_auth_policy.c \
               tests/auth/test_login_runtime.c \
               tests/auth/test_login_runtime_credential_pre_pipeline.c \
               tests/auth/test_login_runtime_credential_input_view.c \
               tests/auth/test_login_runtime_credential_input_view_panel.c \
               tests/auth/test_login_runtime_credential_audit_view.c \
               tests/auth/test_login_runtime_credential_ui_session.c \
               tests/auth/test_login_runtime_credential_screen.c \
               tests/auth/test_login_runtime_credential_screen_view_model.c \
               tests/auth/test_login_runtime_credential_action_event.c \
               tests/auth/test_login_runtime_credential_route_controller.c \
               tests/auth/test_login_runtime_credential_presenter_binding.c \
               tests/auth/test_login_runtime_credential_mount_commit.c \
               tests/auth/test_login_runtime_credential_handoff_dispatch.c \
               tests/auth/test_login_runtime_credential_queue_activation.c \
               tests/auth/test_login_runtime_credential_frame_surface.c \
               tests/auth/test_login_runtime_credential_compositor_damage.c \
               tests/auth/test_login_runtime_credential_present_plan.c \
               tests/auth/test_login_runtime_credential_schedule_vsync.c \
               tests/auth/test_login_runtime_credential_scanout_display.c \
               tests/auth/test_login_runtime_credential_output_blit.c \
               tests/auth/test_login_runtime_credential_framebuffer_flush.c \
               tests/auth/test_login_runtime_credential_barrier_fence.c \
               tests/auth/test_login_runtime_credential_timeline_sync.c \
               tests/auth/test_login_runtime_credential_deadline_completion.c \
               tests/auth/test_login_runtime_credential_ack_retire.c \
               tests/auth/test_login_runtime_credential_cleanup_seal.c \
               tests/auth/test_login_runtime_credential_audit_record.c \
               tests/auth/test_login_runtime_credential_receipt_ledger.c \
               tests/auth/test_login_runtime_credential_journal_archive.c \
               tests/auth/test_login_runtime_credential_retention_expiry.c \
               tests/auth/test_login_runtime_credential_expiry_plan.c \
               tests/auth/test_login_runtime_credential_purge.c \
               tests/auth/test_login_runtime_credential_tombstone.c \
               tests/auth/test_login_runtime_credential_compaction_reclaim.c \
               tests/auth/test_login_runtime_credential_release_gui.c \
               tests/auth/test_login_runtime_credential_window_surface.c \
               tests/auth/test_login_runtime_credential_window_compositor_damage.c \
               tests/auth/test_login_runtime_credential_window_present.c \
               tests/auth/test_login_runtime_credential_window_schedule.c \
               tests/auth/test_login_runtime_credential_window_vsync.c \
               tests/auth/test_login_runtime_credential_window_scanout.c \
               tests/auth/test_login_runtime_credential_window_display.c \
               tests/auth/test_login_runtime_credential_window_output.c \
               tests/auth/test_login_runtime_credential_window_blit.c \
               tests/auth/test_login_runtime_credential_window_commit.c \
               tests/auth/test_login_runtime_credential_window_flip.c \
               tests/auth/test_login_runtime_credential_window_vblank.c \
               tests/auth/test_login_runtime_credential_window_event.c \
               tests/auth/test_login_runtime_credential_window_input.c \
               tests/auth/test_login_runtime_credential_pipeline_safety_report.c \
               tests/auth/test_loginwindow_auth_submit.c \
               tests/auth/test_loginwindow_recovery_decision.c \
               tests/auth/test_loginwindow_session_handoff.c \
               tests/auth/test_audit_events.c \
               tests/auth/test_user_home.c \
               tests/auth/test_user_password_hash.c src/auth/user_password_hash.c \
               tests/auth/test_user_task_init.c src/kernel/user_task_init.c \
               tests/auth/test_user_init.c src/kernel/user_init.c \
               tests/auth/test_privilege.c src/auth/privilege.c \
               src/auth/login_runtime.c src/auth/login_runtime/contract_policy.c src/auth/login_runtime/credential_buffer.c src/auth/login_runtime/credential_input.c src/auth/login_runtime/credential_interaction.c src/auth/login_runtime/credential_view_model.c src/auth/login_runtime/session_pipeline.c src/auth/login_runtime/render_action_ui_event.c src/auth/login_runtime/route_controller.c src/auth/login_runtime/presenter_binding.c src/auth/login_runtime/mount_commit.c src/auth/login_runtime/handoff_dispatch.c src/auth/login_runtime/queue_activation.c src/auth/login_runtime/frame_surface.c src/auth/login_runtime/compositor_damage.c src/auth/login_runtime/present_plan.c src/auth/login_runtime/schedule_plan.c src/auth/login_runtime/vsync_plan.c src/auth/login_runtime/scanout_plan.c src/auth/login_runtime/display_plan.c src/auth/login_runtime/output_plan.c src/auth/login_runtime/blit_plan.c src/auth/login_runtime/framebuffer_plan.c src/auth/login_runtime/flush_plan.c src/auth/login_runtime/barrier_plan.c src/auth/login_runtime/fence_plan.c src/auth/login_runtime/timeline_plan.c src/auth/login_runtime/sync_plan.c src/auth/login_runtime/deadline_plan.c src/auth/login_runtime/completion_plan.c src/auth/login_runtime/ack_plan.c src/auth/login_runtime/retire_plan.c src/auth/login_runtime/cleanup_plan.c src/auth/login_runtime/seal_plan.c src/auth/login_runtime/audit_plan.c src/auth/login_runtime/record_plan.c src/auth/login_runtime/receipt_plan.c src/auth/login_runtime/ledger_plan.c src/auth/login_runtime/journal_plan.c src/auth/login_runtime/archive_plan.c src/auth/login_runtime/retention_plan.c src/auth/login_runtime/expiry_plan.c src/auth/login_runtime/purge_plan.c src/auth/login_runtime/tombstone_plan.c src/auth/login_runtime/compaction_plan.c src/auth/login_runtime/reclaim_plan.c src/auth/login_runtime/release_plan.c src/auth/login_runtime/gui_plan.c src/auth/login_runtime/window_plan.c src/auth/login_runtime/window_surface_plan.c src/auth/login_runtime/window_compositor_plan.c src/auth/login_runtime/window_damage_plan.c src/auth/login_runtime/window_present_plan.c src/auth/login_runtime/window_schedule_plan.c src/auth/login_runtime/window_vsync_plan.c src/auth/login_runtime/window_scanout_plan.c src/auth/login_runtime/window_display_plan.c src/auth/login_runtime/window_output_plan.c src/auth/login_runtime/window_blit_plan.c src/auth/login_runtime/window_commit_plan.c src/auth/login_runtime/window_flip_plan.c src/auth/login_runtime/window_vblank_plan.c src/auth/login_runtime/window_event_plan.c src/auth/login_runtime/window_input_plan.c src/auth/login_runtime/pipeline_safety.c src/auth/login_runtime/view_model.c src/auth/loginwindow_auth_submit.c src/auth/loginwindow_recovery_decision.c src/auth/loginwindow_session_handoff.c src/auth/user_home.c src/auth/auth_policy.c \
               \
               tests/security/test_csprng.c \
               tests/security/test_crypt_vectors.c tests/security/test_crypt_vectors_aead.c tests/security/test_crypt_vectors_kdf.c \
               tests/security/test_volume_header.c src/security/volume_header.c \
               tests/security/test_volume_provider.c tests/security/test_volume_provider_rekey.c tests/security/test_volume_provider_execute.c tests/security/test_volume_provider_rekey_execute.c tests/security/test_volume_provider_rekey_copy.c tests/security/test_volume_provider_rekey_commit.c tests/security/test_volume_provider_rekey_recovery.c tests/security/test_volume_provider_rekey_orchestrator.c src/security/volume_provider.c src/security/volume_provider_rekey.c src/security/volume_provider_rekey_execute.c src/security/volume_provider_rekey_copy.c src/security/volume_provider_rekey_commit.c src/security/volume_provider_rekey_recovery.c src/security/volume_provider_rekey_orchestrator.c \
               tests/security/test_tls_hostname.c src/security/tls_hostname.c \
               tests/security/test_tls_trust_anchors.c src/security/tls_trust_anchors.c \
               tests/security/test_tls_trust_userland_sync.c \
               tests/security/test_tls_client_engine.c $(BEARSSL_SRCS) tests/stubs/stub_bearssl_seeder.c \
               tests/security/test_tls_handshake_drive.c userland/lib/capylibc-tls/capy_tls_handshake.c \
               tests/security/test_tls_cert_validation.c \
               src/security/csprng.c src/security/crypt.c src/security/crypt_kdf.c src/security/crypt_aes_xts.c src/security/crypt_hkdf.c src/security/ed25519.c src/security/ed25519_group.c src/security/ed25519_encode.c src/security/ed25519_scalar.c src/security/fe25519.c src/security/sha256.c src/security/sha512.c src/security/blake2b.c src/security/argon2.c src/security/chacha20_poly1305.c src/security/x25519.c \
               \
               tests/boot/test_boot_manifest.c tests/boot/test_boot_writer.c \
               tests/boot/test_installer_disk_policy.c src/boot/installer_disk_policy.c \
               tests/boot/test_installer_input_policy.c src/boot/installer_input_policy.c \
               tests/boot/test_grub_cfg_builder.c tests/boot/test_gen_boot_config.c \
               tests/config/test_first_boot_policy.c src/config/first_boot/policy.c \
               tests/boot/test_efi_block.c src/drivers/storage/efi_block.c \
               tests/boot/test_boot_slot.c src/boot/boot_slot.c \
               src/boot/boot_slot_authorization.c src/boot/boot_slot_lifecycle.c \
               src/boot/boot_slot_operations.c src/boot/boot_slot_status.c \
               tests/boot/test_boot_slot_store.c src/boot/boot_slot_store.c \
               tests/boot/test_boot_slot_block_provider.c src/boot/boot_slot_block_provider.c src/boot/gpt_identity.c \
               tests/drivers/test_storage_boot_provider_policy.c src/arch/x86_64/storage_boot_provider_policy.c \
               src/boot/boot_manifest.c src/boot/boot_writer.c \
               tools/host/src/grub_cfg_builder.c tools/host/src/gen_boot_config.c \
               \
               tests/fs/test_block_wrappers.c \
               tests/fs/test_partition.c src/fs/storage/block_device.c src/fs/storage/chunk_wrapper.c src/fs/storage/offset_wrapper.c src/fs/storage/partition.c \
               tests/fs/test_capyfs_check.c src/fs/capyfs/capyfs_check.c \
               src/fs/capyfs/v3/capyfs_v3_super.c src/fs/capyfs/v3/capyfs_v3_ag_alloc.c \
               src/fs/capyfs/v3/capyfs_v3_btree.c src/fs/capyfs/v3/capyfs_v3_intent_tx.c \
               src/fs/capyfs/v3/capyfs_v3_readahead.c \
               src/fs/fsck/fsck_v3_streaming.c \
               tests/fs/test_capyfs_journal_cause.c src/fs/capyfs/capyfs_journal_integration.c \
               tests/fs/test_journal.c src/fs/journal/journal.c \
               tests/fs/test_fsck_geometry.c src/fs/fsck/fsck_geometry.c \
               tests/fs/test_buffer_cache_pacing.c src/fs/cache/buffer_cache.c \
               \
               tests/gui/test_gui_event.c tests/gui/test_gui_event_helpers.c src/gui/core/event.c \
               tests/gui/test_compositor_events.c src/gui/core/compositor.c src/gui/core/compositor_damage.c src/gui/core/compositor_theme.c src/gui/core/compositor_render.c src/gui/core/compositor_cursor.c \
               src/gui/core/compositor_v2_color.c src/gui/core/compositor_v2_effects.c src/gui/core/compositor_v2_buffers.c src/gui/core/compositor_v2_tiles.c src/gui/core/compositor_v2_wallpaper.c src/gui/core/compositor_v2_anim.c src/gui/core/compositor_assets.c src/gui/core/font_proportional.c \
               tests/gui/test_syscall_gfx_backend.c src/kernel/syscall_gfx_init.c \
               tests/gui/test_compositor_smoke_gate.c src/gui/core/compositor_smoke.c tests/stubs/stub_compositor_smoke_io.c \
               tests/gui/test_widget_damage.c src/gui/widgets/widget.c \
               tests/gui/test_overlay_damage.c src/gui/widgets/context_menu.c src/gui/widgets/inline_prompt.c src/lang/app_language.c \
               tests/gui/test_font_cache.c \
               tests/gui/test_capyui_display_adapter.c src/gui/widgets/capyui_display_adapter.c src/gui/core/font.c \
               src/gui/widgets/context_menu_display_list.c \
               src/gui/widgets/inline_prompt_display_list.c \
               tests/gui/test_terminal_display_list.c tests/gui/test_terminal_ansi_display_list.c tests/gui/test_terminal_ansi_sequence_display_list.c tests/gui/test_terminal_ansi_sequence_more_display_list.c tests/gui/test_terminal_ansi_sequence_extra_display_list.c src/gui/terminal/terminal.c src/gui/widgets/terminal_display_list.c \
               src/gui/widgets/widget_display_list.c \
               tests/gui/test_gui_window_dispatcher.c tests/gui/test_gui_window_dispatcher_lifecycle.c $(WINDOW_SRC_ROOT)/window_dispatcher.c \
               tests/gui/test_desktop_smoke_readiness.c $(DESKTOP_SRC_ROOT)/desktop_smoke_readiness.c \
               \
               tests/net/test_http_encoding.c src/net/services/http_encoding.c \
               tests/net/test_http_url.c src/net/services/http/url_request_builder.c \
                   src/net/services/http/prelude_headers_encoding.c \
               tests/net/test_http_chunked.c src/net/services/http/http_chunked.c \
               tests/net/test_http_cache.c src/net/services/http/http_cache.c \
               tests/net/test_http_cookies.c src/net/services/http/http_cookies.c \
               tests/net/test_http_session.c src/net/services/http/http_session.c \
               tests/net/test_http_fetch_policy.c src/net/services/http/http_fetch_policy.c \
               tests/net/test_http_hsts.c src/net/services/http/http_hsts.c \
               src/net/services/http/http_privacy.c src/net/services/http/http_csp.c \
               tests/net/test_browser_fetch.c userland/bin/capybrowse/browser_fetch.c \
                   userland/bin/capybrowse/browser_fetch_cors.c \
                   userland/bin/capybrowse/page_budget.c \
               tests/net/test_net_dns.c src/net/services/dns.c \
               tests/net/test_net_dhcp_options.c src/net/core/dhcp_options.c \
               tests/net/test_net_dhcp_wire.c src/net/core/stack_services.c src/net/core/ipv6_addr.c \
               tests/drivers/test_e1000_identity.c src/drivers/net/e1000.c \
               tests/net/test_net_icmp.c src/net/protocols/stack_icmp.c \
               tests/net/test_net_arp.c src/net/protocols/stack_arp.c \
               tests/kernel/test_elf_bounds.c \
               tests/net/test_net_probe.c src/drivers/net/net_probe.c src/drivers/net/netvsc.c \
               tests/net/test_dns_cache.c src/net/services/dns_cache.c \
               tests/net/test_syscall_net.c src/kernel/syscall_net.c \
               tests/net/test_syscall_net_init.c src/kernel/syscall_net_init.c \
               tests/kernel/test_syscall_gfx.c src/kernel/syscall_gfx.c \
               src/audio/audio_stream_client.c \
               tests/kernel/test_syscall_native.c src/kernel/syscall_native.c \
               \
               tests/userland/test_capylibc_abi.c \
               tests/userland/test_capylibc_string.c \
               tests/userland/test_capybrowse_view.c \
               tests/userland/test_browser_render.c \
               tests/userland/test_browser_render_pixel.c \
                tests/userland/test_capylibc_net.c \
                tests/userland/test_capylibc_net_url.c \
                tests/userland/test_capylibc_net_http.c \
                tests/userland/test_capylibc_net_chunked.c \
                   userland/lib/capylibc-net/capy_net_endian.c \
                   userland/lib/capylibc-net/capy_net_inet.c \
                   userland/lib/capylibc-net/capy_net_tcp.c \
                   userland/lib/capylibc-net/capy_net_error.c \
                   userland/lib/capylibc-net/capy_net_resolve.c \
                   userland/lib/capylibc-net/capy_net_url.c \
                    userland/lib/capylibc-net/capy_net_tls.c \
                    userland/lib/capylibc-net/capy_net_http.c \
                    userland/lib/capylibc-net/capy_net_http_chunked.c \
                    userland/lib/capylibc-net/capy_net_http_request.c \
                    userland/lib/capylibc-net/capy_net_http_pool.c \
                    userland/lib/capylibc-net/capy_net_http2.c \
                    userland/lib/capylibc-net/capy_net_http2_huffman.c \
                    userland/lib/capylibc-net/capy_net_http2_client.c \
                    userland/lib/capylibc-net/capy_net_http_transport.c \
                    userland/lib/capylibc-net/capy_net_http_client.c \
               tests/userland/test_capylibc_tls.c \
               tests/userland/test_capylibc_tls_trust.c \
               tests/userland/test_capylibc_tls_backend.c \
                   userland/lib/capylibc-tls/capy_tls_config.c \
                   userland/lib/capylibc-tls/capy_tls_context.c \
                   userland/lib/capylibc-tls/capy_tls_trust.c \
                   userland/lib/capylibc-tls/capy_tls_trust_bundle.c \
                   userland/lib/capylibc-tls/capy_tls_backend_plan.c \
                   userland/lib/capylibc-tls/capy_tls_bearssl_state.c \
                   userland/lib/capylibc-tls/capy_tls_bearssl_adapter.c \
                   userland/lib/capylibc-tls/capy_tls_backend.c \
                   userland/lib/capylibc-tls/capy_tls_session_cache.c \
                   userland/lib/capylibc-tls/capy_tls.c \
               \
               tests/drivers/test_keyboard_layouts.c src/drivers/input/keyboard/layouts/br_abnt2.c src/drivers/input/keyboard/layouts/us.c \
               tests/drivers/test_hda_core.c src/drivers/audio/hda_core.c \
               tests/drivers/test_ac97_core.c src/drivers/audio/ac97_core.c \
               tests/drivers/test_hyperv_vmbus_stage.c src/drivers/hyperv/hyperv_stage.c \
               tests/drivers/test_vmbus_ring.c src/drivers/hyperv/vmbus_ring.c \
               tests/drivers/test_vmbus_mouse_protocol.c src/drivers/hyperv/vmbus_mouse_protocol.c \
               tests/drivers/test_hyperv_runtime.c src/net/hyperv/hyperv_runtime.c \
               tests/drivers/test_input_hyperv_gate.c src/arch/x86_64/hyperv_input_gate.c \
               tests/drivers/test_hyperv_runtime_gate.c src/net/hyperv/hyperv_runtime_gate.c \
               tests/drivers/test_hyperv_runtime_policy.c src/net/hyperv/hyperv_runtime_policy.c \
               tests/drivers/test_native_runtime_gate.c src/arch/x86_64/native_runtime_gate.c \
               tests/drivers/test_netvsc_backend.c src/drivers/net/netvsc_backend.c \
               tests/drivers/test_netvsc_runtime.c src/drivers/net/netvsc_runtime.c \
               tests/drivers/test_netvsc_session.c src/drivers/net/netvsc_session.c \
               tests/drivers/test_netvsp.c src/drivers/net/netvsp.c \
               tests/drivers/test_netvsc_control.c \
               tests/drivers/test_netvsc_datapath.c src/drivers/net/netvsc_vmbus.c src/drivers/net/netvsc_vmbus_datapath.c \
               tests/drivers/test_rndis.c src/drivers/net/rndis.c \
               tests/drivers/test_storvsp.c src/drivers/storage/storvsp.c \
               tests/drivers/test_storvsc_session.c src/drivers/storage/storvsc_session.c \
               tests/drivers/test_storvsc_backend.c src/drivers/storage/storvsc_backend.c \
               tests/drivers/test_storvsc_runtime.c src/drivers/storage/storvsc_runtime.c \
               tests/drivers/test_storvsc_scsi.c src/drivers/storage/storvsc_scsi.c \
               tests/drivers/test_storvsc_io.c src/drivers/storage/storvsc_io.c \
               tests/drivers/test_storvsc_block.c src/drivers/storage/storvsc_block.c \
               tests/drivers/test_timebase.c src/arch/x86_64/timebase.c \
               tests/drivers/test_storage_runtime_hyperv_plan.c src/arch/x86_64/storage_runtime_hyperv_plan.c \
               tests/drivers/test_usb_hid_init.c src/drivers/usb/usb_hid.c src/drivers/input/mouse.c \
                   src/drivers/usb/usb_hid_smoke.c tests/stubs/stub_usb_hid_smoke_io.c \
               tests/drivers/test_usb_hid_smoke_gate.c \
               tests/drivers/test_xhci_address_device.c src/drivers/usb/xhci.c \
                   src/drivers/usb/xhci_context.c src/drivers/usb/xhci_event.c src/drivers/usb/xhci_iso_core.c \
                   src/drivers/usb/xhci_port_slot.c src/drivers/usb/xhci_transfer.c \
               tests/drivers/test_xhci_transfers.c \
               tests/drivers/test_xhci_event_pump.c \
               tests/drivers/test_xhci_release_slot.c \
               tests/drivers/test_usb_descriptor_parse.c src/drivers/usb/usb_descriptors.c src/drivers/usb/usb_audio_descriptors.c \
               tests/drivers/test_ahci_commands.c src/drivers/storage/ahci_commands.c \
               tests/drivers/test_ahci_dispatch.c src/drivers/storage/ahci_dispatch.c \
               tests/drivers/test_nvme_commands.c src/drivers/nvme/nvme_commands.c \
               tests/drivers/test_nvme_controller_reset.c src/drivers/nvme/nvme_reset.c \
               tests/drivers/test_ata_status.c src/drivers/storage/ata_status.c \
               tests/drivers/test_block_error.c src/drivers/storage/block_error.c \
               tests/fs/test_block_retry.c \
               tests/drivers/test_ahci_slot_allocator.c src/drivers/storage/ahci_slot_allocator.c \
               tests/drivers/test_storage_smoke_gate.c src/drivers/storage/storage_smoke.c tests/stubs/stub_storage_smoke_io.c \
               \
               tests/kernel/test_klog.c src/kernel/log/klog.c \
               tests/util/test_string_ops.c \
               tests/kernel/test_pmm.c src/memory/pmm.c \
               tests/kernel/test_task.c src/kernel/task.c \
               tests/kernel/test_task_iter.c src/kernel/task_iter.c \
               tests/kernel/test_task_stats.c \
               tests/kernel/test_process_iter.c src/kernel/process.c src/kernel/process_iter.c src/kernel/container.c src/kernel/container_oom.c src/kernel/syscall_vfs_ext.c src/kernel/futex.c src/kernel/shm_ipc.c src/kernel/syscall_poll.c src/memory/vmm_regions.c src/memory/vmm_protect_policy.c \
               tests/kernel/test_process_destroy.c \
               tests/kernel/test_vmm_anon_regions.c \
               tests/kernel/test_context_switch.c tests/kernel/test_context_switch_contract.c src/kernel/scheduler.c \
               tests/kernel/test_task_sleep.c \
               tests/kernel/test_scheduler_smoke_gate.c src/kernel/scheduler_smoke.c tests/stubs/stub_scheduler_smoke_io.c \
               tests/kernel/test_thread_crash_smoke_gate.c src/kernel/thread_crash_smoke.c tests/stubs/stub_thread_crash_smoke_io.c \
               tests/kernel/test_tls_handshake_smoke_gate.c src/kernel/tls_handshake_smoke.c tests/stubs/stub_tls_handshake_smoke_io.c \
               tests/kernel/test_capybrowse_text_smoke_gate.c src/kernel/capybrowse_text_smoke.c tests/stubs/stub_capybrowse_text_smoke_io.c \
               tests/kernel/test_capygfx_smoke_gate.c src/kernel/capygfx_smoke.c tests/stubs/stub_capygfx_smoke_io.c \
               tests/kernel/test_capymultifetch_smoke_gate.c src/kernel/capymultifetch_smoke.c tests/stubs/stub_capymultifetch_smoke_io.c \
               tests/kernel/test_apps_roundtrip_smoke_gate.c src/kernel/apps_roundtrip_smoke.c tests/stubs/stub_apps_roundtrip_smoke_io.c \
               tests/kernel/test_syscall_msr.c \
               tests/kernel/test_fault_classify.c src/arch/x86_64/fault_classify.c \
               tests/kernel/test_pmm_refcount.c src/memory/pmm_refcount.c \
               tests/kernel/test_vmm_cow.c src/memory/vmm_cow.c \
               tests/kernel/test_tss_layout.c src/arch/x86_64/tss.c \
               tests/kernel/test_cpu_local.c src/arch/x86_64/cpu/cpu_local.c \
               tests/kernel/test_enter_user_mode.c src/arch/x86_64/process_user_mode.c \
               tests/kernel/test_pipe.c src/kernel/pipe.c \
               tests/kernel/test_op_budget.c src/util/op_budget.c \
               tests/kernel/test_syscall_pipe_priority.c src/kernel/syscall.c \
               tests/kernel/test_stdin_buf.c src/kernel/stdin_buf.c \
               tests/kernel/test_process_current_dynamic.c \
               src/util/kstring.c \
               \
               tests/kernel/linux_compat/test_linux_clock.c src/kernel/linux_compat/linux_clock.c \
               tests/kernel/linux_compat/test_linux_syscall.c src/kernel/linux_compat/linux_syscall.c \
               tests/kernel/linux_compat/test_linux_random.c src/kernel/linux_compat/linux_random.c \
               tests/kernel/linux_compat/test_linux_devfs.c src/kernel/linux_compat/linux_devfs.c \
               tests/kernel/linux_compat/test_linux_process.c src/kernel/linux_compat/linux_process.c \
               tests/kernel/linux_compat/test_linux_cpuinfo.c src/kernel/linux_compat/linux_cpuinfo.c \
               tests/kernel/linux_compat/test_linux_proc.c src/kernel/linux_compat/linux_proc.c \
               tests/kernel/linux_compat/test_linux_fd.c src/kernel/linux_compat/linux_fd.c \
               tests/kernel/linux_compat/test_linux_mmap.c src/kernel/linux_compat/linux_mmap.c \
               tests/kernel/linux_compat/test_linux_futex.c src/kernel/linux_compat/linux_futex.c \
               tests/kernel/linux_compat/test_linux_eventfd.c src/kernel/linux_compat/linux_eventfd.c \
               tests/kernel/linux_compat/test_linux_net.c src/kernel/linux_compat/linux_net.c \
               tests/kernel/linux_compat/test_linux_epoll.c src/kernel/linux_compat/linux_epoll.c \
               tests/kernel/linux_compat/test_linux_signal.c src/kernel/linux_compat/linux_signal.c \
               tests/kernel/linux_compat/test_linux_memfd.c src/kernel/linux_compat/linux_memfd.c \
               tests/kernel/linux_compat/test_linux_inotify.c src/kernel/linux_compat/linux_inotify.c \
               tests/kernel/linux_compat/test_linux_clone.c src/kernel/linux_compat/linux_clone.c \
               tests/kernel/linux_compat/test_linux_shm.c src/kernel/linux_compat/linux_shm.c \
               tests/kernel/linux_compat/test_linux_vfs.c src/kernel/linux_compat/linux_vfs.c \
               tests/kernel/linux_compat/test_linux_vfs_router.c tests/kernel/linux_compat/test_linux_vfs_router_specialfd.c src/kernel/linux_compat/linux_vfs_router.c \
               tests/kernel/linux_compat/test_linux_procfs.c src/kernel/linux_compat/linux_procfs.c \
               tests/kernel/linux_compat/test_linux_tmpfs.c src/kernel/linux_compat/linux_tmpfs.c \
               tests/kernel/linux_compat/test_linux_brk.c src/kernel/linux_compat/linux_brk.c \
               tests/kernel/linux_compat/test_linux_arch_prctl.c src/kernel/linux_compat/linux_arch_prctl.c \
               tests/kernel/linux_compat/test_linux_exit.c src/kernel/linux_compat/linux_exit.c \
               tests/kernel/linux_compat/test_linux_ioctl.c src/kernel/linux_compat/linux_ioctl.c \
               tests/kernel/linux_compat/test_linux_fcntl.c src/kernel/linux_compat/linux_fcntl.c \
               tests/kernel/linux_compat/test_linux_io.c src/kernel/linux_compat/linux_io.c \
               tests/kernel/linux_compat/test_linux_stat.c src/kernel/linux_compat/linux_stat.c \
               tests/kernel/linux_compat/test_linux_path.c src/kernel/linux_compat/linux_path.c \
               tests/kernel/linux_compat/test_linux_statx.c src/kernel/linux_compat/linux_statx.c \
               tests/kernel/linux_compat/test_linux_dirent.c src/kernel/linux_compat/linux_dirent.c \
               tests/kernel/linux_compat/test_linux_at.c src/kernel/linux_compat/linux_at.c \
               tests/kernel/linux_compat/test_linux_dup.c src/kernel/linux_compat/linux_dup.c \
               tests/kernel/linux_compat/test_linux_umask.c src/kernel/linux_compat/linux_umask.c \
               tests/kernel/linux_compat/test_linux_wait.c src/kernel/linux_compat/linux_wait.c \
               tests/kernel/linux_compat/test_linux_kill.c src/kernel/linux_compat/linux_kill.c \
               tests/kernel/linux_compat/test_linux_trunc.c src/kernel/linux_compat/linux_trunc.c \
               tests/kernel/linux_compat/test_linux_sysinfo.c src/kernel/linux_compat/linux_sysinfo.c \
               tests/kernel/linux_compat/test_linux_priority.c src/kernel/linux_compat/linux_priority.c \
               tests/kernel/linux_compat/test_linux_pgrp.c src/kernel/linux_compat/linux_pgrp.c \
               tests/kernel/linux_compat/test_linux_fs_mut.c src/kernel/linux_compat/linux_fs_mut.c \
               tests/kernel/linux_compat/test_linux_mlock.c src/kernel/linux_compat/linux_mlock.c \
               tests/kernel/linux_compat/test_linux_creds.c src/kernel/linux_compat/linux_creds.c \
               tests/kernel/linux_compat/test_linux_fs_meta.c src/kernel/linux_compat/linux_fs_meta.c \
               tests/kernel/linux_compat/test_linux_link.c src/kernel/linux_compat/linux_link.c \
               tests/kernel/linux_compat/test_linux_sync.c src/kernel/linux_compat/linux_sync.c \
               tests/kernel/linux_compat/test_linux_utime.c src/kernel/linux_compat/linux_utime.c \
               tests/kernel/linux_compat/test_linux_setid.c src/kernel/linux_compat/linux_setid.c \
               tests/kernel/linux_compat/test_linux_chdir.c src/kernel/linux_compat/linux_chdir.c \
               tests/kernel/linux_compat/test_linux_xattr.c src/kernel/linux_compat/linux_xattr.c \
               tests/kernel/linux_compat/test_linux_statfs.c src/kernel/linux_compat/linux_statfs.c \
               tests/kernel/linux_compat/test_linux_advise.c src/kernel/linux_compat/linux_advise.c \
               tests/kernel/linux_compat/test_linux_rlimit_legacy.c src/kernel/linux_compat/linux_rlimit_legacy.c \
               tests/kernel/linux_compat/test_linux_caps.c src/kernel/linux_compat/linux_caps.c \
               tests/kernel/linux_compat/test_linux_itimer.c src/kernel/linux_compat/linux_itimer.c \
               tests/kernel/linux_compat/test_linux_lock.c src/kernel/linux_compat/linux_lock.c \
               tests/kernel/linux_compat/test_linux_sched_prio.c src/kernel/linux_compat/linux_sched_prio.c \
               tests/kernel/linux_compat/test_linux_posix_timer.c src/kernel/linux_compat/linux_posix_timer.c \
               tests/kernel/linux_compat/test_linux_time_legacy.c src/kernel/linux_compat/linux_time_legacy.c \
               tests/kernel/linux_compat/test_linux_sandbox.c src/kernel/linux_compat/linux_sandbox.c \
               tests/kernel/linux_compat/test_linux_mincore.c src/kernel/linux_compat/linux_mincore.c \
               tests/kernel/linux_compat/test_linux_numa.c src/kernel/linux_compat/linux_numa.c \
               tests/kernel/linux_compat/test_linux_settod.c src/kernel/linux_compat/linux_settod.c \
               tests/kernel/linux_compat/test_linux_jit_aux.c src/kernel/linux_compat/linux_jit_aux.c \
               tests/kernel/linux_compat/test_linux_namespace.c src/kernel/linux_compat/linux_namespace.c \
               tests/kernel/linux_compat/test_linux_exec_ext.c src/kernel/linux_compat/linux_exec_ext.c \
               tests/kernel/linux_compat/test_linux_pipe_zero.c src/kernel/linux_compat/linux_pipe_zero.c \
               tests/kernel/linux_compat/test_linux_proc_vm.c src/kernel/linux_compat/linux_proc_vm.c \
               tests/kernel/linux_compat/test_linux_openat2.c src/kernel/linux_compat/linux_openat2.c \
               tests/kernel/linux_compat/test_linux_pkey.c src/kernel/linux_compat/linux_pkey.c \
               tests/kernel/linux_compat/test_linux_landlock.c src/kernel/linux_compat/linux_landlock.c \
               tests/kernel/linux_compat/test_linux_seccomp.c src/kernel/linux_compat/linux_seccomp.c \
               tests/kernel/linux_compat/test_linux_fanotify.c src/kernel/linux_compat/linux_fanotify.c \
               tests/kernel/linux_compat/test_linux_io_uring.c src/kernel/linux_compat/linux_io_uring.c \
               tests/kernel/linux_compat/test_linux_modern_misc.c src/kernel/linux_compat/linux_modern_misc.c \
               \
               tests/services/test_service_manager.c src/services/service_manager.c \
               tests/services/test_service_boot_policy.c src/services/service_boot_policy.c \
               tests/services/test_service_runner.c src/services/service_runner.c \
               tests/services/test_work_queue.c src/core/work_queue.c \
               tests/services/test_update_agent.c tests/services/test_update_agent_migration.c src/services/update_agent.c src/services/update_agent_parse.c src/services/update_agent_apply.c src/services/update_agent_prepare.c \
               tests/services/test_update_transact.c src/services/update_agent_transact.c \
               src/services/update_payload_cache.c \
               tests/services/test_capypkg.c src/services/capypkg/capypkg_state.c src/services/capypkg/capypkg_manifest.c src/services/capypkg/capypkg_repo.c src/services/capypkg/capypkg_install.c src/services/capypkg/capypkg_persist.c src/services/capypkg/capypkg_signature.c src/services/capypkg_network.c \
               tests/services/test_capypkg_local_bundle.c src/services/capypkg_local_bundle.c \
               tests/services/test_install_profile.c src/services/install_profile.c \
               \
               tests/apps/test_hello_program.c \
               tests/apps/test_embedded_progs.c src/kernel/embedded_progs.c \
               \
               tests/lang/test_localization.c src/lang/localization.c \
               \
               third_party/tinf/tinflate.c third_party/tinf/tinfgzip.c third_party/tinf/tinfzlib.c third_party/tinf/adler32.c third_party/tinf/crc32.c

ifneq ($(strip $(CAPYUI_WIDGET_DIR)),)
TEST_SRCS += $(CAPYUI_WIDGET_DIR)/capy_display_list.c \
             $(CAPYUI_WIDGET_DIR)/capy_widget.c
endif

# Etapa 6 / Slice 6.4: the CapyBrowse Text view formatter is compiled (and
# host-tested) only when the CapyBrowser text core is present — it includes the
# sibling's html_text.h for struct capy_text_doc. test_capybrowse_view.c is in
# the unconditional list above and no-ops (returns 0) when the flag is unset.
ifneq ($(strip $(CAPYBROWSER_TEXT_AVAILABLE)),)
TEST_SRCS += userland/bin/capybrowse/capybrowse_view.c
endif
# Etapa 7 / Slice 7.1: the CapyOS display-list render backend is compiled (and
# host-tested) only when the CapyBrowser graphical core is present -- it includes
# the sibling's display_list.h. test_browser_render.c is in the unconditional
# list above and no-ops (returns 0) when CAPYOS_HAVE_CAPYBROWSER_CORE is unset.
ifneq ($(strip $(CAPYBROWSER_CORE_AVAILABLE)),)
TEST_SRCS += userland/bin/capybrowse/browser_render.c
endif
# Etapa 7 / Slice 7.2: the CapyOS pixel render backend + its host test consume
# the sibling display_list.h and the shared console font (font8x8_data.c, pure
# const data, no kernel deps). test_browser_render_pixel.c is in the
# unconditional list above and no-ops when CAPYOS_HAVE_CAPYBROWSER_CORE is unset.
ifneq ($(strip $(CAPYBROWSER_CORE_AVAILABLE)),)
TEST_SRCS += userland/bin/capybrowse/browser_render_pixel.c \
             src/gui/core/font8x8_data.c
endif

$(GRUB_CFG_GEN): tools/host/src/gen_grub_cfg.c tools/host/src/grub_cfg_builder.c | $(BUILD)
	@mkdir -p $(BUILD)/tools
	$(HOST_CC) $(HOST_TOOL_CFLAGS) -o $@ tools/host/src/gen_grub_cfg.c tools/host/src/grub_cfg_builder.c

$(GEN_BOOT_CONFIG): tools/host/src/gen_boot_config.c | $(BUILD)
	@mkdir -p $(BUILD)/tools
	$(HOST_CC) $(HOST_TOOL_CFLAGS) -o $@ tools/host/src/gen_boot_config.c

$(BOOT_CONFIG_BIN): $(GEN_BOOT_CONFIG) | $(BUILD)
	@if [ -n "$(strip $(BOOT_HOSTNAME)$(BOOT_THEME)$(BOOT_ADMIN_USER)$(BOOT_ADMIN_PASS)$(BOOT_SPLASH))" ] && { [ -z "$(BOOT_HOSTNAME)" ] || [ -z "$(BOOT_THEME)" ] || [ -z "$(BOOT_ADMIN_USER)" ] || [ -z "$(BOOT_ADMIN_PASS)" ]; }; then echo "[err] BOOT_HOSTNAME, BOOT_THEME, BOOT_ADMIN_USER and BOOT_ADMIN_PASS must all be set when preseeding installer setup"; exit 2; fi
	$(GEN_BOOT_CONFIG) $@ --layout "$(BOOT_LAYOUT)" --language "$(BOOT_LANGUAGE)" $(if $(strip $(BOOT_HOSTNAME)),--hostname "$(BOOT_HOSTNAME)",) $(if $(strip $(BOOT_THEME)),--theme "$(BOOT_THEME)",) $(if $(strip $(BOOT_ADMIN_USER)),--admin-user "$(BOOT_ADMIN_USER)",) $(if $(strip $(BOOT_ADMIN_PASS)),--admin-pass "$(BOOT_ADMIN_PASS)",) $(if $(strip $(BOOT_SPLASH)),--splash "$(BOOT_SPLASH)",)

$(GRUB_CFG_ISO): $(GRUB_CFG_GEN) | $(BUILD)
	$(GRUB_CFG_GEN) $@ iso

$(GRUB_CFG_DISK): $(GRUB_CFG_GEN) | $(BUILD)
	$(GRUB_CFG_GEN) $@ disk

test: $(TEST_BIN) test-capyai test-browser-shell test-modules-index-assets test-smoke-path-safety test-release-promotion-contract test-vmware-installer-no-uart-contract test-installer-variant test-fp-boundary test-boot-user-scheduler
	@echo "Executando testes unitarios de host..."
	$(TEST_BIN)
ifneq ($(strip $(CAPYBROWSER_CORE_AVAILABLE)),)
	@$(MAKE) --no-print-directory test-browser-pipeline
	@$(MAKE) --no-print-directory test-browser-js-dom
ifneq ($(strip $(CAPYCODECS_IMAGE_AVAILABLE)),)
ifneq ($(strip $(CAPYCODECS_VIDEO_AVAILABLE)),)
	@$(MAKE) --no-print-directory test-browser-media
endif
endif
endif

test-compositor-v2-effects: src/arch/x86_64/display_assets.S \
		tests/gui/test_compositor_v2_effects.c \
		src/gui/core/compositor.c src/gui/core/compositor_damage.c \
		src/gui/core/compositor_theme.c src/gui/core/compositor_render.c \
		src/gui/core/compositor_cursor.c src/gui/core/compositor_smoke.c \
		tests/stubs/stub_compositor_smoke_io.c \
		src/gui/core/compositor_v2_color.c src/gui/core/compositor_v2_effects.c \
		src/gui/core/compositor_v2_buffers.c src/gui/core/compositor_v2_tiles.c \
		src/gui/core/compositor_v2_wallpaper.c src/gui/core/compositor_v2_anim.c \
		src/gui/core/compositor_assets.c \
		src/gui/core/font_proportional.c src/gui/core/font.c src/gui/core/event.c \
		src/gui/widgets/capyui_display_adapter.c \
		$(CAPYUI_WIDGET_DIR)/capy_display_list.c $(CAPYUI_WIDGET_DIR)/capy_widget.c \
		src/util/kstring.c | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-omit-frame-pointer \
		-DUNIT_TEST -DCAPYOS_HAVE_CAPYUI_WIDGET -DCAPYOS_HAVE_KERNEL_CAPYCODECS_IMAGE \
		-Iinclude -Isrc -I$(CAPYUI_WIDGET_DIR) -I$(CAPYCODECS_DIR)/src/image \
		src/arch/x86_64/display_assets.S \
		tests/gui/test_compositor_v2_effects.c \
		src/gui/core/compositor.c src/gui/core/compositor_damage.c \
		src/gui/core/compositor_theme.c src/gui/core/compositor_render.c \
		src/gui/core/compositor_cursor.c src/gui/core/compositor_smoke.c \
		tests/stubs/stub_compositor_smoke_io.c \
		src/gui/core/compositor_v2_color.c src/gui/core/compositor_v2_effects.c \
		src/gui/core/compositor_v2_buffers.c src/gui/core/compositor_v2_tiles.c \
		src/gui/core/compositor_v2_wallpaper.c src/gui/core/compositor_v2_anim.c \
		src/gui/core/compositor_assets.c \
		src/gui/core/font_proportional.c src/gui/core/font.c src/gui/core/event.c \
		src/gui/widgets/capyui_display_adapter.c \
		$(CAPYUI_WIDGET_DIR)/capy_display_list.c $(CAPYUI_WIDGET_DIR)/capy_widget.c \
		src/util/kstring.c \
		$(CAPYCODECS_DIR)/src/image/image.c \
		$(CAPYCODECS_DIR)/src/image/jpeg_decode.c \
		$(CAPYCODECS_DIR)/src/image/bmp_decode.c \
		-o $(BUILD)/tests/compositor_v2_effects
	$(BUILD)/tests/compositor_v2_effects

.PHONY: test-modules-index-assets test-compositor-v2-effects
test: test-efi-snp test-rtc hyperv-baseline-evidence-selftest uefi-kernel-load-contract-selftest test-compositor-v2-effects
.PHONY: test-efi-snp
test-efi-snp:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -ffunction-sections -fdata-sections \
		-Wl,--gc-sections tests/drivers/test_efi_snp.c -o $(BUILD)/tests/efi_snp
	$(BUILD)/tests/efi_snp

.PHONY: test-rtc
test-rtc:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -ffunction-sections -fdata-sections \
		-Wl,--gc-sections tests/drivers/test_rtc.c -o $(BUILD)/tests/rtc
	$(BUILD)/tests/rtc

.PHONY: test-boot-user-scheduler
test-boot-user-scheduler:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -DUNIT_TEST -Iinclude \
		-ffunction-sections -fdata-sections -Wl,--gc-sections \
		tests/kernel/test_boot_user_scheduler.c src/kernel/user_init.c \
		-o $(BUILD)/tests/boot_user_scheduler
	$(BUILD)/tests/boot_user_scheduler

.PHONY: test-fp-boundary
test-fp-boundary: test-fp-lifecycle
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -fno-pie -no-pie -Iinclude \
		tests/kernel/test_fp_boundary.c tests/kernel/fp_boundary_harness.S \
		src/arch/x86_64/syscall/syscall_entry.S src/arch/x86_64/cpu/interrupts_asm.S \
		-o $(BUILD)/tests/fp_boundary
	$(BUILD)/tests/fp_boundary
	python3 -B tools/scripts/test_fp_context_contract.py

.PHONY: test-fp-lifecycle
test-fp-lifecycle:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -DUNIT_TEST -Iinclude \
	  -fno-tree-vectorize -ffunction-sections -fdata-sections -Wl,--gc-sections \
	  tests/kernel/test_fp_lifecycle.c -o $(BUILD)/tests/fp_lifecycle
	$(BUILD)/tests/fp_lifecycle

test-modules-index-assets:
	@echo "Validando o gate de integridade dos modulos publicados..."
	python3 -m unittest tools.scripts.test_verify_modules_index_assets

.PHONY: test-smoke-path-safety
test-smoke-path-safety:
	@echo "Validando os limites destrutivos dos discos de smoke..."
	python3 -m unittest tools.scripts.test_smoke_x64_iso_install_paths

.PHONY: test-vmware-installer-no-uart-contract
test-vmware-installer-no-uart-contract:
	@echo "Validando o gate VMware do instalador sem UART..."
	python3 tools/scripts/test_vmware_installer_no_uart_contract.py

.PHONY: test-release-promotion-contract
test-release-promotion-contract:
	@echo "Validando o inventario assinado exigido para promocao de release..."
	python3 -m unittest \
		tools.scripts.test_audit_version_manifest \
		tools.scripts.test_verify_release_promotion_bundle \
		tools.scripts.test_verify_release_repository_policy \
		tools.scripts.test_release_workflow_contract \
		tools.scripts.test_release_manifest_expectations \
		tools.scripts.test_release_ci_tag_gate_contract

TEST_CAPYAI_BIN := $(BUILD)/tests/test_capyai_standalone
TEST_CAPYAI_POLICY_BIN := $(BUILD)/tests/test_capyai_policy
TEST_CAPYAI_GUI_BIN := $(BUILD)/tests/test_capyai_command_gui
TEST_CAPYAI_ASYNC_BIN := $(BUILD)/tests/test_capyai_async
TEST_CAPYAI_SYSTEM_ACTIONS_BIN := $(BUILD)/tests/test_capyai_system_actions
TEST_CAPYAI_NATIVE_FILES_BIN := $(BUILD)/tests/test_capyai_native_files
TEST_CAPYAI_SESSION_ISOLATION_BIN := $(BUILD)/tests/test_capyai_session_isolation
TEST_WORKER_POOL_BIN := $(BUILD)/tests/test_worker_pool
TEST_CAPYAI_MODEL_STORE_BIN := $(BUILD)/tests/test_capyai_model_store
TEST_CAPYAI_MODEL_WORKER_BIN := $(BUILD)/tests/test_capyai_model_worker
TEST_CAPYAI_MODEL_USER_IO_BIN := $(BUILD)/tests/test_capyai_model_user_io
TEST_CAPYAI_MODEL_ROUTE_BIN := $(BUILD)/tests/test_capyai_model_route
TEST_CAPYAI_FULL_PERMS_BIN := $(BUILD)/tests/test_capyai_full_profile_and_perms
TEST_CAPYFS_SCALE_CRASH_BIN := $(BUILD)/tests/test_capyfs_scale_and_crash
TEST_CAPYFS_V3_EXTENTS_MERKLE_BIN := $(BUILD)/tests/test_capyfs_v3_extents_merkle
TEST_CAPYFS_V3_BOUNDED_FSCK_BIN := $(BUILD)/tests/test_capyfs_v3_bounded_fsck
TEST_CAPYFS_MIGRATION_BIN := $(BUILD)/tests/test_capyfs_migration_v2_to_v3
CAPYFS_V3_HOST_SRCS = $(wildcard src/fs/capyfs/v3/*.c) src/fs/fsck/fsck_v3_streaming.c
FUNCTIONGEMMA_BUNDLE ?= $(CAPYAI_DIR)/artifacts/functiongemma/capyai-functiongemma-v2

.PHONY: test-capyai-model-store test-capyai-model-worker test-capyai-model-route test-capyai-model-user-io test-capyfs-scale-and-crash test-capyfs-v3
test: test-http-url test-tcp-throughput test-mutex-priority test-capyai-model-user-io test-capyfs-scale-and-crash test-capyfs-v3
ifneq ($(strip $(CAPYAI_FG_CATALOG)),)
test: test-capyai-model-route test-capyfs-migration
endif
ifneq ($(wildcard $(CAPYAI_MODEL_SRC)),)
ifneq ($(wildcard $(CAPYUI_DIR)/src/apps/capyai_chat.c),)
test: test-capyai-full-profile-and-perms
endif
endif

.PHONY: test-capyai-full-profile-and-perms
test-capyai-full-profile-and-perms: $(TEST_CAPYAI_FULL_PERMS_BIN)
	$< "$(CAPYAI_MODEL_SRC)"

$(TEST_CAPYAI_FULL_PERMS_BIN): tests/services/test_capyai_full_profile_and_perms.c \
		src/services/capyai/capyai_model_delivery.c src/services/install_profile.c \
		src/services/capyai/capyai_policy.c \
		src/auth/user_prefs.c src/auth/session.c \
		$(CAPYUI_DIR)/src/apps/capyai_chat.c $(CAPYUI_DIR)/src/apps/capyai_chat_plan.c \
		src/services/capyai/capyai_plan.c src/services/capyai/capyai_execute.c \
		src/services/capyai/capyai_sequence.c \
		src/services/capyai/capyai_native_files.c src/services/capyai/capyai_summary.c \
		$(CAPYAI_DIR)/src/core/capy_ai_tokenize.c $(CAPYAI_DIR)/src/core/capy_ai_predict.c \
		$(CAPYAI_DIR)/src/core/capy_ai_slots.c \
		src/fs/vfs/vfs.c $(wildcard src/fs/capyfs/runtime/*.c) $(CAPYFS_V3_HOST_SRCS) \
		src/fs/capyfs/capyfs_journal_integration.c src/fs/journal/journal.c \
		src/fs/cache/buffer_cache.c src/fs/storage/block_device.c \
		src/fs/fsck/fsck.c src/fs/fsck/fsck_geometry.c \
		src/drivers/storage/block_error.c src/security/sha256.c src/security/crypt.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O2 -I$(CAPYAI_DIR)/src/core \
		-DCAPYOS_HAVE_CAPYAI -DCAPYOS_FUNCTIONGEMMA_DELIVERY \
		-DCAPYAI_FG_BUNDLE_BASE='"https://github.com/henriquefarisco/CapyAI/releases/download/v1/"' \
		-ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ $(filter %.c,$^)

test-capyai-model-store: $(TEST_CAPYAI_MODEL_STORE_BIN)
	$< "$(FUNCTIONGEMMA_BUNDLE)"

test-capyai-model-worker: $(TEST_CAPYAI_MODEL_WORKER_BIN) test-capyai-model-user-io
	python3 $(CAPYAI_DIR)/tools/functiongemma_bundle.py verify --bundle "$(FUNCTIONGEMMA_BUNDLE)"
	timeout 120 python3 tools/scripts/test_capyai_model_worker.py $< "$(FUNCTIONGEMMA_BUNDLE)"

test-capyai-model-route: $(TEST_CAPYAI_MODEL_ROUTE_BIN)
	$<

test-capyai-model-user-io: $(TEST_CAPYAI_MODEL_USER_IO_BIN)
	$<

$(TEST_CAPYAI_MODEL_ROUTE_BIN): tests/services/test_capyai_model_route.c \
		src/services/capyai/capyai_model_slots.c \
		src/services/capyai/capyai_model_route.c src/services/capyai/capyai_plan.c \
		src/security/blake2b.c $(CAPYAI_DIR)/src/core/capy_functiongemma_lexical.c \
		$(CAPYAI_DIR)/src/core/capy_functiongemma_lexical.h \
		$(CAPYAI_DIR)/src/core/capy_functiongemma_lexical_tables.inc \
		$(CAPYAI_DIR)/src/core/capy_ai_predict.c $(CAPYAI_DIR)/src/core/capy_ai_tokenize.c \
		$(CAPYAI_DIR)/src/core/capy_ai_slots.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O2 -I$(CAPYAI_DIR)/src/core -o $@ $(filter %.c,$^)

$(TEST_CAPYAI_MODEL_WORKER_BIN): userland/bin/capyai_model/main.c tests/services/capyai_model_host_io.c \
		$(CAPYAI_DIR)/src/core/capy_functiongemma.c $(CAPYAI_DIR)/src/core/capy_functiongemma_tokenize.c \
		$(CAPYAI_DIR)/src/core/capy_functiongemma.h $(CAPYAI_DIR)/src/core/capy_functiongemma_math.h \
		include/services/capyai_model_worker.h include/services/capyai_model_store.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -std=c11 -O2 -I$(CAPYAI_DIR)/src/core \
		-msse2 -mfpmath=sse -mno-80387 -mno-mmx -DCAPY_FG_FREESTANDING_X64 -o $@ $(filter %.c,$^)

$(TEST_CAPYAI_MODEL_USER_IO_BIN): tests/kernel/test_vmm_user_io.c src/memory/vmm.c include/memory/vmm.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -std=c11 -O2 -ffunction-sections -fdata-sections \
		-Wl,--gc-sections -o $@ $(filter %.c,$^)

$(TEST_CAPYAI_MODEL_STORE_BIN): tests/services/test_capyai_model_store.c \
		$(CAPYAI_FG_WORKER_BLOB) \
		src/services/capyai/capyai_model_store.c src/fs/vfs/vfs.c \
		$(wildcard src/fs/capyfs/runtime/*.c) $(CAPYFS_V3_HOST_SRCS) \
		src/fs/capyfs/capyfs_journal_integration.c \
		src/fs/journal/journal.c src/fs/cache/buffer_cache.c src/fs/storage/block_device.c \
		src/fs/fsck/fsck.c src/fs/fsck/fsck_geometry.c \
		src/drivers/storage/block_error.c \
		src/security/sha256.c src/security/crypt.c $(CAPYAI_FG_CATALOG) \
		include/services/capyai_model_store.h include/fs/capyfs.h include/fs/capyfs_v3.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O2 -I$(CAPYAI_DIR)/src/core -ffunction-sections -fdata-sections \
		-DCAPYOS_HAVE_FUNCTIONGEMMA -Wl,--gc-sections -o $@ $(filter %.c %.o,$^)

test-capyfs-scale-and-crash: $(TEST_CAPYFS_SCALE_CRASH_BIN)
	$<

$(TEST_CAPYFS_SCALE_CRASH_BIN): tests/fs/test_capyfs_scale_and_crash.c \
		src/fs/vfs/vfs.c $(wildcard src/fs/capyfs/runtime/*.c) $(CAPYFS_V3_HOST_SRCS) \
		src/fs/capyfs/capyfs_check.c src/fs/capyfs/capyfs_journal_integration.c \
		src/fs/journal/journal.c src/fs/cache/buffer_cache.c src/fs/storage/block_device.c \
		src/fs/fsck/fsck.c src/fs/fsck/fsck_geometry.c \
		src/drivers/storage/block_error.c src/security/sha256.c src/security/crypt.c \
		include/fs/capyfs.h include/fs/capyfs_v3.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O2 -ffunction-sections -fdata-sections \
		-Wl,--gc-sections -o $@ $(filter %.c,$^)

.PHONY: test-capyfs-migration
test-capyfs-v3: $(TEST_CAPYFS_V3_EXTENTS_MERKLE_BIN) $(TEST_CAPYFS_V3_BOUNDED_FSCK_BIN)
	$(TEST_CAPYFS_V3_EXTENTS_MERKLE_BIN)
	$(TEST_CAPYFS_V3_BOUNDED_FSCK_BIN)

test-capyfs-migration: $(TEST_CAPYFS_MIGRATION_BIN)
	$< "$(FUNCTIONGEMMA_BUNDLE)"

$(TEST_CAPYFS_V3_EXTENTS_MERKLE_BIN): tests/fs/test_capyfs_v3_extents_merkle.c \
		src/fs/vfs/vfs.c $(wildcard src/fs/capyfs/runtime/*.c) $(CAPYFS_V3_HOST_SRCS) \
		src/fs/capyfs/capyfs_check.c src/fs/capyfs/capyfs_journal_integration.c \
		src/fs/journal/journal.c src/fs/cache/buffer_cache.c src/fs/storage/block_device.c \
		src/fs/fsck/fsck.c src/fs/fsck/fsck_geometry.c \
		src/drivers/storage/block_error.c src/security/sha256.c src/security/crypt.c \
		include/fs/capyfs_v3.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O2 -ffunction-sections -fdata-sections \
		-Wl,--gc-sections -o $@ $(filter %.c,$^)

$(TEST_CAPYFS_V3_BOUNDED_FSCK_BIN): tests/fs/test_capyfs_v3_bounded_fsck.c \
		src/fs/vfs/vfs.c $(wildcard src/fs/capyfs/runtime/*.c) $(CAPYFS_V3_HOST_SRCS) \
		src/fs/capyfs/capyfs_check.c src/fs/capyfs/capyfs_journal_integration.c \
		src/fs/journal/journal.c src/fs/cache/buffer_cache.c src/fs/storage/block_device.c \
		src/fs/fsck/fsck.c src/fs/fsck/fsck_geometry.c \
		src/drivers/storage/block_error.c src/security/sha256.c src/security/crypt.c \
		include/fs/capyfs_v3.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O2 -ffunction-sections -fdata-sections \
		-Wl,--gc-sections -o $@ $(filter %.c,$^)

$(TEST_CAPYFS_MIGRATION_BIN): tests/fs/test_capyfs_migration_v2_to_v3.c \
		src/services/capyai/capyai_model_store.c src/fs/vfs/vfs.c \
		$(wildcard src/fs/capyfs/runtime/*.c) $(CAPYFS_V3_HOST_SRCS) \
		src/fs/capyfs/capyfs_check.c src/fs/capyfs/capyfs_journal_integration.c \
		src/fs/journal/journal.c src/fs/cache/buffer_cache.c src/fs/storage/offset_wrapper.c src/fs/storage/block_device.c \
		src/fs/fsck/fsck.c src/fs/fsck/fsck_geometry.c \
		src/drivers/storage/block_error.c src/security/sha256.c src/security/crypt.c \
		$(CAPYAI_FG_CATALOG) include/fs/capyfs_v3.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O2 -I$(CAPYAI_DIR)/src/core -ffunction-sections -fdata-sections \
		-Wl,--gc-sections -o $@ $(filter %.c,$^)

.PHONY: test-capyai
ifneq ($(wildcard $(CAPYAI_DIR)/src/core/capy_ai_core.h),)
test-capyai: $(TEST_CAPYAI_BIN) $(TEST_CAPYAI_POLICY_BIN) $(TEST_CAPYAI_GUI_BIN) \
		$(TEST_CAPYAI_ASYNC_BIN) $(TEST_CAPYAI_SYSTEM_ACTIONS_BIN) \
		$(TEST_CAPYAI_NATIVE_FILES_BIN) $(TEST_CAPYAI_SESSION_ISOLATION_BIN) \
		$(TEST_WORKER_POOL_BIN)
	@echo "Executando regressao focada CapyAI..."
	$(TEST_CAPYAI_BIN)
	$(TEST_CAPYAI_POLICY_BIN)
	$(TEST_CAPYAI_GUI_BIN)
	$(TEST_CAPYAI_ASYNC_BIN)
	$(TEST_CAPYAI_SYSTEM_ACTIONS_BIN)
	$(TEST_CAPYAI_NATIVE_FILES_BIN)
	$(TEST_CAPYAI_SESSION_ISOLATION_BIN)
	$(TEST_WORKER_POOL_BIN)

$(TEST_CAPYAI_BIN): tests/services/test_capyai_standalone.c \
		src/services/capyai/capyai_policy.c src/security/sha256.c \
		src/services/capyai/capyai_plan.c \
		src/services/capyai/capyai_execute.c \
		src/services/capyai/capyai_sequence.c \
		src/services/capyai/capyai_summary.c \
		$(CAPYAI_DIR)/src/core/capy_ai_tokenize.c \
		$(CAPYAI_DIR)/src/core/capy_ai_predict.c \
		$(CAPYAI_DIR)/src/core/capy_ai_slots.c | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -I$(CAPYAI_DIR)/src/core -o $@ $^

$(TEST_CAPYAI_POLICY_BIN): tests/services/test_capyai_policy.c \
		src/services/capyai/capyai_policy.c src/services/capyai/capyai_execute.c src/security/sha256.c | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -ffunction-sections -Wl,--gc-sections -I$(CAPYAI_DIR)/src/core -o $@ $^

$(TEST_CAPYAI_GUI_BIN): tests/services/test_capyai_command_gui.c \
		src/shell/commands/capyai_command.c | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -DCAPYOS_HAVE_CAPYAI \
		-I$(CAPYAI_DIR)/src/core -o $@ $^

$(TEST_CAPYAI_ASYNC_BIN): tests/services/test_capyai_async.c \
		src/services/capyai/capyai_async.c | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -I$(CAPYAI_DIR)/src/core -o $@ $^

$(TEST_CAPYAI_SYSTEM_ACTIONS_BIN): tests/services/test_capyai_system_actions.c \
		src/services/capyai/capyai_system_actions.c src/core/work_queue.c | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $^

$(TEST_CAPYAI_NATIVE_FILES_BIN): tests/services/test_capyai_native_files.c \
		src/services/capyai/capyai_native_files.c | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -I$(CAPYAI_DIR)/src/core -o $@ $^

$(TEST_CAPYAI_SESSION_ISOLATION_BIN): \
		tests/services/test_capyai_session_isolation.c src/auth/session.c | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $^

$(TEST_WORKER_POOL_BIN): tests/kernel/test_worker_pool.c \
		src/kernel/worker.c | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $^
else
test-capyai:
	@echo "[skip] CapyAI sibling core ausente"
endif

INSTALLER_DISK_TEST_BIN := $(BUILD)/tests/installer_disk_policy

$(INSTALLER_DISK_TEST_BIN): tests/boot/test_installer_disk_policy.c \
		src/boot/installer_disk_policy.c include/boot/installer_disk_policy.h | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -DINSTALLER_DISK_STANDALONE -o $@ \
		tests/boot/test_installer_disk_policy.c src/boot/installer_disk_policy.c

.PHONY: installer-disk-selftest
installer-disk-selftest: $(INSTALLER_DISK_TEST_BIN)
	@echo "Executando regressao focada da selecao de disco do instalador..."
	$(INSTALLER_DISK_TEST_BIN)
	python3 tools/scripts/test_installer_smoke_contract.py
	python3 tools/scripts/verify_official_boot_config.py --self-test

INSTALLER_INPUT_TEST_BIN := $(BUILD)/tests/installer_input_policy

$(INSTALLER_INPUT_TEST_BIN): tests/boot/test_installer_input_policy.c \
		src/boot/installer_input_policy.c include/boot/installer_input_policy.h | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -DINSTALLER_INPUT_STANDALONE -o $@ \
		tests/boot/test_installer_input_policy.c src/boot/installer_input_policy.c

.PHONY: installer-input-selftest
installer-input-selftest: $(INSTALLER_INPUT_TEST_BIN)
	@echo "Executando regressao focada da entrada serial do instalador..."
	$(INSTALLER_INPUT_TEST_BIN)
	python3 tools/scripts/test_installer_smoke_contract.py
	python3 tools/scripts/test_vmware_installer_no_uart_contract.py

.PHONY: security-selftest
# Focused security regression: untrusted-input parsers + crypto + package
# signature (see docs/security/audit-playbook.md). Reuses the full-link test
# binary; the `security` argument selects the subset in tests/test_runner.c.
security-selftest: $(TEST_BIN)
	@echo "Executando regressao focada de seguranca..."
	$(TEST_BIN) security

.PHONY: gfx-lifecycle-selftest
gfx-lifecycle-selftest: $(TEST_BIN)
	@echo "Executando regressao focada do lifecycle grafico..."
	$(TEST_BIN) gfx-lifecycle

# Quick iteration target: builds and runs ONLY the capypkg unit tests
# against the in-tree adapter sources, without dragging in the full
# host test aggregate. Useful during package adapter development.
TEST_CAPYPKG_BIN := $(BUILD)/tests/capypkg_tests
TEST_CAPYPKG_SRCS := \
	tests/services/test_capypkg.c \
	src/services/capypkg/capypkg_state.c \
	src/services/capypkg/capypkg_manifest.c \
	src/services/capypkg/capypkg_repo.c \
	src/services/capypkg/capypkg_install.c \
	src/services/capypkg/capypkg_persist.c \
	src/services/capypkg/capypkg_signature.c \
	src/services/capypkg_bootstrap.c \
	src/services/capypkg_network.c \
	src/services/install_profile.c \
	src/security/ed25519.c \
	src/security/ed25519_group.c \
	src/security/ed25519_encode.c \
	src/security/ed25519_scalar.c \
	src/security/fe25519.c \
	src/security/sha256.c \
	src/security/sha512.c \
	src/kernel/log/klog.c
TEST_CAPYPKG_MAIN := $(BUILD)/tests/capypkg_main.c

.PHONY: test-capypkg
test-capypkg: $(TEST_CAPYPKG_BIN)
	@echo "Executando testes unitarios capypkg..."
	$(TEST_CAPYPKG_BIN)
	@echo "[ok] capypkg unit tests passed."

$(TEST_CAPYPKG_BIN): $(TEST_CAPYPKG_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	@printf '#include <stdint.h>\nuint64_t pit_ticks(void){static uint64_t t=0;return ++t;}\nint run_capypkg_tests(void);\nint main(void){return run_capypkg_tests();}\n' > $(TEST_CAPYPKG_MAIN)
	$(HOST_CC) $(HOST_CFLAGS) -DCAPYPKG_BOOTSTRAP_TESTS -o $@ $(TEST_CAPYPKG_SRCS) $(TEST_CAPYPKG_MAIN)

# Quick HTTP lifetime/header-parser regression target. This keeps the Wizard's
# stale-connection fix testable without rebuilding the full host aggregate.
TEST_HTTP_URL_BIN := $(BUILD)/tests/http_url_tests
TEST_HTTP_URL_SRCS := \
	tests/net/test_http_url.c \
	tests/stubs/stub_kmem.c \
	src/net/services/http/redirect_download.c \
	src/net/services/http/url_request_builder.c \
	src/net/services/http/prelude_headers_encoding.c

.PHONY: test-http-url
test-http-url: $(TEST_HTTP_URL_BIN)
	@echo "Executando regressao focada HTTP URL/lifetime..."
	$(TEST_HTTP_URL_BIN)

$(TEST_HTTP_URL_BIN): $(TEST_HTTP_URL_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -DCAPY_HTTP_URL_STANDALONE -o $@ $(TEST_HTTP_URL_SRCS)

TEST_TCP_THROUGHPUT_BIN := $(BUILD)/tests/tcp_throughput_tests
TEST_TCP_THROUGHPUT_SRCS := \
	tests/net/test_tcp_throughput.c \
	src/net/protocols/tcp.c

.PHONY: test-tcp-throughput
test-tcp-throughput: $(TEST_TCP_THROUGHPUT_BIN)
	@echo "Executando testes TCP ring/WSCALE/OOO..."
	$(TEST_TCP_THROUGHPUT_BIN)

$(TEST_TCP_THROUGHPUT_BIN): $(TEST_TCP_THROUGHPUT_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(TEST_TCP_THROUGHPUT_SRCS)

TEST_MUTEX_PRIO_BIN := $(BUILD)/tests/mutex_priority_tests
TEST_MUTEX_PRIO_SRCS := \
	tests/kernel/test_mutex_and_priority.c \
	tests/stubs/stub_kmem.c \
	src/kernel/spinlock.c \
	src/kernel/scheduler.c \
	src/kernel/task.c

.PHONY: test-mutex-priority
test-mutex-priority: $(TEST_MUTEX_PRIO_BIN)
	@echo "Executando testes mutex/semaforo e preempcao por prioridade..."
	$(TEST_MUTEX_PRIO_BIN)

$(TEST_MUTEX_PRIO_BIN): $(TEST_MUTEX_PRIO_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(TEST_MUTEX_PRIO_SRCS)

# Etapa 7 / Slice 7.3: focused host test for the CapyOS-side driver of the
# capy-browser-core static-render pipeline (HTML -> DOM -> CSS -> cascade ->
# layout -> display-list) + the pixel rasterizer (HTML -> pixels end-to-end).
# A SEPARATE binary (not the unit_tests aggregate) because the sibling's
# url_parse.c defines `capy_url_parse`, which collides with capylibc-net's
# same-named symbol present in the aggregate; this binary links the browser core
# WITHOUT capylibc-net, so there is no collision. Built only when the CapyBrowser
# graphical core sibling is present (CAPYBROWSER_CORE_AVAILABLE); `make test`
# runs it automatically in that case.
ifneq ($(strip $(CAPYBROWSER_CORE_AVAILABLE)),)
TEST_PIPELINE_BIN := $(BUILD)/tests/browser_pipeline_tests
TEST_PIPELINE_SRCS := \
	tests/userland/test_browser_pipeline.c \
	userland/bin/capybrowse/browser_pipeline.c \
	userland/bin/capybrowse/browser_render_pixel.c \
	userland/bin/capybrowse/browser_resources.c \
	src/gui/core/font8x8_data.c \
	$(CAPYBROWSER_DIR)/src/url/url_parse.c \
	$(CAPYBROWSER_DIR)/src/url/url_normalize.c \
	$(CAPYBROWSER_DIR)/src/url/origin.c \
	$(CAPYBROWSER_DIR)/src/text/html_entities.c \
	$(CAPYBROWSER_DIR)/src/text/html_tokenizer.c \
	$(CAPYBROWSER_DIR)/src/html/dom.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse_stream.c \
	$(CAPYBROWSER_DIR)/src/css/css_parse.c \
	$(CAPYBROWSER_DIR)/src/css/css_style.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_at.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_apply.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_match.c \
	$(CAPYBROWSER_DIR)/src/css/cascade.c \
	$(CAPYBROWSER_DIR)/src/layout/layout.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px_inline.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px_extra.c \
	$(CAPYBROWSER_DIR)/src/displaylist/display_list.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_lexer.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_bridge.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_vm.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_eval.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_builtins.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_canvas.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_canvas2d.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_expr.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_runtime.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_heap.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_env.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_regex.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib_extra.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib_es.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_dom.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_dom_call.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_webapi.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_modules.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_ce_shadow.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_worker.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_mod_run.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_edit.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_lexer.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_emit.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_stmt.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_ext.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_run.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_tokbuf.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_eval.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_eval_fn.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stmt.c \
	$(CAPYBROWSER_DIR)/src/page/page_render.c
TEST_PIPELINE_MAIN := $(BUILD)/tests/browser_pipeline_main.c
TEST_PIPELINE_INCLUDES := \
	-I$(CAPYBROWSER_DIR)/src/url -I$(CAPYBROWSER_DIR)/src/text \
	-I$(CAPYBROWSER_DIR)/src/html -I$(CAPYBROWSER_DIR)/src/css \
	-I$(CAPYBROWSER_DIR)/src/js \
	-I$(CAPYBROWSER_DIR)/src/layout -I$(CAPYBROWSER_DIR)/src/displaylist \
	-I$(CAPYBROWSER_DIR)/src/page \
	-Iuserland/bin/capybrowse
# Slice 7.4: when CapyCodecs is present, also link the image decode adapter +
# the codec TUs + tinf, and define CAPYOS_HAVE_CAPYCODECS_IMAGE so the test's
# image-decode / rasterize-with-image checks compile in.
ifneq ($(strip $(CAPYCODECS_IMAGE_AVAILABLE)),)
TEST_PIPELINE_SRCS += userland/bin/capybrowse/browser_image.c \
	$(CAPYCODECS_IMAGE_SRCS) $(TINF_IMAGE_SRCS)
TEST_PIPELINE_INCLUDES += $(CAPYCODECS_IMAGE_CFLAGS)
endif

.PHONY: test-browser-pipeline
test-browser-pipeline: $(TEST_PIPELINE_BIN)
	@echo "Executando testes do pipeline HTML->display-list (Slice 7.3)..."
	$(TEST_PIPELINE_BIN)
	@echo "[ok] browser-pipeline tests passed."

$(TEST_PIPELINE_BIN): $(TEST_PIPELINE_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	@printf '#include <stdint.h>\nint run_browser_pipeline_tests(void);\nint main(void){return run_browser_pipeline_tests();}\n' > $(TEST_PIPELINE_MAIN)
	$(HOST_CC) $(HOST_CFLAGS) $(TEST_PIPELINE_INCLUDES) -o $@ $(TEST_PIPELINE_SRCS) $(TEST_PIPELINE_MAIN)

TEST_BROWSER_JS_DOM_BIN := $(BUILD)/tests/browser_js_dom_tests
TEST_BROWSER_JS_DOM_SRCS := \
	tests/net/test_browser_js_dom.c \
	userland/bin/capybrowse/browser_pipeline.c \
	$(CAPYBROWSER_DIR)/src/url/url_parse.c \
	$(CAPYBROWSER_DIR)/src/url/url_normalize.c \
	$(CAPYBROWSER_DIR)/src/url/origin.c \
	$(CAPYBROWSER_DIR)/src/text/html_entities.c \
	$(CAPYBROWSER_DIR)/src/text/html_tokenizer.c \
	$(CAPYBROWSER_DIR)/src/html/dom.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse_stream.c \
	$(CAPYBROWSER_DIR)/src/css/css_parse.c \
	$(CAPYBROWSER_DIR)/src/css/css_style.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_at.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_apply.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_match.c \
	$(CAPYBROWSER_DIR)/src/css/cascade.c \
	$(CAPYBROWSER_DIR)/src/layout/layout.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px_inline.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px_extra.c \
	$(CAPYBROWSER_DIR)/src/displaylist/display_list.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_lexer.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_bridge.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_vm.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_eval.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_builtins.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_canvas.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_canvas2d.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_expr.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_runtime.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_heap.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_env.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_regex.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib_extra.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib_es.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_dom.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_dom_call.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_webapi.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_modules.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_ce_shadow.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_worker.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_mod_run.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_edit.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_lexer.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_emit.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_stmt.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_ext.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_run.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_tokbuf.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_eval.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_eval_fn.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stmt.c \
	$(CAPYBROWSER_DIR)/src/page/page_render.c

.PHONY: test-browser-js-dom
test-browser-js-dom: $(TEST_BROWSER_JS_DOM_BIN)
	@echo "Executando testes CapyJS sandbox + bridge DOM (Etapa 12)..."
	$(TEST_BROWSER_JS_DOM_BIN)

$(TEST_BROWSER_JS_DOM_BIN): $(TEST_BROWSER_JS_DOM_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) $(TEST_PIPELINE_INCLUDES) -o $@ $(TEST_BROWSER_JS_DOM_SRCS)

ifneq ($(strip $(CAPYCODECS_IMAGE_AVAILABLE)),)
ifneq ($(strip $(CAPYCODECS_VIDEO_AVAILABLE)),)
TEST_BROWSER_MEDIA_BIN := $(BUILD)/tests/browser_media_tests
TEST_BROWSER_MEDIA_SRCS := \
	tests/net/test_browser_media.c \
	userland/bin/capybrowse/browser_pipeline.c \
	userland/bin/capybrowse/browser_render_pixel.c \
	userland/bin/capybrowse/browser_image.c \
	userland/bin/capybrowse/browser_video.c \
	src/gui/core/font8x8_data.c \
	$(CAPYCODECS_IMAGE_SRCS) \
	$(TINF_IMAGE_SRCS) \
	$(CAPYCODECS_VIDEO_SRCS) \
	$(CAPYBROWSER_DIR)/src/url/url_parse.c \
	$(CAPYBROWSER_DIR)/src/url/url_normalize.c \
	$(CAPYBROWSER_DIR)/src/url/origin.c \
	$(CAPYBROWSER_DIR)/src/text/html_entities.c \
	$(CAPYBROWSER_DIR)/src/text/html_tokenizer.c \
	$(CAPYBROWSER_DIR)/src/html/dom.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse_stream.c \
	$(CAPYBROWSER_DIR)/src/css/css_parse.c \
	$(CAPYBROWSER_DIR)/src/css/css_style.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_at.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_apply.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_match.c \
	$(CAPYBROWSER_DIR)/src/css/cascade.c \
	$(CAPYBROWSER_DIR)/src/layout/layout.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px_inline.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px_extra.c \
	$(CAPYBROWSER_DIR)/src/displaylist/display_list.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_lexer.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_bridge.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_vm.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_eval.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_builtins.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_canvas.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_canvas2d.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_expr.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_runtime.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_heap.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_env.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_regex.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib_extra.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib_es.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_dom.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_dom_call.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_webapi.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_modules.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_ce_shadow.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_worker.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_mod_run.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_edit.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_lexer.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_emit.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_stmt.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_ext.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_run.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_tokbuf.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_eval.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_eval_fn.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stmt.c \
	$(CAPYBROWSER_DIR)/src/page/page_render.c

ifneq ($(strip $(CAPYCODECS_AAC_AVAILABLE)),)
TEST_BROWSER_MEDIA_SRCS += $(CAPYCODECS_AAC_SRCS)
endif
ifneq ($(strip $(CAPYCODECS_EXT_AUDIO_AVAILABLE)),)
TEST_BROWSER_MEDIA_SRCS += $(CAPYCODECS_EXT_AUDIO_SRCS)
endif

.PHONY: test-browser-media
test-browser-media: $(TEST_BROWSER_MEDIA_BIN)
	@echo "Executando testes rich media (GIF, WebP, data:image, video Y4M/GIF/session, AAC)..."
	$(TEST_BROWSER_MEDIA_BIN)

$(TEST_BROWSER_MEDIA_BIN): $(TEST_BROWSER_MEDIA_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) $(TEST_PIPELINE_INCLUDES) $(CAPYCODECS_VIDEO_CFLAGS) $(CAPYCODECS_AAC_CFLAGS) $(CAPYCODECS_EXT_AUDIO_CFLAGS) -o $@ $(TEST_BROWSER_MEDIA_SRCS)
endif
endif
endif

# Etapa 7: pure browser-shell state machines. Navigation is independent of the
# sibling core; toolbar/link hit-testing is compiled when display_list.h exists.
TEST_BROWSER_NAVIGATION_BIN := $(BUILD)/tests/browser_navigation_tests
TEST_BROWSER_NAVIGATION_SRCS := \
	tests/net/test_browser_navigation.c \
	userland/bin/capybrowse/browser_navigation.c

.PHONY: test-browser-navigation
test-browser-navigation: $(TEST_BROWSER_NAVIGATION_BIN)
	@echo "Executando testes do controlador de navegacao..."
	$(TEST_BROWSER_NAVIGATION_BIN)

$(TEST_BROWSER_NAVIGATION_BIN): $(TEST_BROWSER_NAVIGATION_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capybrowse -o $@ $(TEST_BROWSER_NAVIGATION_SRCS)

.PHONY: test-browser-security test-capylibc-net-http-client
TEST_BROWSER_SECURITY_BIN := $(BUILD)/tests/browser_security_tests
TEST_BROWSER_SECURITY_SRCS := \
	tests/net/test_browser_security_features.c \
	src/net/services/http/http_privacy.c \
	src/net/services/http/http_csp.c \
	userland/bin/capybrowse/browser_history.c \
	userland/bin/capybrowse/browser_downloads.c \
	userland/bin/capybrowse/browser_navigation.c \
	userland/lib/capylibc-net/capy_net_url.c \
	userland/lib/capylibc-net/capy_net_error.c

test-browser-security: $(TEST_BROWSER_SECURITY_BIN)
	@echo "Executando testes de seguranca anti-rastreamento, CSP, SSRF, historico e downloads..."
	$(TEST_BROWSER_SECURITY_BIN)

$(TEST_BROWSER_SECURITY_BIN): $(TEST_BROWSER_SECURITY_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capybrowse -o $@ $(TEST_BROWSER_SECURITY_SRCS)

TEST_CAPYLIBC_HTTP_CLIENT_BIN := $(BUILD)/tests/capylibc_net_http_client_tests
TEST_CAPYLIBC_HTTP_CLIENT_SRCS := \
	tests/userland/test_capylibc_net_http_client.c \
	userland/lib/capylibc-net/capy_net_http_pool.c \
	userland/lib/capylibc-net/capy_net_http2.c \
	userland/lib/capylibc-net/capy_net_http2_huffman.c \
	userland/lib/capylibc-net/capy_net_http2_client.c \
	userland/lib/capylibc-net/capy_net_http_transport.c \
	userland/lib/capylibc-net/capy_net_http_client.c \
	userland/lib/capylibc-net/capy_net_http.c \
	userland/lib/capylibc-net/capy_net_http_chunked.c \
	userland/lib/capylibc-net/capy_net_http_request.c \
	userland/lib/capylibc-net/capy_net_url.c \
	$(TINF_ALL_SRCS)

test-capylibc-net-http-client: $(TEST_CAPYLIBC_HTTP_CLIENT_BIN)
	@echo "Executando testes de HTTP/1.1 gzip, POST e download em streaming..."
	$(TEST_CAPYLIBC_HTTP_CLIENT_BIN)

$(TEST_CAPYLIBC_HTTP_CLIENT_BIN): $(TEST_CAPYLIBC_HTTP_CLIENT_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/lib/capylibc-net -o $@ $(TEST_CAPYLIBC_HTTP_CLIENT_SRCS)

.PHONY: test-browser-shell
test-browser-shell: test-browser-navigation test-browser-security test-capylibc-net-http-client

ifneq ($(strip $(CAPYBROWSER_CORE_AVAILABLE)),)
TEST_CAPYGFX_TOOLBAR_BIN := $(BUILD)/tests/capygfx_toolbar_tests
TEST_CAPYGFX_TOOLBAR_SRCS := \
	tests/userland/test_capygfx_toolbar.c \
	userland/bin/capygfx/toolbar.c \
	userland/bin/capygfx/toolbar_render.c \
	userland/bin/capybrowse/browser_navigation.c \
	src/gui/core/font8x8_data.c

.PHONY: test-capygfx-toolbar
test-capygfx-toolbar: $(TEST_CAPYGFX_TOOLBAR_BIN)
	@echo "Executando testes da toolbar grafica..."
	$(TEST_CAPYGFX_TOOLBAR_BIN)

$(TEST_CAPYGFX_TOOLBAR_BIN): $(TEST_CAPYGFX_TOOLBAR_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) $(CAPYBROWSER_CORE_CFLAGS) \
		-Iuserland/bin/capybrowse -Iuserland/bin/capygfx \
		-o $@ $(TEST_CAPYGFX_TOOLBAR_SRCS)

TEST_BROWSER_E2E_BIN := $(BUILD)/tests/browser_interactive_e2e_tests
TEST_BROWSER_E2E_CORE_SRCS := \
	tests/userland/test_browser_interactive_e2e.c \
	userland/bin/capygfx/browser_pages.c \
	userland/bin/capygfx/browser_ui_forms.c \
	userland/bin/capygfx/browser_app_runtime.c \
	userland/bin/capygfx/browser_app_modules.c \
	userland/bin/capygfx/browser_app_sandbox_idb.c \
	userland/bin/capygfx/browser_app_rt_storage.c \
	userland/bin/capygfx/browser_ime_clipboard.c \
	userland/bin/capygfx/browser_media.c \
	userland/bin/capygfx/browser_media_audio.c \
	userland/bin/capygfx/browser_media_stream.c \
	userland/bin/capygfx/browser_media_mse.c \
	userland/bin/capygfx/browser_svg.c \
	userland/bin/capybrowse/browser_iframe_sandbox.c \
	userland/bin/capybrowse/browser_indexeddb.c \
	userland/bin/capybrowse/browser_render_pixel.c \
	userland/bin/capybrowse/browser_resources.c \
	userland/bin/capybrowse/browser_navigation.c \
	userland/bin/capybrowse/browser_image.c \
	userland/bin/capybrowse/browser_video.c \
	$(CAPYCODECS_IMAGE_SRCS) \
	$(TINF_IMAGE_SRCS) \
	$(CAPYCODECS_VIDEO_SRCS) \
	$(CAPYCODECS_AAC_SRCS) \
	$(CAPYCODECS_EXT_AUDIO_SRCS) \
	src/gui/core/font8x8_data.c \
	$(CAPYBROWSER_DIR)/src/url/url_parse.c \
	$(CAPYBROWSER_DIR)/src/url/url_normalize.c \
	$(CAPYBROWSER_DIR)/src/url/origin.c \
	$(CAPYBROWSER_DIR)/src/text/html_entities.c \
	$(CAPYBROWSER_DIR)/src/text/html_tokenizer.c \
	$(CAPYBROWSER_DIR)/src/html/dom.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse_stream.c \
	$(CAPYBROWSER_DIR)/src/css/css_parse.c \
	$(CAPYBROWSER_DIR)/src/css/css_style.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_at.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_apply.c \
	$(CAPYBROWSER_DIR)/src/css/css_style_match.c \
	$(CAPYBROWSER_DIR)/src/css/cascade.c \
	$(CAPYBROWSER_DIR)/src/layout/layout.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px_inline.c \
	$(CAPYBROWSER_DIR)/src/layout/layout_px_extra.c \
	$(CAPYBROWSER_DIR)/src/displaylist/display_list.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_lexer.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_bridge.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_vm.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_eval.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_builtins.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_canvas.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_canvas2d.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_expr.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js_runtime.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_heap.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_env.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_regex.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib_extra.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stdlib_es.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_dom.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_dom_call.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_webapi.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_modules.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_ce_shadow.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_worker.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_mod_run.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_edit.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_lexer.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_emit.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_stmt.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_ext.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_bc_run.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_tokbuf.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_eval.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_eval_fn.c \
	$(CAPYBROWSER_DIR)/src/js/capy_js2_stmt.c \
	$(CAPYBROWSER_DIR)/src/page/page_render.c
TEST_BROWSER_E2E_NET_SRCS := \
	userland/bin/capybrowse/browser_fetch.c \
	userland/bin/capybrowse/browser_fetch_cors.c \
	userland/bin/capybrowse/page_budget.c \
	userland/bin/capybrowse/browser_history.c \
	userland/bin/capybrowse/browser_downloads.c \
	src/net/services/http/http_cache.c \
	src/net/services/http/http_cookies.c \
	src/net/services/http/http_session.c \
	src/net/services/http/http_fetch_policy.c \
	src/net/services/http/http_hsts.c \
	src/net/services/http/http_privacy.c \
	src/net/services/http/http_csp.c \
	userland/lib/capylibc-net/capy_net_url.c \
	userland/lib/capylibc-net/capy_net_error.c

.PHONY: test-browser-interactive-e2e
test-browser-interactive-e2e: $(TEST_BROWSER_E2E_BIN)
	@echo "Executando testes E2E interativos (start page, <video>, Canvas games, redirects)..."
	$(TEST_BROWSER_E2E_BIN)

$(TEST_BROWSER_E2E_BIN): $(TEST_BROWSER_E2E_CORE_SRCS) $(TEST_BROWSER_E2E_NET_SRCS) | $(BUILD)
	@mkdir -p $(BUILD)/tests/browser_e2e_objs
	@for f in $(TEST_BROWSER_E2E_CORE_SRCS); do \
		base=$$(basename "$$f" .c); \
		$(HOST_CC) $(HOST_CFLAGS) $(TEST_PIPELINE_INCLUDES) $(CAPYCODECS_IMAGE_CFLAGS) $(CAPYCODECS_VIDEO_CFLAGS) $(CAPYCODECS_AAC_CFLAGS) $(CAPYCODECS_EXT_AUDIO_CFLAGS) -Iuserland/bin/capygfx $(CAPYBROWSER_GFX_RENAME) -c "$$f" -o "$(BUILD)/tests/browser_e2e_objs/core_$${base}.o" || exit 1; \
	done
	@for f in $(TEST_BROWSER_E2E_NET_SRCS); do \
		base=$$(basename "$$f" .c); \
		$(HOST_CC) $(HOST_CFLAGS) -DCAPYOS_HTTP_CLIENT_EX -Iuserland/bin/capybrowse -c "$$f" -o "$(BUILD)/tests/browser_e2e_objs/net_$${base}.o" || exit 1; \
	done
	$(HOST_CC) -o $@ $(BUILD)/tests/browser_e2e_objs/*.o

test-browser-shell: test-capygfx-toolbar test-browser-interactive-e2e
endif

.PHONY: modules-index modules-index-signed verify-modules-index-assets
# modules-index: aggregate per-repo capypkg manifests (produced by
# `make package` in each sibling repository) into a single index file
# the CapyOS in-tree adapter consumes. Output:
#   build/capypkg/modules-index.txt
# Override --workspace if the sibling repos do not live under ../.
modules-index:
	@echo "Agregando manifests dos repositorios externos..."
	python3 tools/scripts/build_modules_index.py \
	  --output build/capypkg/modules-index.txt

# Production publisher gate. CAPYPKG_SIGNING_KEY is deliberately mandatory;
# private key material is never inferred from or copied into the repository.
modules-index-signed:
	@test -n "$(CAPYPKG_SIGNING_KEY)" || { echo "CAPYPKG_SIGNING_KEY is required" >&2; exit 2; }
	python3 tools/scripts/sign_modules_index.py \
	  --workspace "$(abspath ..)" \
	  --private-key "$(CAPYPKG_SIGNING_KEY)" \
	  --output build/capypkg/modules-index.txt

verify-modules-index-assets:
	@echo "Verificando todos os payloads referenciados pelo indice de modulos..."
	python3 tools/scripts/verify_modules_index_assets.py \
	  --index build/capypkg/modules-index.txt

.PHONY: sdk-check sdk-libcapyos sdk-package test-sdk-native-v1
sdk-check:
	$(HOST_CC) -std=c99 -Wall -Wextra -Werror -pedantic \
	  -Isdk/include -fsyntax-only sdk/samples/hello-package/main.c

SDK_BUILD_DIR := $(BUILD)/sdk
SDK_LIB_DIR := $(SDK_BUILD_DIR)/lib
SDK_DIST_DIR := $(SDK_BUILD_DIR)/dist
SDK_LIBCAPYOS := $(SDK_LIB_DIR)/libcapyos.a
SDK_CRT0 := $(SDK_LIB_DIR)/crt0.o

SDK_RUNTIME_OBJS := \
	$(CAPYLIBC_BUILD_DIR)/lib/capylibc/syscall_stubs.o \
	$(CAPYLIBC_STRING_OBJS) \
	$(SDK_BUILD_DIR)/obj/capyos_display_helpers.o \
	$(SDK_BUILD_DIR)/obj/capyos_bench.o

$(SDK_BUILD_DIR)/obj/%.o: sdk/src/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -Isdk/include $(DEPFLAGS64) -c $< -o $@

$(SDK_CRT0): $(CAPYLIBC_BUILD_DIR)/lib/capylibc/crt0.o
	@mkdir -p $(dir $@)
	cp $< $@

$(SDK_LIBCAPYOS): $(SDK_RUNTIME_OBJS)
	@mkdir -p $(dir $@)
	rm -f $@
	$(AR64) rcs $@ $(SDK_RUNTIME_OBJS)

sdk-libcapyos: $(SDK_CRT0) $(SDK_LIBCAPYOS)

sdk-package: sdk-libcapyos
	@mkdir -p $(SDK_DIST_DIR)
	tar --sort=name --mtime='UTC 2026-01-01' --owner=0 --group=0 --numeric-owner \
	  -cf $(SDK_DIST_DIR)/org.capyos.sdk.native-0.1.0-alpha.bin \
	  -C "$(CURDIR)/sdk" include bin samples \
	  -C "$(CURDIR)/$(SDK_BUILD_DIR)" lib
	@sha=$$(sha256sum $(SDK_DIST_DIR)/org.capyos.sdk.native-0.1.0-alpha.bin | awk '{print $$1}'); \
	sz=$$(stat -c%s $(SDK_DIST_DIR)/org.capyos.sdk.native-0.1.0-alpha.bin); \
	printf 'id=org.capyos.sdk.native\nversion=0.1.0-alpha\nabi=capyos-base-v3\npayload=org.capyos.sdk.native-0.1.0-alpha.bin\nsize=%s\nsha256=%s\n' "$$sz" "$$sha" \
	  > $(SDK_DIST_DIR)/org.capyos.sdk.native-0.1.0-alpha.manifest
	@echo "[ok] sdk-package -> $(SDK_DIST_DIR)/org.capyos.sdk.native-0.1.0-alpha.manifest"

test-sdk-native-v1: sdk-libcapyos sdk-package
	@mkdir -p $(SDK_BUILD_DIR)/tests $(SDK_BUILD_DIR)/samples $(SDK_BUILD_DIR)/pkg
	sdk/bin/capyos-sdk build sdk/samples/native-hello-app \
	  --cc $(CC64) --ld $(LD64) \
	  -o $(SDK_BUILD_DIR)/samples/native-hello-app.elf
	sdk/bin/capyos-sdk inspect $(SDK_BUILD_DIR)/samples/native-hello-app.elf >/dev/null
	sdk/bin/capyos-sdk package $(SDK_BUILD_DIR)/samples/native-hello-app.elf \
	  --manifest sdk/samples/native-hello-app/app.manifest \
	  -o $(SDK_BUILD_DIR)/pkg
	sdk/bin/capyos-sdk inspect $(SDK_BUILD_DIR)/pkg/org.capyos.samples.native_hello-0.1.0-alpha.manifest >/dev/null
	@printf '#include <unistd.h>\nint main(void){return 0;}\n' > $(SDK_BUILD_DIR)/tests/bad_linux.c
	@if sdk/bin/capyos-sdk build $(SDK_BUILD_DIR)/tests/bad_linux.c --cc $(CC64) --ld $(LD64) -o $(SDK_BUILD_DIR)/tests/bad_linux.elf 2>/dev/null; then \
	  echo "[FAIL] capyos-sdk accepted forbidden <unistd.h>"; exit 1; fi
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -DUNIT_TEST -Iinclude \
	  -ffunction-sections -fdata-sections -Wl,--gc-sections \
	  tests/userland/test_sdk_elf_validate.c src/kernel/elf_loader.c \
	  src/memory/vmm_protect_policy.c \
	  -o $(SDK_BUILD_DIR)/tests/sdk_elf_validate
	$(SDK_BUILD_DIR)/tests/sdk_elf_validate $(SDK_BUILD_DIR)/samples/native-hello-app.elf
	@echo "[ok] test-sdk-native-v1 passed"

.PHONY: capylang-bench-blobs capylang-elf test-capylang-host-v1
CAPYLANG_BENCH_BLOBS_H := $(BUILD_GEN)/capylang_bench_blobs.h
CAPYLANG_VM_SRCS := \
	userland/lib/capylang-vm/capylang_blake3.c \
	userland/lib/capylang-vm/capylang_bytecode.c \
	userland/lib/capylang-vm/capylang_vm_ops.c \
	userland/lib/capylang-vm/capylang_vm.c \
	userland/lib/capylang-vm/capylang_host_v1.c
CAPYLANG_VM_OBJS := \
	$(CAPYLIBC_BUILD_DIR)/lib/capylang-vm/capylang_blake3.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylang-vm/capylang_bytecode.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylang-vm/capylang_vm_ops.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylang-vm/capylang_vm.o \
	$(CAPYLIBC_BUILD_DIR)/lib/capylang-vm/capylang_host_v1.o
CAPYLANG_ELF := $(CAPYLIBC_BUILD_DIR)/bin/capylang/capylang.elf

$(CAPYLANG_BENCH_BLOBS_H): tools/scripts/gen_capylang_bench_blobs.py
	python3 tools/scripts/gen_capylang_bench_blobs.py \
	  --out-dir $(BUILD)/capylang \
	  --out-header $@

capylang-bench-blobs: $(CAPYLANG_BENCH_BLOBS_H)

$(CAPYLIBC_BUILD_DIR)/lib/capylang-vm/%.o: $(USERLAND_DIR)/lib/capylang-vm/%.c
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -DCAPYANG_DUMMY_UNUSED -DCAPYLANG_HOST_RING3_LIVE \
	  -Iuserland/lib/capylang-vm -Isdk/include $(DEPFLAGS64) -c $< -o $@

$(CAPYLIBC_BUILD_DIR)/bin/capylang/main.o: $(USERLAND_DIR)/bin/capylang/main.c $(CAPYLANG_BENCH_BLOBS_H)
	@mkdir -p $(dir $@)
	$(CC64) $(USERLAND_CFLAGS) $(EXTRA_USERLAND_CFLAGS) -DCAPYLANG_HOST_RING3_LIVE \
	  -Iuserland/lib/capylang-vm -Isdk/include -I$(BUILD_GEN) $(DEPFLAGS64) -c $< -o $@

$(CAPYLANG_ELF): $(CAPYLANG_BENCH_BLOBS_H) sdk-libcapyos $(CAPYLANG_VM_OBJS) $(CAPYLIBC_BUILD_DIR)/bin/capylang/main.o
	@mkdir -p $(dir $@)
	$(LD64) -nostdlib -static -z noexecstack -e _start -o $@ \
	  $(SDK_CRT0) $(CAPYLIBC_BUILD_DIR)/bin/capylang/main.o $(CAPYLANG_VM_OBJS) $(SDK_LIBCAPYOS)
	sdk/bin/capyos-sdk inspect $@ >/dev/null

capylang-elf: $(CAPYLANG_ELF)

test-capylang-host-v1: $(CAPYLANG_BENCH_BLOBS_H)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -DUNIT_TEST \
	  -Iuserland/include -Iuserland/lib/capylang-vm -Isdk/include -Iinclude -I$(BUILD_GEN) \
	  tests/userland/test_capylang_host_v1.c $(CAPYLANG_VM_SRCS) \
	  -o $(BUILD)/tests/capylang_host_v1
	$(BUILD)/tests/capylang_host_v1

.PHONY: local-modules-index
local-modules-index:
	@echo "Gerando indice local de modulos para ISO de laboratorio..."
	python3 tools/scripts/build_local_capypkg_bundle.py \
	  --workspace "$(LOCAL_MODULES_WORKSPACE)" \
	  --repos $(LOCAL_MODULES_REPOS) \
	  --base-url "$(CAPYPKG_LOCAL_BUNDLE_BASE_URL)" \
	  --output-index "$(CAPYPKG_LOCAL_INDEX)"

.PHONY: local-modules-bundle force-local-modules-bundle
local-modules-bundle: $(CAPYPKG_LOCAL_BUNDLE_STAMP)

force-local-modules-bundle:

$(CAPYPKG_LOCAL_BUNDLE_STAMP): force-local-modules-bundle tools/scripts/build_local_capypkg_bundle.py | $(BUILD) $(BUILD_GEN)
	@echo "Gerando bundle C local de modulos para ISO de laboratorio..."
	python3 tools/scripts/build_local_capypkg_bundle.py \
	  --workspace "$(LOCAL_MODULES_WORKSPACE)" \
	  --repos $(LOCAL_MODULES_REPOS) \
	  --base-url "$(CAPYPKG_LOCAL_BUNDLE_BASE_URL)" \
	  --output-index "$(CAPYPKG_LOCAL_INDEX)" \
	  --output-c "$(CAPYPKG_LOCAL_BUNDLE_C)" \
	  --output-h "$(CAPYPKG_LOCAL_BUNDLE_H)"
	@touch "$@"

$(CAPYPKG_LOCAL_BUNDLE_C) $(CAPYPKG_LOCAL_BUNDLE_H): $(CAPYPKG_LOCAL_BUNDLE_STAMP)
	@test -f "$@"

$(BUILD)/x86_64/generated/capypkg_local_bundle_data.o: $(CAPYPKG_LOCAL_BUNDLE_STAMP) $(CAPYPKG_LOCAL_BUNDLE_C) $(CAPYPKG_LOCAL_BUNDLE_H)

.PHONY: smoke-x64-iso-local-modules
# Dev gate: clean build of the local-bundle lab ISO + a first-boot FULL
# install smoke that MUST install the embedded modules end-to-end with no
# DNS, no network and no signer. Requires the sibling repos packaged under
# $(LOCAL_MODULES_WORKSPACE) (each `make package`). VMware remains the
# official acceptance platform; this is local dev feedback.
smoke-x64-iso-local-modules:
	$(MAKE) clean
	$(MAKE) iso-uefi-local-modules TOOLCHAIN64="$(TOOLCHAIN64)" \
	  LOCAL_MODULES_WORKSPACE="$(LOCAL_MODULES_WORKSPACE)" \
	  LOCAL_MODULES_REPOS="$(LOCAL_MODULES_REPOS)"
	python3 tools/scripts/smoke_x64_iso_install.py --module-profile full --require-module-install --require-desktop-after-login $(SMOKE_X64_ISO_ARGS)
	@if grep -q "Desktop module not installed" build/ci/smoke_x64_iso_install.boot1.debugcon.log; then \
	  echo "[FAIL] local-bundle modules did not install (FULL profile)"; exit 1; fi
	@echo "[ok] local-bundle FULL module install validated"

.PHONY: iso-uefi-local-modules
iso-uefi-local-modules:
	$(MAKE) local-modules-bundle \
	  LOCAL_MODULES_WORKSPACE="$(LOCAL_MODULES_WORKSPACE)" \
	  LOCAL_MODULES_REPOS="$(LOCAL_MODULES_REPOS)" \
	  CAPYPKG_LOCAL_BUNDLE_BASE_URL="$(CAPYPKG_LOCAL_BUNDLE_BASE_URL)"
	$(MAKE) all64 iso-uefi \
	  CAPYOS_LOCAL_MODULES=1 \
	  LOCAL_MODULES_WORKSPACE="$(LOCAL_MODULES_WORKSPACE)" \
	  LOCAL_MODULES_REPOS="$(LOCAL_MODULES_REPOS)" \
	  CAPYPKG_LOCAL_BUNDLE_BASE_URL="$(CAPYPKG_LOCAL_BUNDLE_BASE_URL)" \
	  TOOLCHAIN64="$(TOOLCHAIN64)"

.PHONY: layout-audit
layout-audit:
	@echo "Auditando organizacao de codigo..."
	python3 tools/scripts/audit_source_layout.py --strict

.PHONY: layout-audit-report
layout-audit-report:
	@echo "Gerando relatorio de organizacao de codigo..."
	python3 tools/scripts/audit_source_layout.py

.PHONY: version-audit
version-audit:
	@echo "Auditando manifesto de versao..."
	python3 tools/scripts/audit_version_manifest.py

.PHONY: bump-alpha
# Deterministic alpha version bump (tools/scripts/bump_alpha.py) + self-check.
# Updates VERSION.yaml/version.h/README/STATUS + scaffolds the release note
# from docs/releases/_template.md, then runs version-audit.
#   make bump-alpha TO=283 SUMMARY="resumo de uma linha"
#   make bump-alpha TO=283 SUMMARY="..." BUMP_ALPHA_ARGS=--dry-run
bump-alpha:
	@if [ -z "$(TO)" ]; then echo "[err] informe TO=<numero alpha> (ex: make bump-alpha TO=283 SUMMARY=resumo)"; exit 2; fi
	@if [ -z "$(SUMMARY)$(SUMMARY_FILE)" ]; then echo "[err] informe SUMMARY=... ou SUMMARY_FILE=<path>"; exit 2; fi
	python3 tools/scripts/bump_alpha.py --to $(TO) $(if $(SUMMARY_FILE),--summary-file $(SUMMARY_FILE),--summary "$(SUMMARY)") $(if $(DATE),--date $(DATE),) $(BUMP_ALPHA_ARGS)
	$(MAKE) version-audit

.PHONY: boot-perf-baseline-selftest
boot-perf-baseline-selftest:
	@echo "Validando parser de baseline de boot..."
	python3 tools/scripts/check_boot_perf_baseline.py --self-test

.PHONY: boot-perf-baseline
boot-perf-baseline:
	@if [ -z "$(BOOT_PERF_LOG)" ]; then echo "Usage: make boot-perf-baseline BOOT_PERF_LOG=build/ci/smoke_x64_cli.boot2.log"; exit 2; fi
	python3 tools/scripts/check_boot_perf_baseline.py --log "$(BOOT_PERF_LOG)" $(BOOT_PERF_BASELINE_ARGS)

.PHONY: check-toolchain
check-toolchain:
	@echo "Verificando dependencias do toolchain..."
	@which $(CC64) >/dev/null 2>&1 || (echo "[err] $(CC64) nao encontrado"; exit 1)
	@which $(LD64) >/dev/null 2>&1 || (echo "[err] $(LD64) nao encontrado"; exit 1)
	@which $(OBJCOPY64) >/dev/null 2>&1 || (echo "[err] $(OBJCOPY64) nao encontrado"; exit 1)
	@which xorriso >/dev/null 2>&1 || (echo "[err] xorriso nao encontrado (necessario para iso-uefi)"; exit 1)
	@echo "[ok] Todas as dependencias encontradas."

.PHONY: release-check
.PHONY: verify-update-payload-budget test-update-payload-budget
.PHONY: test-update-payload-cache
test-update-payload-cache:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -Werror tests/services/test_update_payload_cache.c src/services/update_payload_cache.c -o $(BUILD)/tests/update_payload_cache
	$(BUILD)/tests/update_payload_cache

test: test-update-payload-cache

.PHONY: test-update-agent
$(TEST_BIN): tests/services/update_agent_fixture.h include/services/update_payload_cache.h include/core/runtime_version.h
test-update-agent:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -Werror \
	  tests/services/update_agent_main.c tests/services/test_update_agent.c \
	  tests/services/test_update_agent_migration.c \
	  tests/auth/test_audit_events.c \
	  tests/services/test_update_transact.c src/services/update_agent.c \
	  src/services/update_agent_parse.c src/services/update_agent_apply.c \
	  src/services/update_agent_prepare.c src/services/update_agent_transact.c \
	  src/services/update_payload_cache.c src/boot/boot_slot.c \
	  src/boot/boot_slot_authorization.c src/boot/boot_slot_lifecycle.c \
	  src/boot/boot_slot_operations.c src/boot/boot_slot_status.c \
	  src/boot/boot_slot_store.c src/security/sha256.c src/kernel/log/klog.c \
	  src/security/ed25519.c src/security/ed25519_group.c \
	  src/security/ed25519_encode.c src/security/ed25519_scalar.c \
	  src/security/fe25519.c src/security/sha512.c \
	  -o $(BUILD)/tests/update_agent
	$(BUILD)/tests/update_agent
.PHONY: offline-recovery-host test-offline-recovery
OFFLINE_RECOVERY_SOURCES = src/boot/boot_slot.c src/boot/boot_slot_authorization.c \
  src/boot/boot_slot_lifecycle.c src/boot/boot_slot_operations.c \
  src/boot/boot_slot_status.c src/boot/boot_slot_store.c src/boot/gpt_identity.c \
  src/security/sha256.c
offline-recovery-host:
	@mkdir -p $(BUILD)
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -DCAPYOS_UEFI_LOADER -Iinclude \
	  tools/host/src/offline_recovery_slot.c $(OFFLINE_RECOVERY_SOURCES) \
	  -o $(BUILD)/offline-recovery-slot
test-offline-recovery: offline-recovery-host
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -DCAPYOS_UEFI_LOADER -Iinclude \
	  tools/host/tests/offline_recovery_fixture.c $(OFFLINE_RECOVERY_SOURCES) \
	  -o $(BUILD)/offline-recovery-fixture
	python3 tools/scripts/test_offline_recovery.py
test: test-offline-recovery
verify-update-payload-budget:
	python3 tools/scripts/verify_update_payload_budget.py --payload $(CAPYOS_ELF64)

# Separate output tree: never replace the full installer kernel with the bridge.
MIGRATION_BRIDGE_BUILD ?= $(BUILD)/migration-bridge
.PHONY: migration-bridge
migration-bridge:
	python3 tools/scripts/migration_bridge_policy.py --require-bridge
	@if [ -n "$(CAPYOS_UPDATE_LAB_TRUST_KEY_HEX)" ] || [ -n "$(CAPYOS_UPDATE_LAB_MANIFEST_URL)" ]; then echo "[err] production migration bridge forbids lab trust overrides"; exit 2; fi
	$(MAKE) all64 BUILD="$(MIGRATION_BRIDGE_BUILD)" TOOLCHAIN64=$(TOOLCHAIN64) \
		EXTRA_CFLAGS64='-DCAPYOS_MIGRATION_BRIDGE' CAPYAI_FG_BUNDLE_BASE=
	$(OBJCOPY64) --strip-all "$(MIGRATION_BRIDGE_BUILD)/capyos64.bin" \
		"$(MIGRATION_BRIDGE_BUILD)/capyos-bridge64.bin"
	python3 tools/scripts/verify_update_payload_budget.py \
		--payload "$(MIGRATION_BRIDGE_BUILD)/capyos-bridge64.bin" --legacy-cache
	@if strings "$(MIGRATION_BRIDGE_BUILD)/capyos-bridge64.bin" | grep -Fq '[lab] update trust anchor overridden'; then echo "[err] migration bridge contains a lab trust override"; exit 2; fi

test-update-payload-budget:
	python3 tools/scripts/test_update_payload_budget.py
	python3 tools/scripts/test_installed_artifact_bundle.py
	python3 tools/scripts/test_migration_bridge_contract.py
	python3 tools/scripts/test_migration_evidence.py
	python3 tools/scripts/test_migration_bridge_policy.py

test: test-update-payload-budget

release-check:
	@echo "Executando gates de release robusta..."
	@if [ "$(CAPYOS_LOCAL_MODULES)" = "1" ]; then echo "[err] CAPYOS_LOCAL_MODULES=1 e lab-only; release-check deve usar artefatos oficiais remotos."; exit 2; fi
	$(MAKE) check-toolchain TOOLCHAIN64=elf
	$(MAKE) test
	$(MAKE) layout-audit
	$(MAKE) version-audit
	$(MAKE) boot-perf-baseline-selftest
	$(MAKE) verify-release-signature-selftest
	$(MAKE) smoke-marker-policy-selftest
	$(MAKE) update-ab-selftest
	$(MAKE) all64 TOOLCHAIN64=elf
	$(MAKE) verify-update-payload-budget TOOLCHAIN64=elf
	$(MAKE) iso-uefi TOOLCHAIN64=elf
	$(MAKE) verify-release-checksums TOOLCHAIN64=elf
	@if strings $(CAPYOS_ELF64) | grep -Fq '[lab] update trust anchor overridden'; then \
		echo "[err] release kernel carries a lab update trust anchor"; exit 2; \
	fi
	@echo "[ok] Gates de release robusta passaram."

smoke-x64-cli: all64 iso-uefi manifest64
	@echo "Executando smoke test x64 (first-boot + login + persistencia)..."
	python3 tools/scripts/smoke_x64_cli.py $(SMOKE_X64_CLI_ARGS)

smoke-x64-boot-perf: all64 iso-uefi manifest64
	@echo "Executando smoke test x64 de performance de boot..."
	python3 tools/scripts/smoke_x64_cli.py --boot-perf-only --log build/ci/smoke_x64_boot_perf.log --disk build/ci/smoke_x64_boot_perf.img $(SMOKE_X64_BOOT_PERF_ARGS)

smoke-x64-vmware-dhcp: all64 iso-uefi manifest64
	@echo "Executando smoke test VMware+E1000 DHCP..."
	python3 tools/scripts/smoke_x64_vmware.py $(SMOKE_X64_VMWARE_ARGS)

smoke-x64-vmware-gui-session: all64 iso-uefi manifest64
	@echo "Executando smoke test VMware+E1000 gui-session..."
	python3 tools/scripts/smoke_x64_vmware.py \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] gui-session ready" \
		$(SMOKE_X64_VMWARE_ARGS)

smoke-x64-vmware-mouse-events: all64 iso-uefi manifest64
	@echo "Executando smoke test VMware+E1000 mouse-events..."
	python3 tools/scripts/smoke_x64_vmware.py \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] gui-session ready" \
		--marker "[smoke] mouse-events ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Etapa 3 — Slice 3D external validation gate.
# Boots the official VMware+UEFI+E1000 VM with a virtual USB HID
# keyboard attached, expects the operator (or release CI) to send at
# least one keystroke into the guest, and verifies that the kernel's
# USB stack delivered the keystroke end-to-end through the configured
# interrupt endpoint. The marker is emitted by
# src/drivers/usb/usb_hid_smoke_io.c after kbd_buffer_push has accepted
# at least one ASCII character from a USB_DEV_CONFIGURED HID keyboard.
# Required reading before invoking this gate:
# docs/operations/etapa-3-external-validation-playbook.md.
smoke-x64-vmware-usb-hid-keyboard: all64 iso-uefi manifest64
	@echo "Executando smoke test VMware+E1000 usb-hid-keyboard..."
	python3 tools/scripts/smoke_x64_vmware.py \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] usb-hid-keyboard ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Etapa 3 — Slice 3E.5 external validation gate.
# Boots the official VMware+UEFI+E1000 VM with storage (AHCI or NVMe
# depending on the operator's profile.ini) and validates that the
# unified block I/O stack delivers at least one successful read or
# write before timeout. The marker is emitted by
# src/drivers/storage/storage_smoke_io.c the first time an
# ahci_read_block_ex / ahci_write_block_ex / nvme_block_read_ex /
# nvme_block_write_ex returns BLOCK_IO_OK (see Slice 3E.4).
# Required reading before invoking this gate:
# docs/operations/etapa-3-slice-3e-validation-playbook.md.
smoke-x64-vmware-storage-resilience: all64 iso-uefi manifest64
	@echo "Executando smoke test VMware+E1000 storage-resilience..."
	python3 tools/scripts/smoke_x64_vmware.py \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] storage-stack ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Etapa 4 — Fase C external validation gate.
# Boots the official VMware+UEFI+E1000 VM and validates that the
# scheduler has dispatched each of three observed task IDs at least
# twice. Builds with CAPYOS_SCHEDULER_FAIRNESS_SMOKE so the first
# adopted scheduler runtime creates two yield-only helper tasks; the
# marker is emitted by src/kernel/scheduler_smoke_io.c through the
# scheduler switch path.
# Required reading before invoking this gate:
# docs/operations/etapa-4-external-validation-playbook.md.
smoke-x64-vmware-scheduler-fairness:
	@echo "Executando smoke test VMware+E1000 scheduler-fairness..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full EXTRA_CFLAGS64='-DCAPYOS_SCHEDULER_FAIRNESS_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] storage-stack ready" \
		--marker "[smoke] gui-session ready" \
		--marker "[smoke] scheduler-fairness ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Etapa 4 — Fase D external validation gate.
# Boots the official VMware+UEFI+E1000 VM and validates that the
# compositor observed partial dirty-rect rendering, not only full
# redraws. The gate latches after two partial frames so the marker
# lands after the GUI session has settled.
# Required reading before invoking this gate:
# docs/operations/etapa-4-external-validation-playbook.md.
smoke-x64-vmware-compositor-damage-track: all64 iso-uefi manifest64
	@echo "Executando smoke test VMware+E1000 compositor-damage-track..."
	python3 tools/scripts/smoke_x64_vmware.py \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] gui-session ready" \
		--marker "[smoke] compositor-damage-track ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Etapa 4 — Fase E external validation gate.
# Boots the official VMware+UEFI+E1000 VM and validates that the
# kernel survives an observed fault-killed process exit. Builds with
# CAPYOS_THREAD_CRASH_SURVIVES_SMOKE so the scheduler runtime spawns
# a one-shot helper that feeds the exit latch with code = 128 + 14
# (POSIX death-by-signal for x86_64 page fault). Subsequent scheduler
# ticks drive the tick latch; the marker is emitted by
# src/kernel/thread_crash_smoke_io.c after THREAD_CRASH_SMOKE_REQUIRED_
# TICKS_AFTER_CRASH ticks elapse without the kernel rebooting.
# Required reading before invoking this gate:
# docs/operations/etapa-4-external-validation-playbook.md.
smoke-x64-vmware-thread-crash-survives:
	@echo "Executando smoke test VMware+E1000 thread-crash-survives..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full EXTRA_CFLAGS64='-DCAPYOS_THREAD_CRASH_SURVIVES_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] gui-session ready" \
		--marker "[smoke] thread-crash-survives ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Etapa 4 — aggregate external validation gate (alpha.260).
# Builds a single ISO with all Etapa 4 smoke flags enabled at once
# and validates all four markers (DHCP -> gui-session ->
# scheduler-fairness -> compositor-damage-track -> thread-crash-survives)
# in a single VMware boot. This is the recommended Fase F gate
# because it avoids the four sequential clean+build cycles that the
# per-phase targets do; the per-phase targets remain for isolated
# triage when one marker fails.
#
# Notes:
#   - Both `CAPYOS_SCHEDULER_FAIRNESS_SMOKE` and
#     `CAPYOS_THREAD_CRASH_SURVIVES_SMOKE` need to be set so the
#     scheduler runtime spawns BOTH helper task families on boot.
#     The compositor-damage-track latch is always live (no flag
#     needed), so its marker fires whenever the GUI renders two
#     partial frames during the boot sequence.
#   - The harness `tools/scripts/smoke_x64_vmware.py` validates each
#     marker via `smoke_marker_policy.markers_in_order` which is
#     STRICT in the given order: marker N must appear in the serial
#     log AFTER marker N-1. The order below mirrors the canonical
#     per-Fase targets (DHCP -> gui-session -> Fase C -> Fase D ->
#     Fase E). If a real boot consistently produces a different
#     order among the three Fase C/D/E markers, reorder the
#     --marker lines below to match what the operator observes;
#     each marker is emitted exactly once per boot by design, so
#     the order is deterministic for a given build.
#
# Required reading before invoking this gate:
# docs/operations/etapa-4-external-validation-playbook.md.
smoke-x64-vmware-etapa-4:
	@echo "Executando smoke test VMware+E1000 etapa-4 aggregate..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full \
		EXTRA_CFLAGS64='-DCAPYOS_SCHEDULER_FAIRNESS_SMOKE -DCAPYOS_THREAD_CRASH_SURVIVES_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] gui-session ready" \
		--marker "[smoke] scheduler-fairness ready" \
		--marker "[smoke] compositor-damage-track ready" \
		--marker "[smoke] thread-crash-survives ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Etapa 5 / Slice 5.6 external validation gate — userland TLS handshake.
# Builds the real userland TLS path (CAPYOS_TLS_USERLAND_HANDSHAKE=1) and
# embeds + boots the tls_smoke ring-3 program (CAPYOS_TLS_HANDSHAKE_SMOKE:
# blob in the image + kernel-side registration/boot hook + process_exit
# latch). The program does a valid HTTPS GET (must succeed) and a bad-cert
# GET (must fail closed), then exits 0 iff BOTH hold. The kernel latch
# (process_exit, gated) emits the single COM1 marker "[smoke] tls-handshake
# ready" on that exit-0 — ring-3 stdout would land on 0xE9 (not COM1), so the
# exit code is the authoritative VMware signal.
# Requires a controlled HTTPS server reachable from the VM; point the
# endpoints at it via EXTRA_USERLAND_CFLAGS, e.g.:
#   EXTRA_USERLAND_CFLAGS='-DCAPYOS_TLS_SMOKE_URL=\"https://lab/\" \
#                          -DCAPYOS_TLS_SMOKE_BADCERT_URL=\"https://bad.lab/\"'
# Required reading before invoking this gate:
# docs/operations/etapa-5-external-validation-playbook.md.
smoke-x64-vmware-tls-handshake:
	@echo "Executando smoke test VMware+E1000 tls-handshake..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full \
		CAPYOS_TLS_USERLAND_HANDSHAKE=1 \
		CAPYOS_TLS_HANDSHAKE_SMOKE=1 \
		EXTRA_CFLAGS64='-DCAPYOS_TLS_HANDSHAKE_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] tls-handshake ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Etapa 6 / Slice 6.4 external validation gate — CapyBrowse Text.
# Builds the real userland TLS path (CAPYOS_TLS_USERLAND_HANDSHAKE=1, the
# default) and embeds + boots the capybrowse ring-3 program
# (CAPYOS_CAPYBROWSE_SMOKE: blob in the image + kernel-side registration/boot
# hook + process_exit latch). The program fetches a controlled URL over HTTPS,
# runs the published capy-browser-core HTML-to-text, formats + prints the page,
# then exits 0 on success. The kernel latch (process_exit, gated) emits the
# single COM1 marker "[smoke] capybrowse-text ready" on that exit-0 — ring-3
# stdout would land on 0xE9 (not COM1), so the exit code is the authoritative
# VMware signal. Requires the ../CapyBrowser sibling (text core) and a
# controlled HTTP/HTTPS server reachable from the VM; point the endpoint via
# EXTRA_USERLAND_CFLAGS, e.g.:
#   EXTRA_USERLAND_CFLAGS='-DCAPYOS_CAPYBROWSE_URL=\"https://lab/\"'
.PHONY: smoke-x64-vmware-capybrowse-text
smoke-x64-vmware-capybrowse-text:
	@echo "Executando smoke test VMware+E1000 capybrowse-text..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full \
		CAPYOS_TLS_USERLAND_HANDSHAKE=1 \
		CAPYOS_CAPYBROWSE_SMOKE=1 \
		EXTRA_CFLAGS64='-DCAPYOS_CAPYBROWSE_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] capybrowse-text ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Local QEMU+OVMF mirror of smoke-x64-vmware-capybrowse-text (development
# feedback only; VMware + UEFI + E1000 stays the official release-acceptance
# gate, see docs/operations/etapa-6-external-validation-playbook.md). Same
# kernel build flags; boots the provisioned disk under QEMU with an E1000
# user-net NIC (SLIRP DHCP + outbound NAT) and asserts the two COM1 markers in
# order. Needs outbound network reachability from the QEMU host; the default
# endpoint is https://example.com/, override the kernel build via
# EXTRA_USERLAND_CFLAGS='-DCAPYOS_CAPYBROWSE_URL=\"https://lab/\"' for a
# controlled server. Unblocked by alpha.267 (ring-3 userland exec CR3 fix).
.PHONY: smoke-x64-qemu-capybrowse-text
smoke-x64-qemu-capybrowse-text:
	@echo "Executando smoke test QEMU+E1000 capybrowse-text (dev feedback)..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_TLS_USERLAND_HANDSHAKE=1 CAPYOS_CAPYBROWSE_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_CAPYBROWSE_SMOKE' EXTRA_USERLAND_CFLAGS='-DCAPYOS_CAPYBROWSE_URL=\"http://10.0.2.2:18080/\"'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_capybrowse.py $(SMOKE_X64_QEMU_CAPYBROWSE_ARGS)

# Etapa 7 / Slice 7.5 external validation gate — browser-multifetch.
# Builds the real userland TLS path (CAPYOS_TLS_USERLAND_HANDSHAKE=1, the
# default) and embeds + boots the capymultifetch ring-3 program
# (CAPYOS_MULTIFETCH_SMOKE: blob in the image + kernel-side registration/boot
# hook + process_exit latch). The program fetches a controlled cacheable URL
# TWICE through the same persistent browser_fetch_ctx and exits 0 iff the 2nd
# visit was served from the cache with no 2nd network transport call. The
# kernel latch (process_exit, gated) emits the single COM1 marker
# "[smoke] browser-multifetch ready" on that exit-0 — ring-3 stdout would land
# on 0xE9 (not COM1), so the exit code is the authoritative VMware signal.
# Requires a controlled, CACHEABLE (Cache-Control: max-age) HTTP/HTTPS server
# reachable from the VM; point the endpoint via EXTRA_USERLAND_CFLAGS, e.g.:
#   EXTRA_USERLAND_CFLAGS='-DCAPYMULTIFETCH_URL=\"https://lab/cacheable\"'
.PHONY: smoke-x64-vmware-browser-multifetch
smoke-x64-vmware-browser-multifetch:
	@echo "Executando smoke test VMware+E1000 browser-multifetch..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full \
		CAPYOS_TLS_USERLAND_HANDSHAKE=1 \
		CAPYOS_MULTIFETCH_SMOKE=1 \
		EXTRA_CFLAGS64='-DCAPYOS_MULTIFETCH_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" \
		--marker "[net] DHCP: lease acquired." \
		--marker "[smoke] browser-multifetch ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Local QEMU+OVMF mirror of smoke-x64-vmware-browser-multifetch (development
# feedback only; VMware + UEFI + E1000 stays the official release-acceptance
# gate). Hermetic: the smoke script serves a local CACHEABLE page on the QEMU
# host and the kernel build hard-codes CAPYMULTIFETCH_URL at the SLIRP gateway
# over plain HTTP (mirrors the capybrowse-text QEMU smoke; see
# capymultifetch/main.c for why HTTPS-first is deliberately not exercised
# here). No outbound network reachability required.
.PHONY: smoke-x64-qemu-browser-multifetch
smoke-x64-qemu-browser-multifetch:
	@echo "Executando smoke test QEMU+E1000 browser-multifetch (dev feedback)..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_TLS_USERLAND_HANDSHAKE=1 CAPYOS_MULTIFETCH_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_MULTIFETCH_SMOKE' EXTRA_USERLAND_CFLAGS='-DCAPYMULTIFETCH_URL=\"http://10.0.2.2:18081/\"'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_browser_multifetch.py $(SMOKE_X64_QEMU_BROWSER_MULTIFETCH_ARGS)

.PHONY: smoke-x64-qemu-apps-basic-roundtrip
# Local QEMU+OVMF mirror of smoke-x64-vmware-apps-basic-roundtrip (dev
# feedback / CI pre-flight; VMware + UEFI + E1000 stays the official
# release-acceptance gate). The gated in-kernel orchestrator emits the
# marker pre-login, so no network is needed. REQUIRED_APPS=7 must match
# CapyUI's apps_smoke_roundtrip_total().
smoke-x64-qemu-apps-basic-roundtrip:
	@echo "Executando smoke QEMU apps-basic-roundtrip (dev feedback / CI pre-flight)..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_APPS_ROUNDTRIP_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_APPS_ROUNDTRIP_SMOKE -DAPPS_ROUNDTRIP_SMOKE_REQUIRED_APPS=7'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_marker.py --marker "[smoke] apps-basic-roundtrip ready" --timeout 300 --log build/ci/smoke_x64_qemu_apps_roundtrip.log $(SMOKE_X64_QEMU_MARKER_ARGS)

.PHONY: smoke-x64-qemu-capygfx
# Etapa 7 / Slice 7.2.2 dev/CI QEMU mirror of the (mapped) VMware gate
# smoke-x64-vmware-browser-graphical. Boots directly into the ring-3 /bin/capygfx
# app under CAPYOS_GFX_SMOKE; the kernel inits the compositor over the boot
# framebuffer + installs the gfx backend, the app exercises the 6 graphical
# syscalls (window create/fill/blit/present/poll) against the real compositor
# and exits 0, and process_exit latches "[smoke] capygfx ready" on COM1. No
# network needed. VMware + UEFI + E1000 stays the official release gate.
smoke-x64-qemu-capygfx:
	@echo "Executando smoke QEMU capygfx (dev feedback / CI pre-flight)..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_GFX_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_GFX_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_marker.py --marker "[smoke] capygfx ready" --timeout 300 --log build/ci/smoke_x64_qemu_capygfx.log $(SMOKE_X64_QEMU_MARKER_ARGS)

.PHONY: smoke-x64-vmware-browser-graphical
# Etapa 7 / Slice 7.2.2 OFFICIAL release-acceptance gate (VMware + UEFI + E1000).
# Same image as smoke-x64-qemu-capygfx; the VMware harness reads COM1 and must
# observe "[smoke] capygfx ready". COMO TESTAR (ao reabilitar a validacao
# VMware): build sob CAPYOS_GFX_SMOKE, boote a ISO em VMware + UEFI + E1000,
# confirme a janela composta na tela + o marker COM1. PULADO neste ciclo
# (sustentado por smoke-x64-qemu-capygfx); QEMU = feedback de dev, VMware =
# plataforma de aceite oficial. Quando a Slice 7.3 (desktop interativo) ligar o
# loop do compositor, este gate tambem confirma o render visual ao vivo.
smoke-x64-vmware-browser-graphical:
	@echo "Executando smoke test VMware+E1000 browser-graphical (capygfx)..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_GFX_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_GFX_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" --marker "[smoke] capygfx ready" $(SMOKE_X64_VMWARE_ARGS)

# Etapa 7 / Slice 7.5 (alpha.303) external validation gate -- capygfx network
# sub-resource fetch. Same image/marker as smoke-x64-vmware-browser-graphical
# PLUS CAPYGFX_NET_IMAGE_SMOKE: the <img> resolver fetches its src for REAL
# over the network (browser_fetch_get) through the mixed-content gate
# (browser_fetch_subresource_allowed) before decoding, instead of an embedded
# PNG. Requires a controlled, reachable image server; point the endpoint via
# EXTRA_USERLAND_CFLAGS, e.g.:
#   EXTRA_USERLAND_CFLAGS='-DCAPYGFX_NET_IMAGE_SMOKE -DCAPYGFX_IMAGE_URL=\"https://lab/logo.png\"'
.PHONY: smoke-x64-vmware-capygfx-net-image
smoke-x64-vmware-capygfx-net-image:
	@echo "Executando smoke test VMware+E1000 capygfx-net-image..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_GFX_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_GFX_SMOKE' EXTRA_USERLAND_CFLAGS='-DCAPYGFX_NET_IMAGE_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" --marker "[smoke] capygfx ready" $(SMOKE_X64_VMWARE_ARGS)

# Local QEMU+OVMF mirror of smoke-x64-vmware-capygfx-net-image (development
# feedback only; VMware + UEFI + E1000 stays the official release-acceptance
# gate). Hermetic: the smoke script serves the SAME 2x2 PNG the alpha.294
# embedded-image smoke uses, from a local server on the QEMU host, and the
# kernel build hard-codes CAPYGFX_IMAGE_URL at the SLIRP gateway over plain
# HTTP (mirrors capybrowse-text/browser-multifetch's QEMU smokes). No outbound
# network reachability required.
.PHONY: smoke-x64-qemu-capygfx-net-image
smoke-x64-qemu-capygfx-net-image:
	@echo "Executando smoke QEMU capygfx-net-image (dev feedback / CI pre-flight)..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_GFX_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_GFX_SMOKE' EXTRA_USERLAND_CFLAGS='-DCAPYGFX_NET_IMAGE_SMOKE -DCAPYGFX_IMAGE_URL=\"http://10.0.2.2:18082/logo.png\"'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_capygfx_net_image.py $(SMOKE_X64_QEMU_CAPYGFX_NET_IMAGE_ARGS)

# Full static-browser acceptance: controlled top-level 302 -> chunked HTML,
# linked CSS, PNG decode, link navigation, Back/Forward and forced Reload. The
# app runs the same retained toolbar/runtime used by the desktop, then exits so
# CAPYOS_GFX_SMOKE can latch the normal ring-3 completion marker as well.
.PHONY: smoke-x64-qemu-capygfx-static-site
smoke-x64-qemu-capygfx-static-site:
	@echo "Executando smoke QEMU do browser grafico estatico completo..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_GFX_SMOKE=1 \
		EXTRA_CFLAGS64='-DCAPYOS_GFX_SMOKE' \
		EXTRA_USERLAND_CFLAGS='-DCAPYGFX_DESKTOP_INTERACTIVE -DCAPYGFX_SITE_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_capygfx_net_image.py --site \
		$(SMOKE_X64_QEMU_CAPYGFX_STATIC_SITE_ARGS)

# Regression for the production failure class: current bounded captures of
# parameterized site fixtures are rendered consecutively by the real ring-3
# browser. The final marker is emitted only after two delayed blit/present
# heartbeats while the process and window are still alive.
.PHONY: smoke-x64-qemu-capygfx-real-sites
smoke-x64-qemu-capygfx-real-sites:
	@echo "Executando smoke QEMU de sites reais e liveness do browser..."
	$(MAKE) clean
	python3 tools/scripts/capture_capygfx_real_sites.py \
		--output-dir build/ci/capygfx_real_sites
	$(MAKE) all64 PROFILE=full CAPYOS_GFX_SMOKE=1 \
		EXTRA_CFLAGS64='-DCAPYOS_GFX_SMOKE' \
		EXTRA_USERLAND_CFLAGS='-DCAPYGFX_DESKTOP_INTERACTIVE -DCAPYGFX_REAL_SITE_LIVENESS_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_capygfx_net_image.py \
		--real-sites-dir build/ci/capygfx_real_sites \
		--log build/ci/smoke_x64_qemu_capygfx_real_sites.log \
		--debugcon-log build/ci/smoke_x64_qemu_capygfx_real_sites.debugcon.log \
		--disk build/ci/smoke_x64_qemu_capygfx_real_sites.img \
		$(SMOKE_X64_QEMU_CAPYGFX_REAL_SITES_ARGS)

# Internet-dependent complement to the deterministic captured-content gate
# above. This exercises DNS + TCP + HTTPS inside the guest and is intentionally
# opt-in: remote policy, availability or markup may change independently of
# CapyOS. Success still requires all three pages plus two delayed presents.
CAPYGFX_LIVE_SITE_1_URL ?= https://example.com/
CAPYGFX_LIVE_SITE_2_URL ?= https://www.wikipedia.org/
CAPYGFX_LIVE_SITE_3_URL ?= https://www.iana.org/

.PHONY: smoke-x64-qemu-capygfx-live-sites
smoke-x64-qemu-capygfx-live-sites:
	@echo "Executando smoke QEMU HTTPS direto de sites reais..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_TLS_USERLAND_HANDSHAKE=1 \
		CAPYOS_GFX_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_GFX_SMOKE' \
		EXTRA_USERLAND_CFLAGS='-DCAPYGFX_DESKTOP_INTERACTIVE -DCAPYGFX_REAL_SITE_LIVENESS_SMOKE -DCAPYGFX_INITIAL_URL=\"$(CAPYGFX_LIVE_SITE_1_URL)\" -DCAPYGFX_REAL_SITE_2_URL=\"$(CAPYGFX_LIVE_SITE_2_URL)\" -DCAPYGFX_REAL_SITE_3_URL=\"$(CAPYGFX_LIVE_SITE_3_URL)\"'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_marker.py --networking \
		--marker "[smoke] capygfx real-sites window alive 2" \
		--fail-marker "capygfx-real-sites: FAIL" \
		--fail-marker "[user-fault]" \
		--fail-marker "browser runtime degraded" \
		--fail-marker "browser window closed" \
		--timeout 900 \
		--log build/ci/smoke_x64_qemu_capygfx_real_sites_live.log \
		--debugcon-log build/ci/smoke_x64_qemu_capygfx_real_sites_live.debugcon.log \
		--disk build/ci/smoke_x64_qemu_capygfx_real_sites_live.img \
		$(SMOKE_X64_QEMU_CAPYGFX_LIVE_SITES_ARGS)

# Etapa 7 / Slice 7.5 (alpha.304) external validation gate -- capygfx
# desktop-spawn mechanics. Proves kernel_spawn_capygfx_desktop (a NEW,
# non-noreturn spawn meant to be called from a live desktop session, unlike
# every other ring-3 spawn in this repo which is boot-exclusive) actually gets
# scheduled: boots hello (pa) directly into ring 3, queues capygfx (pb) behind
# it via the new spawn helper, and when pa exits the scheduler's cooperative
# yield dispatches capygfx, which runs every graphical syscall to completion
# and exits 0 -- reusing the `[smoke] capygfx ready` marker (see the doc
# comment on kernel_boot_run_capygfx_desktop_spawn_smoke for exactly what this
# does and does NOT prove: it is NOT yet the real CapyUI desktop_runtime_start
# loop, which remains an untested integration point).
.PHONY: smoke-x64-vmware-capygfx-desktop-spawn
smoke-x64-vmware-capygfx-desktop-spawn:
	@echo "Executando smoke test VMware+E1000 capygfx-desktop-spawn..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_DESKTOP_GRAPHICAL_BROWSER_SMOKE=1 CAPYOS_DESKTOP_GRAPHICAL_BROWSER=1 EXTRA_CFLAGS64='-DCAPYOS_DESKTOP_GRAPHICAL_BROWSER_SMOKE -DCAPYOS_DESKTOP_GRAPHICAL_BROWSER'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" --marker "[smoke] capygfx ready" $(SMOKE_X64_VMWARE_ARGS)

# Local QEMU+OVMF mirror of smoke-x64-vmware-capygfx-desktop-spawn (development
# feedback only; VMware + UEFI + E1000 stays the official release-acceptance
# gate). No networking, no local server needed -- pure boot + scheduler proof,
# so the generic marker-wait script suffices (same one smoke-x64-qemu-capygfx
# uses).
.PHONY: smoke-x64-qemu-capygfx-desktop-spawn
smoke-x64-qemu-capygfx-desktop-spawn:
	@echo "Executando smoke QEMU capygfx-desktop-spawn (dev feedback / CI pre-flight)..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_DESKTOP_GRAPHICAL_BROWSER_SMOKE=1 CAPYOS_DESKTOP_GRAPHICAL_BROWSER=1 EXTRA_CFLAGS64='-DCAPYOS_DESKTOP_GRAPHICAL_BROWSER_SMOKE -DCAPYOS_DESKTOP_GRAPHICAL_BROWSER'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_marker.py --marker "[smoke] capygfx ready" --timeout 300 --log build/ci/smoke_x64_qemu_capygfx_desktop_spawn.log $(SMOKE_X64_QEMU_MARKER_ARGS)

# End-to-end lifecycle regression for the VMware open/close/reopen freeze.
# Unlike elfload-respawn, this gate crosses ring 0 -> ring 3 -> ring 0 through
# context_switch on every round, then verifies that process/task/PMM counts
# return exactly to baseline before spawning again.
.PHONY: smoke-x64-vmware-capygfx-lifecycle
smoke-x64-vmware-capygfx-lifecycle:
	@echo "Executando smoke VMware capygfx lifecycle (spawn/switch/reap/respawn)..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_CAPYGFX_LIFECYCLE_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_CAPYGFX_LIFECYCLE_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	@if [ -n "$(SMOKE_X64_VMWARE_VMX)" ]; then \
		if [ -z "$(SMOKE_X64_VMWARE_SERIAL_LOG)" ]; then \
			echo "[err] informe SMOKE_X64_VMWARE_SERIAL_LOG com SMOKE_X64_VMWARE_VMX"; exit 2; \
		fi; \
		python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" \
			--marker "[smoke] capygfx-lifecycle ok" \
			--vmx "$(SMOKE_X64_VMWARE_VMX)" \
			--serial-log "$(SMOKE_X64_VMWARE_SERIAL_LOG)" \
			--timeout "$(or $(SMOKE_X64_VMWARE_TIMEOUT),300)"; \
	else \
		python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" \
			--marker "[smoke] capygfx-lifecycle ok" \
			$(SMOKE_X64_VMWARE_ARGS); \
	fi

.PHONY: smoke-x64-qemu-capygfx-lifecycle
smoke-x64-qemu-capygfx-lifecycle:
	@echo "Executando smoke QEMU capygfx lifecycle (spawn/switch/reap/respawn)..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_CAPYGFX_LIFECYCLE_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_CAPYGFX_LIFECYCLE_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_marker.py \
		--marker "[smoke] capygfx-lifecycle ok" \
		--fail-marker "[smoke] capygfx-lifecycle FAIL" \
		--timeout 300 \
		--log build/ci/smoke_x64_qemu_capygfx_lifecycle.log \
		$(SMOKE_X64_QEMU_MARKER_ARGS)

# Etapa 6 / Slice 6.6 external validation gate -- apps-basic-roundtrip.
# The basic desktop apps are in-kernel functions (CapyUI desktop session),
# not ring-3 processes, so the in-kernel orchestrator
# (kernel_boot_run_apps_roundtrip) runs each app's headless primary-function
# smoke and the latch emits "[smoke] apps-basic-roundtrip ready" on COM1 once
# APPS_ROUNDTRIP_SMOKE_REQUIRED_APPS clean passes are observed. The set now
# covers all seven basic desktop apps -- calculator, task_manager, file_manager,
# text_editor, settings, software_center and media_player (REQUIRED_APPS=7).
# This value MUST equal CapyUI's
# apps_smoke_roundtrip_total(); the orchestrator refuses to run (gate fails) on a
# mismatch. Requires the CapyUI sibling.
.PHONY: smoke-x64-vmware-apps-basic-roundtrip
smoke-x64-vmware-apps-basic-roundtrip:
	@echo "Executando smoke test VMware+E1000 apps-basic-roundtrip..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full \
		CAPYOS_APPS_ROUNDTRIP_SMOKE=1 \
		EXTRA_CFLAGS64='-DCAPYOS_APPS_ROUNDTRIP_SMOKE -DAPPS_ROUNDTRIP_SMOKE_REQUIRED_APPS=7'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_vmware.py --iso "$(SMOKE_ISO_IMG_EFI)" \
		--marker "[smoke] apps-basic-roundtrip ready" \
		$(SMOKE_X64_VMWARE_ARGS)

# Etapa 10 audio acceptance. The marker is emitted only after the HDA output
# stream is configured, started and its DMA position has advanced. QEMU is the
# deterministic development pre-flight; VMware is the official platform gate
# and its VMX must expose the default virtual HDA device.
.PHONY: test-installer-variant
test-installer-variant:
	python3 tools/scripts/test_installer_variant.py
	python3 tools/scripts/test_desktop_source_contract.py

.PHONY: builtin-sounds test-boot-audio audio-selftest
builtin-sounds: $(BUILD_GEN)/sounds/manifest.json

$(BUILD_GEN)/sounds/manifest.json: tools/scripts/prepare_builtin_sounds.py assets/sounds/Capy\ Boot.wav assets/sounds/Capy\ Acoustic.wav assets/sounds/Capy\ Opera.wav assets/sounds/Capy\ Sound.wav
	python3 tools/scripts/prepare_builtin_sounds.py --output $(BUILD_GEN)/sounds

$(BUILD)/x86_64/arch/x86_64/boot_audio_asset.o: $(BUILD_GEN)/sounds/manifest.json
$(BUILD)/x86_64/arch/x86_64/builtin_music_assets.o: $(BUILD_GEN)/sounds/manifest.json

test-boot-audio:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude tests/boot/test_boot_audio.c src/boot/boot_audio.c -o $(BUILD)/tests/boot_audio_tests
	$(BUILD)/tests/boot_audio_tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude tests/boot/test_boot_ui_progress.c src/boot/boot_ui.c src/boot/boot_menu.c -o $(BUILD)/tests/boot_ui_progress_tests
	$(BUILD)/tests/boot_ui_progress_tests

test: test-boot-audio

.PHONY: test-builtin-music-seed
test-builtin-music-seed:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude tests/audio/test_builtin_music_seed.c src/audio/builtin_music.c -o $(BUILD)/tests/builtin_music_seed
	$(BUILD)/tests/builtin_music_seed
test: test-builtin-music-seed

.PHONY: test-builtin-music-decode
test-builtin-music-decode: builtin-sounds
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -I$(CAPYCODECS_DIR)/src/audio tests/audio/test_builtin_music_decode.c $(CAPYCODECS_AUDIO_SRCS) -o $(BUILD)/tests/builtin_music_decode
	$(BUILD)/tests/builtin_music_decode "$(BUILD_GEN)/sounds/Capy Acoustic.ogg" "$(BUILD_GEN)/sounds/Capy Acoustic.raw"
	$(BUILD)/tests/builtin_music_decode "$(BUILD_GEN)/sounds/Capy Opera.ogg" "$(BUILD_GEN)/sounds/Capy Opera.raw"
	$(BUILD)/tests/builtin_music_decode "$(BUILD_GEN)/sounds/Capy Sound.ogg" "$(BUILD_GEN)/sounds/Capy Sound.raw"

audio-selftest: $(BUILD_GEN)/audio_ogg_fixture.h
	@mkdir -p $(BUILD)/tests
	$(CC) -std=c11 -Wall -Wextra -Werror -Iinclude tests/audio/test_irq_dispatch.c -o $(BUILD)/tests/audio_irq_tests
	$(BUILD)/tests/audio_irq_tests
	@mkdir -p $(BUILD)/tests
	$(CC) -std=c11 -Wall -Wextra -Werror -Iinclude -DHDA_CORE_STANDALONE_TEST \
		src/drivers/audio/hda_core.c tests/drivers/test_hda_core.c \
		-o $(BUILD)/tests/hda_core_tests
	$(BUILD)/tests/hda_core_tests
	$(CC) -std=c11 -Wall -Wextra -Werror -Iinclude -DAC97_CORE_STANDALONE_TEST \
		src/drivers/audio/ac97_core.c tests/drivers/test_ac97_core.c \
		-o $(BUILD)/tests/ac97_core_tests
	$(BUILD)/tests/ac97_core_tests
	$(CC) -std=c11 -Wall -Wextra -Werror -Iinclude -I$(CAPYCODECS_DIR)/src/audio \
		-DUNIT_TEST -DCAPYOS_HAVE_CAPYCODECS_AUDIO tests/audio/test_audio_service.c \
		src/audio/audio_service.c src/audio/audio_runtime.c src/audio/audio_mixer.c src/audio/audio_ring.c \
		src/audio/audio_output.c src/audio/audio_stream_client.c tests/audio/stub_audio_runtime.c \
		src/drivers/audio/hda_core.c src/drivers/audio/ac97_core.c \
		$(CAPYCODECS_AUDIO_SRCS) \
		-o $(BUILD)/tests/audio_service_tests
	$(BUILD)/tests/audio_service_tests
	$(CC) -std=c11 -Wall -Wextra -Werror -Iinclude -I$(CAPYCODECS_DIR)/src/audio \
		-DUNIT_TEST -DCAPYOS_HAVE_CAPYCODECS_AUDIO tests/audio/test_audio_service_backend_probe.c \
		src/audio/audio_service.c src/audio/audio_runtime.c src/audio/audio_mixer.c src/audio/audio_ring.c \
		src/audio/audio_output.c src/audio/audio_stream_client.c tests/audio/stub_audio_runtime.c \
		src/drivers/audio/hda_core.c src/drivers/audio/ac97_core.c \
		$(CAPYCODECS_AUDIO_SRCS) \
		-o $(BUILD)/tests/audio_backend_probe_tests
	$(BUILD)/tests/audio_backend_probe_tests ac97
	$(BUILD)/tests/audio_backend_probe_tests none
	$(CC) -std=c11 -Wall -Wextra -Werror -Iinclude -I$(CAPYCODECS_DIR)/src/audio \
		-I$(BUILD_GEN) -DUNIT_TEST -DCAPYOS_HAVE_CAPYCODECS_AUDIO tests/audio/test_audio_service_multi.c \
		src/audio/audio_service.c src/audio/audio_runtime.c src/audio/audio_mixer.c src/audio/audio_ring.c \
		src/audio/audio_output.c src/audio/audio_stream_client.c tests/audio/stub_audio_runtime.c \
		src/drivers/audio/hda_core.c src/drivers/audio/ac97_core.c \
		$(CAPYCODECS_AUDIO_SRCS) \
		-o $(BUILD)/tests/audio_service_multi_tests
	$(BUILD)/tests/audio_service_multi_tests
	$(CC) -std=c11 -Wall -Wextra -Werror -Iinclude tests/audio/test_media_player.c \
		-o $(BUILD)/tests/media_player_tests
	$(BUILD)/tests/media_player_tests
	python3 tools/scripts/test_audio_smoke_contract.py
	$(MAKE) test-installer-variant

.PHONY: smoke-x64-qemu-audio-playback-roundtrip
.PHONY: audio-multi-artifact smoke-x64-qemu-audio-multi
.PHONY: audio-ogg-artifact smoke-x64-qemu-audio-ogg

.PHONY: test-usb-audio
test: test-usb-audio
test-usb-audio:
	@mkdir -p $(BUILD)/tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude tests/drivers/test_usb_audio_output.c \
		src/drivers/usb/usb_audio_output.c src/drivers/usb/xhci_iso_core.c -o $(BUILD)/tests/usb_audio_output
	$(BUILD)/tests/usb_audio_output normal
	$(BUILD)/tests/usb_audio_output configure-timeout
	$(BUILD)/tests/usb_audio_output stop-timeout
	$(BUILD)/tests/usb_audio_output stale-stop
	$(BUILD)/tests/usb_audio_output disconnect
	$(BUILD)/tests/usb_audio_output transfer-error
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -Isrc tests/kernel/test_vmm_mmio.c \
		src/memory/vmm_mmio.c -o $(BUILD)/tests/vmm_mmio
	$(BUILD)/tests/vmm_mmio
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude tests/drivers/test_usb_audio_descriptors.c \
		src/drivers/usb/usb_audio_descriptors.c src/drivers/usb/usb_descriptors.c -o $(BUILD)/tests/usb_audio_descriptors
	$(BUILD)/tests/usb_audio_descriptors
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude tests/drivers/test_xhci_iso.c \
		src/drivers/usb/xhci_iso_core.c -o $(BUILD)/tests/xhci_iso
	$(BUILD)/tests/xhci_iso
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -DUNIT_TEST -DXHCI_EVENT_TEST_STANDALONE \
		tests/drivers/test_xhci_event_pump.c src/drivers/usb/xhci_event.c \
		src/drivers/usb/xhci_iso_core.c src/drivers/usb/xhci_context.c -o $(BUILD)/tests/xhci_audio_events
	$(BUILD)/tests/xhci_audio_events
	$(CC) -std=c11 -Wall -Wextra -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections -Iinclude -DUNIT_TEST \
		tests/drivers/test_xhci_dma_lifetime.c tests/stubs/stub_kmem.c \
		src/drivers/usb/xhci.c src/drivers/usb/xhci_context.c src/drivers/usb/xhci_event.c \
		src/drivers/usb/xhci_iso_core.c src/drivers/usb/xhci_port_slot.c src/drivers/usb/xhci_transfer.c \
		-o $(BUILD)/tests/xhci_dma_lifetime
	$(BUILD)/tests/xhci_dma_lifetime
	python3 tools/scripts/test_usb_hid_smoke_contract.py

.PHONY: test-wave16b-perf
test: test-wave16b-perf
test-wave16b-perf:
	@mkdir -p $(BUILD)/tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -DUNIT_TEST \
		tests/drivers/test_nvme_multiqueue.c \
		src/drivers/nvme/nvme_commands.c src/drivers/nvme/nvme_queues.c \
		-o $(BUILD)/tests/nvme_multiqueue_tests
	$(BUILD)/tests/nvme_multiqueue_tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -DUNIT_TEST \
		tests/drivers/test_ahci_ncq.c \
		src/drivers/storage/ahci_commands.c src/drivers/storage/ahci_dispatch.c \
		src/drivers/storage/ahci_ncq.c \
		-o $(BUILD)/tests/ahci_ncq_tests
	$(BUILD)/tests/ahci_ncq_tests
	$(HOST_CC) $(HOST_CFLAGS) -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
		-o $(BUILD)/tests/capyfs_v3_readahead_tests \
		tests/fs/test_capyfs_v3_readahead.c src/fs/vfs/vfs.c \
		$(wildcard src/fs/capyfs/runtime/*.c) $(CAPYFS_V3_HOST_SRCS) \
		src/fs/capyfs/capyfs_check.c src/fs/capyfs/capyfs_journal_integration.c \
		src/fs/journal/journal.c src/fs/cache/buffer_cache.c \
		src/fs/storage/block_device.c src/fs/fsck/fsck.c \
		src/fs/fsck/fsck_geometry.c src/drivers/storage/block_error.c \
		src/security/sha256.c src/security/crypt.c
	$(BUILD)/tests/capyfs_v3_readahead_tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -Iuserland/include \
		-Iuserland/lib/capylibc-tls -DUNIT_TEST \
		tests/net/test_net_tls_perf.c src/net/protocols/tcp.c \
		userland/lib/capylibc-tls/capy_tls_session_cache.c \
		-o $(BUILD)/tests/net_tls_perf_tests
	$(BUILD)/tests/net_tls_perf_tests
	$(CC) -std=c11 -Wall -Wextra -Werror -O2 -Iinclude -I$(CAPYCODECS_DIR)/src/audio \
		-DUNIT_TEST -DCAPYOS_HAVE_CAPYCODECS_AUDIO \
		tests/audio/test_audio_low_latency.c \
		src/audio/audio_service.c src/audio/audio_runtime.c src/audio/audio_mixer.c \
		src/audio/audio_ring.c src/audio/audio_output.c src/audio/audio_stream_client.c \
		tests/audio/stub_audio_runtime.c \
		src/drivers/audio/hda_core.c src/drivers/audio/ac97_core.c \
		$(CAPYCODECS_AUDIO_SRCS) \
		-o $(BUILD)/tests/audio_low_latency_tests
	$(BUILD)/tests/audio_low_latency_tests

.PHONY: test-usb-audio-cross-objects
test-usb-audio-cross-objects: $(BUILD)/x86_64/drivers/usb/xhci_iso_core.o $(BUILD)/x86_64/drivers/usb/xhci_event.o $(BUILD)/x86_64/drivers/usb/xhci_context.o
	$(CC) -std=c11 -no-pie -Iinclude tests/drivers/test_xhci_iso.c tests/audio/cross_codec_guard.c \
		$(BUILD)/x86_64/drivers/usb/xhci_iso_core.o -o $(BUILD)/tests/xhci_iso_cross
	$(BUILD)/tests/xhci_iso_cross
	$(CC) -std=c11 -no-pie -Iinclude -DUNIT_TEST -DXHCI_EVENT_TEST_STANDALONE \
		tests/drivers/test_xhci_event_pump.c tests/audio/cross_codec_guard.c \
		$(BUILD)/x86_64/drivers/usb/xhci_iso_core.o $(BUILD)/x86_64/drivers/usb/xhci_event.o \
		$(BUILD)/x86_64/drivers/usb/xhci_context.o -o $(BUILD)/tests/xhci_audio_events_cross
	$(BUILD)/tests/xhci_audio_events_cross

.PHONY: test-audio-cross-objects
test-audio-cross-objects:
	@test -n "$(CAPYCODECS_AUDIO_SRCS)"
	@mkdir -p $(BUILD)/tests
	$(CC) -no-pie -I$(CAPYCODECS_DIR)/src/audio $(CAPYCODECS_DIR)/tests/audio/test_vorbis_decode.c tests/audio/cross_codec_guard.c \
		$(addprefix $(BUILD)/x86_64/capycodecs-audio/,$(CAPY_AUDIO_SOURCE_NAMES:.c=.o)) -o $(BUILD)/tests/vorbis_cross_decode
	python3 $(CAPYCODECS_DIR)/tests/audio/test_vorbis_decode_reference.py $(BUILD)/tests/vorbis_cross_decode
	$(CC) -no-pie -I$(CAPYCODECS_DIR)/src/audio $(CAPYCODECS_DIR)/tests/audio/test_vorbis_residue_decode.c tests/audio/cross_codec_guard.c \
		$(addprefix $(BUILD)/x86_64/capycodecs-audio/,$(CAPY_AUDIO_SOURCE_NAMES:.c=.o)) -o $(BUILD)/tests/vorbis_cross_residue
	$(BUILD)/tests/vorbis_cross_residue

$(BUILD_GEN)/audio_ogg_fixture.h: tools/scripts/generate_audio_ogg_fixture.py
	python3 $< $@

audio-ogg-artifact: $(BUILD_GEN)/audio_ogg_fixture.h
	$(MAKE) all64 TOOLCHAIN64=elf PROFILE=full EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE -DCAPYOS_AUDIO_OGG_SMOKE'
	$(MAKE) iso-uefi TOOLCHAIN64=elf PROFILE=full EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE -DCAPYOS_AUDIO_OGG_SMOKE' ISO_REUSE_X64_VARIANT=1 \
		ISO_IMG_EFI=$(BUILD)/ci/CapyOS-Smoke-Audio-Ogg-UEFI.iso \
		ISO_LAST_BUILT_FILE=$(BUILD)/ci/CapyOS-Smoke-Audio-Ogg-UEFI.last-built.txt
	$(MAKE) manifest64 TOOLCHAIN64=elf PROFILE=full EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE -DCAPYOS_AUDIO_OGG_SMOKE'

smoke-x64-qemu-audio-ogg: audio-ogg-artifact
	$(MAKE) test-audio-cross-objects
	python3 tools/scripts/smoke_x64_qemu_marker.py --audio-hda \
		--audio-capture $(BUILD)/ci/audio-ogg.wav --audio-stream-fixture \
		--marker '[smoke] audio-playback-roundtrip ready' --fail-marker '[smoke] audio-playback-roundtrip FAIL' \
		--timeout 300 --disk $(BUILD)/ci/audio-ogg.img \
		--log $(BUILD)/ci/audio-ogg.log --debugcon-log $(BUILD)/ci/audio-ogg.debugcon.log

audio-multi-artifact:
	$(MAKE) all64 TOOLCHAIN64=elf PROFILE=full EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE -DCAPYOS_AUDIO_MULTI_SMOKE'
	$(MAKE) iso-uefi TOOLCHAIN64=elf PROFILE=full EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE -DCAPYOS_AUDIO_MULTI_SMOKE' ISO_REUSE_X64_VARIANT=1 \
		ISO_IMG_EFI=$(BUILD)/ci/CapyOS-Smoke-Audio-Multi-UEFI.iso \
		ISO_LAST_BUILT_FILE=$(BUILD)/ci/CapyOS-Smoke-Audio-Multi-UEFI.last-built.txt
	$(MAKE) manifest64 TOOLCHAIN64=elf PROFILE=full EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE -DCAPYOS_AUDIO_MULTI_SMOKE'

smoke-x64-qemu-audio-multi: audio-multi-artifact
	python3 tools/scripts/smoke_x64_qemu_marker.py --audio-hda \
		--audio-capture build/ci/audio-multi.wav --audio-multi-fixture \
		--marker '[smoke] audio-multi ready' --fail-marker '[smoke] audio-multi FAIL' \
		--timeout 300 --disk build/ci/audio-multi.img \
		--log build/ci/audio-multi.log --debugcon-log build/ci/audio-multi.debugcon.log \
		$(SMOKE_X64_QEMU_MARKER_ARGS)

smoke-x64-qemu-audio-playback-roundtrip:
	@echo "Executando smoke QEMU HDA audio-playback-roundtrip..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_AUDIO_PLAYBACK_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE'
	@mkdir -p $(BUILD)/ci
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1 EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE' \
		ISO_IMG_EFI=$(BUILD)/ci/CapyOS-Smoke-Audio-UEFI.iso \
		ISO_LAST_BUILT_FILE=$(BUILD)/ci/CapyOS-Smoke-Audio-UEFI.last-built.txt
	$(MAKE) manifest64
	@strings $(CAPYOS_ELF64) | grep -Fq '[smoke] audio-playback-roundtrip ready' || { echo '[err] kernel sem smoke de audio'; exit 2; }
	python3 tools/scripts/smoke_x64_qemu_marker.py \
		--audio-hda \
		--audio-capture build/ci/smoke_x64_qemu_audio_playback.wav \
		--audio-stream-fixture \
		--marker "[smoke] audio-playback-roundtrip ready" \
		--fail-marker "[smoke] audio-playback-roundtrip FAIL" \
		--timeout 300 \
		--log build/ci/smoke_x64_qemu_audio_playback.log \
		$(SMOKE_X64_QEMU_MARKER_ARGS)

# Same smoke kernel as above, but QEMU exposes an ICH AC'97 controller and no
# HDA device, so the audio service must select its AC'97 fallback backend
# (VMware does not emulate AC'97; this gate is QEMU-only lab evidence).
.PHONY: smoke-x64-qemu-audio-playback-roundtrip-ac97
smoke-x64-qemu-audio-playback-roundtrip-ac97:
	@echo "Executando smoke QEMU AC'97 audio-playback-roundtrip..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_AUDIO_PLAYBACK_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE'
	@mkdir -p $(BUILD)/ci
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1 EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE' \
		ISO_IMG_EFI=$(BUILD)/ci/CapyOS-Smoke-Audio-AC97-UEFI.iso \
		ISO_LAST_BUILT_FILE=$(BUILD)/ci/CapyOS-Smoke-Audio-AC97-UEFI.last-built.txt
	$(MAKE) manifest64
	@strings $(CAPYOS_ELF64) | grep -Fq '[smoke] audio-playback-roundtrip ready' || { echo '[err] kernel sem smoke de audio'; exit 2; }
	python3 tools/scripts/smoke_x64_qemu_marker.py \
		--audio-ac97 \
		--audio-capture build/ci/smoke_x64_qemu_audio_playback_ac97.wav \
		--audio-stream-fixture \
		--marker "[smoke] audio-playback-roundtrip ready" \
		--fail-marker "[smoke] audio-playback-roundtrip FAIL" \
		--timeout 300 \
		--log build/ci/smoke_x64_qemu_audio_playback_ac97.log \
		$(SMOKE_X64_QEMU_MARKER_ARGS)

.PHONY: smoke-x64-qemu-media-player-playlist
.PHONY: test-efiboot-capacity
test-efiboot-capacity:
	python3 tools/scripts/test_efiboot_capacity.py

test: test-efiboot-capacity

.PHONY: builtin-music-artifact smoke-x64-qemu-builtin-music test-builtin-sound-tools
test-builtin-sound-tools:
	python3 tools/scripts/test_stage_published_modules.py
	python3 tools/scripts/test_installer_profile_options.py
	python3 tools/scripts/test_boot_sound_capture.py
	python3 tools/scripts/test_builtin_music_capture.py
	python3 tools/scripts/test_prepare_builtin_sounds.py

test: test-builtin-sound-tools

builtin-music-artifact: test-builtin-music-decode
	python3 tools/scripts/verify_builtin_music_decode.py
	$(MAKE) media-player-artifact MEDIA_PLAYER_SMOKE_FLAGS='$(MEDIA_PLAYER_SMOKE_FLAGS) -DCAPYOS_BUILTIN_MUSIC_SMOKE'

smoke-x64-qemu-builtin-music: builtin-music-artifact
	python3 tools/scripts/smoke_x64_builtin_music.py

.PHONY: media-player-artifact
MEDIA_PLAYER_SMOKE_FLAGS := -DCAPYOS_AUDIO_PLAYBACK_SMOKE -DCAPYOS_MEDIA_PLAYER_SMOKE -DCAPYOS_AUDIO_OGG_SMOKE
media-player-artifact: $(BUILD_GEN)/audio_ogg_fixture.h
	$(MAKE) all64 TOOLCHAIN64=elf PROFILE=full EXTRA_CFLAGS64='$(MEDIA_PLAYER_SMOKE_FLAGS)'
	@mkdir -p $(BUILD)/ci
	$(MAKE) iso-uefi TOOLCHAIN64=elf PROFILE=full ISO_REUSE_X64_VARIANT=1 EXTRA_CFLAGS64='$(MEDIA_PLAYER_SMOKE_FLAGS)' \
		ISO_IMG_EFI=$(BUILD)/ci/CapyOS-Smoke-Media-Player-UEFI.iso \
		ISO_LAST_BUILT_FILE=$(BUILD)/ci/CapyOS-Smoke-Media-Player-UEFI.last-built.txt
	$(MAKE) manifest64 TOOLCHAIN64=elf PROFILE=full EXTRA_CFLAGS64='$(MEDIA_PLAYER_SMOKE_FLAGS)'

smoke-x64-qemu-media-player-playlist: media-player-artifact
	@strings $(CAPYOS_ELF64) | grep -Fq '[smoke] media-player-playlist ready' || { echo '[err] kernel sem smoke de playlist'; exit 2; }
	python3 tools/scripts/smoke_x64_qemu_marker.py \
		--audio-hda \
		--marker "[smoke] media-player-playlist ready" \
		--fail-marker "[smoke] media-player-playlist FAIL" \
		--fail-marker "[smoke] audio-playback-roundtrip FAIL" \
		--timeout 300 \
		--log build/ci/smoke_x64_qemu_media_player.log \
		--audio-capture build/ci/smoke_x64_qemu_media_player.wav --audio-playlist-fixture \
		$(SMOKE_X64_QEMU_MARKER_ARGS)

.PHONY: smoke-x64-qemu-usb-audio smoke-x64-qemu-usb-audio-multi
smoke-x64-qemu-usb-audio: media-player-artifact
	python3 tools/scripts/smoke_x64_qemu_usb_hid.py --usb-audio-playback \
		--log $(BUILD)/ci/usb-audio-playlist.log
	python3 tools/scripts/smoke_x64_qemu_usb_hid.py --usb-audio-playback --disconnect-audio \
		--log $(BUILD)/ci/usb-audio-disconnect.log

smoke-x64-qemu-usb-audio-multi: audio-multi-artifact
	python3 tools/scripts/smoke_x64_qemu_marker.py --audio-usb \
		--marker '[smoke] audio-multi ready' --fail-marker '[smoke] audio-multi FAIL' \
		--audio-capture $(BUILD)/ci/usb-audio-multi.wav --audio-multi-fixture \
		--log $(BUILD)/ci/usb-audio-multi.log --timeout 300

.PHONY: smoke-x64-vmware-audio-playback-roundtrip
smoke-x64-vmware-audio-playback-roundtrip:
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS com VMX HDA + serial log"; exit 2; fi
	@echo "Executando gate oficial VMware HDA audio-playback-roundtrip..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_AUDIO_PLAYBACK_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE'
	@mkdir -p $(BUILD)/ci
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1 EXTRA_CFLAGS64='-DCAPYOS_AUDIO_PLAYBACK_SMOKE' \
		ISO_IMG_EFI=$(BUILD)/ci/CapyOS-Smoke-Audio-UEFI.iso \
		ISO_LAST_BUILT_FILE=$(BUILD)/ci/CapyOS-Smoke-Audio-UEFI.last-built.txt
	$(MAKE) manifest64
	@strings $(CAPYOS_ELF64) | grep -Fq '[smoke] audio-playback-roundtrip ready' || { echo '[err] kernel sem smoke de audio'; exit 2; }
	python3 tools/scripts/smoke_x64_vmware.py \
		--iso $(BUILD)/ci/CapyOS-Smoke-Audio-UEFI.iso \
		--marker "[smoke] audio-stream-wav file-loaded" \
		--marker "[smoke] audio-stream-wav eof frames=144000" \
		--marker "[smoke] audio-playback-roundtrip ready" \
		--fail-marker "[smoke] audio-playback-roundtrip FAIL" \
		$(SMOKE_X64_VMWARE_ARGS)

.PHONY: etapa-6-qemu-preflight etapa-6-vmware-gates
# Operador, fecho da Etapa 6 em um comando: roda os dois gates externos
# pendentes (apps-basic-roundtrip + capybrowse-text). O pre-voo QEMU local
# (gratis) roda primeiro, entao um build que falha localmente nunca queima
# tempo de VMware; pule com ETAPA6_SKIP_QEMU_PREFLIGHT=1 (hosts sem QEMU).
# Os gates VMware sao o aceite oficial e exigem SMOKE_X64_VMWARE_ARGS (VM +
# serial-log + timeout; ver docs/operations/etapa-6-external-validation-playbook.md).
#   make etapa-6-vmware-gates SMOKE_X64_VMWARE_ARGS="--vmx ... --serial-log ... --timeout ..."
etapa-6-qemu-preflight:
	@echo "=== [etapa-6] pre-voo QEMU local (gratis) ==="
	$(MAKE) smoke-x64-qemu-apps-basic-roundtrip
	$(MAKE) smoke-x64-qemu-capybrowse-text

etapa-6-vmware-gates:
	@if [ -z "$(SMOKE_X64_VMWARE_ARGS)" ]; then echo "[err] informe SMOKE_X64_VMWARE_ARGS=... (ver docs/operations/etapa-6-external-validation-playbook.md)"; exit 2; fi
	@if [ -z "$(ETAPA6_SKIP_QEMU_PREFLIGHT)" ]; then $(MAKE) etapa-6-qemu-preflight; else echo "=== [etapa-6] pre-voo QEMU PULADO (ETAPA6_SKIP_QEMU_PREFLIGHT) ==="; fi
	@echo "=== [etapa-6] gate VMware 1/2: apps-basic-roundtrip (aceite oficial) ==="
	$(MAKE) smoke-x64-vmware-apps-basic-roundtrip
	@echo "=== [etapa-6] gate VMware 2/2: capybrowse-text (aceite oficial) ==="
	$(MAKE) smoke-x64-vmware-capybrowse-text
	@echo "=== [etapa-6] OK: ambos os gates passaram (QEMU pre-voo + VMware). Etapa 6 pronta para fecho. ==="

.PHONY: smoke-x64-hyperv-boot
smoke-x64-hyperv-boot:
	@if [ -z "$(IMG)" ]; then echo "Usage: make smoke-x64-hyperv-boot IMG=/path/to/CapyOSGen2.vhd"; echo "See docs/operations/hyperv-gen2-baseline-runbook.md"; exit 2; fi
	$(MAKE) all64 iso-uefi manifest64
	$(MAKE) provision-vhd IMG="$(IMG)"
	$(MAKE) inspect-disk IMG="$(IMG)"
	@echo "[manual] Convert the offline VHD $(IMG) to fixed VHDX before attaching it to Hyper-V Gen2."
	@echo "[manual] Capture serial log plus: runtime-native show, net-status, net-dump-runtime, recovery-storage, info."
	@echo "[manual] Baseline pass/fail criteria: docs/operations/hyperv-gen2-baseline-runbook.md"
	@echo "[pending] Hyper-V boot smoke is a manual laboratory gate in this phase; attach evidence before treating it as passed."
	@exit 2

# Intel client proxy for the i3-10100F host. TCG cannot expose these five
# Skylake features. 'enforce' rejects additional silent feature loss.
INTEL_CLIENT_CPU = Skylake-Client-v3,pcid=off,tsc-deadline=off,invpcid=off,spec-ctrl=off,xsavec=off,enforce
.PHONY: smoke-x64-intel-nvme
smoke-x64-intel-nvme: all64 iso-uefi manifest64
	CAPYOS_QEMU_ACCEL=tcg python3 tools/scripts/smoke_x64_cli.py --cpu-model $(INTEL_CLIENT_CPU) \
		--cpu-cores 4 --cpu-threads 2 --storage-bus nvme --require-native-nvme --require-shell --check-acpi-power \
		--disk build/ci/smoke_x64_intel_nvme.img --log build/ci/smoke_x64_intel_nvme.log

smoke-x64-cli-nvme: all64 iso-uefi manifest64
	@echo "Executando smoke test x64 (first-boot + login + persistencia) com NVMe..."
	python3 tools/scripts/smoke_x64_cli.py --storage-bus nvme --log build/ci/smoke_x64_cli_nvme.log --disk build/ci/smoke_x64_cli_nvme.img $(SMOKE_X64_CLI_NVME_ARGS)

# M4 phase 5e: end-to-end Ring 3 smoke. Rebuilds the kernel with
# `-DCAPYOS_BOOT_RUN_HELLO` so kernel_main spawns the embedded
# `hello` user binary right after syscall_init; the smoke script
# parses the debug-console log for the success markers.
#
# `make clean` is forced because the per-source .d files do not
# track preprocessor macros, so a previous build without the flag
# would otherwise reuse stale objects and the `#ifdef` block in
# kernel_main.o would never be re-emitted.
smoke-x64-hello-user:
	@echo "Executando smoke test x64 (hello user binary)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_BOOT_RUN_HELLO'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_hello_user.py $(SMOKE_X64_HELLO_USER_ARGS)

# CapyAI assistant pipeline smoke: boots with -DCAPYOS_SMOKE_CAPYAI so the
# kernel runs capyai_selftest_run() (capy-ai-core inference + risk gates +
# PT-BR summary) and emits [capyai-smoke] markers to the debug console, then
# halts. `make clean` is forced because per-source .d files do not track
# preprocessor macros (same rationale as smoke-x64-hello-user).
smoke-x64-capyai:
	@echo "Executando smoke test x64 (capyai assistant pipeline)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_SMOKE_CAPYAI'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_capyai.py $(SMOKE_X64_CAPYAI_ARGS)

# Real GUI + scheduler regression for the CapyAI freeze. The build-only probe
# enters desktop_runtime_start, submits through the persistent one-slot worker,
# requires at least three compositor frames while that worker is in flight,
# then closes/reopens the chat four times before emitting the COM1 marker.
.PHONY: smoke-x64-qemu-capyai-gui-async
smoke-x64-qemu-capyai-gui-async:
	@echo "Executando smoke QEMU CapyAI GUI assincrono..."
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full \
		EXTRA_CFLAGS64='-DCAPYOS_CAPYAI_GUI_ASYNC_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_marker.py \
		--marker "[smoke] capyai-gui-async ready" \
		--fail-marker "[smoke] capyai-gui-async FAIL" \
		--timeout 300 \
		--log build/ci/smoke_x64_qemu_capyai_gui_async.log \
		$(SMOKE_X64_QEMU_MARKER_ARGS)

# M4 phase 5f: end-to-end smoke for phase 4's fault-kill path.
# Builds `hello` with `-DCAPYOS_HELLO_FAULT` so the user binary
# emits a "before-fault" marker and then deliberately dereferences
# NULL. The kernel must NOT panic; instead the fault classifier must
# route through the kill path and `process_exit(128+14)`.
#
# `make clean` is forced for the same reason as `smoke-x64-hello-user`:
# the per-source `.d` files do not track preprocessor macros.
smoke-x64-hello-segfault:
	@echo "Executando smoke test x64 (hello segfault / phase 4 kill path)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_BOOT_RUN_HELLO' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_FAULT'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_hello_segfault.py $(SMOKE_X64_HELLO_SEGFAULT_ARGS)

# M4 phase 8b: wiring smoke for the preemptive scheduler flip.
# Builds the kernel with `-DCAPYOS_PREEMPTIVE_SCHEDULER` so the
# `#ifdef` blocks in kernel_main.c are emitted, then verifies that
# the boot path actually flips the policy from cooperative to PRIORITY
# and marks `sched_running=1` BEFORE the existing 100Hz APIC tick
# starts firing scheduler_tick. The smoke does NOT yet demonstrate
# that two competing tasks are preempted on quantum exhaustion -
# that end-to-end demo lands in phase 8c.
#
# `make clean` is forced for the same reason as `smoke-x64-hello-user`:
# the per-source `.d` files do not track preprocessor macros.
smoke-x64-preemptive:
	@echo "Executando smoke test x64 (preemptive scheduler wiring)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_preemptive.py $(SMOKE_X64_PREEMPTIVE_ARGS)

# M4 phase 8e: two-task kernel-mode preemption demo.
# Builds the kernel with both `-DCAPYOS_PREEMPTIVE_SCHEDULER` and
# `-DCAPYOS_PREEMPTIVE_DEMO` so the boot path one-way-jumps into
# busy_a (via the phase 8e first-task trampoline) instead of
# reaching the shell. The smoke verifies BOTH busy_a and busy_b
# emit their markers multiple times to debugcon, which is the
# canonical end-to-end proof of preemptive scheduling.
smoke-x64-preemptive-demo:
	@echo "Executando smoke test x64 (preemptive two-task demo)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_PREEMPTIVE_DEMO'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_preemptive_demo.py $(SMOKE_X64_PREEMPTIVE_DEMO_ARGS)

# M4 phase 8f.3: end-to-end ring-3 preemption smoke.
# Builds the kernel with `-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO`
# AND the userland `hello` binary with `-DCAPYOS_HELLO_BUSY` so the
# embedded hello loops forever emitting markers via SYS_WRITE. The
# smoke proves three things in one boot:
#
#   1. The TSS scaffolding from phase 8f.1 actually works: the first
#      APIC tick fired from ring 3 does NOT triple-fault the kernel
#      (no TSS == #DF on every ring 3 -> ring 0 IRQ entry).
#   2. The per-task RSP0 swap from phase 8f.2 keeps subsequent ticks
#      landing on the right kernel stack.
#   3. iretq correctly returns to ring 3 after every tick is
#      serviced, so hello_busy continues looping and the marker
#      reappears in the debugcon log.
#
# `make clean` is forced for the same reason as the other preemptive
# smokes: per-source .d files do not track preprocessor macros.
smoke-x64-preemptive-user:
	@echo "Executando smoke test x64 (preemptive user-mode / hello_busy)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_BUSY'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_preemptive_user.py $(SMOKE_X64_PREEMPTIVE_USER_ARGS)

# M4 phase 8f.5: end-to-end TWO-task ring-3 preemption smoke.
# Builds the kernel with `CAPYOS_PREEMPTIVE_SCHEDULER +
# CAPYOS_BOOT_RUN_HELLO + CAPYOS_BOOT_RUN_TWO_BUSY` and userland
# with `CAPYOS_HELLO_BUSY`. The kernel spawns TWO copies of the
# embedded hello, arms the second via the synthetic IRET frame
# builder (8f.4), iretqs into the first (rank=0), and lets the
# scheduler dispatch the second on quantum exhaustion (rank=1).
# The smoke asserts BOTH `[busyU0]` AND `[busyU1]` markers appear
# at least N times in the debugcon log -- the canonical end-to-end
# proof that ring-3 tasks alternate under tick-driven preemption.
smoke-x64-preemptive-user-2task:
	@echo "Executando smoke test x64 (preemptive user-mode 2 tasks)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO -DCAPYOS_BOOT_RUN_TWO_BUSY' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_BUSY'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_preemptive_user_2task.py $(SMOKE_X64_PREEMPTIVE_USER_2TASK_ARGS)

# Etapa 10: two ring-3 tasks retain distinct x87/XMM0-15/MXCSR images across
# writes and cooperative yields. Require 64 completed cycles per task, not
# the old XMM0-only/busy markers. This is NOT a timer-preemption or SMP gate.
.PHONY: smoke-x64-fp-lifecycle
smoke-x64-fp-lifecycle:
	$(MAKE) all64 TOOLCHAIN64=elf EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO -DCAPYOS_FP_CONTEXT_SMOKE' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_BUSY -DCAPYOS_HELLO_FP_STATE -DCAPYOS_HELLO_FP_LIFECYCLE'
	$(MAKE) iso-uefi TOOLCHAIN64=elf ISO_REUSE_X64_VARIANT=1 \
	  ISO_IMG_EFI=$(BUILD)/ci/CapyOS-Smoke-FP-Lifecycle-UEFI.iso \
	  ISO_LAST_BUILT_FILE=$(BUILD)/ci/CapyOS-Smoke-FP-Lifecycle-UEFI.last-built.txt
	$(MAKE) manifest64 TOOLCHAIN64=elf
	python3 tools/scripts/smoke_x64_preemptive_user_2task.py --fp-lifecycle \
	  --log build/ci/smoke_x64_fp_lifecycle.log \
	  --debugcon-log build/ci/smoke_x64_fp_lifecycle.debugcon.log \
	  --disk build/ci/smoke_x64_fp_lifecycle.img --timeout 90

.PHONY: smoke-x64-fp-preemptive
smoke-x64-fp-preemptive:
	$(MAKE) all64 TOOLCHAIN64=elf EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO -DCAPYOS_BOOT_RUN_TWO_BUSY -DCAPYOS_FP_CONTEXT_SMOKE -DCAPYOS_FP_TIMER_SMOKE' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_BUSY -DCAPYOS_HELLO_FP_STATE -DCAPYOS_HELLO_FP_TIMER'
	$(MAKE) iso-uefi TOOLCHAIN64=elf ISO_REUSE_X64_VARIANT=1 \
	  ISO_IMG_EFI=$(BUILD)/ci/CapyOS-Smoke-FP-Timer-UEFI.iso \
	  ISO_LAST_BUILT_FILE=$(BUILD)/ci/CapyOS-Smoke-FP-Timer-UEFI.last-built.txt
	$(MAKE) manifest64 TOOLCHAIN64=elf
	python3 tools/scripts/smoke_x64_preemptive_user_2task.py --fp-preemptive \
	  --log build/ci/smoke_x64_fp_timer.log \
	  --debugcon-log build/ci/smoke_x64_fp_timer.debugcon.log \
	  --disk build/ci/smoke_x64_fp_timer.img --timeout 90

.PHONY: smoke-x64-fp-context
smoke-x64-fp-context:
	@echo "Executando smoke x64 de contexto FP/SIMD por tarefa..."
	# The variant fingerprint rebuilds affected objects without deleting the
	# canonical installer or earlier test evidence.
	$(MAKE) all64 TOOLCHAIN64=elf EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO -DCAPYOS_BOOT_RUN_TWO_BUSY -DCAPYOS_FP_CONTEXT_SMOKE' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_BUSY -DCAPYOS_HELLO_FP_STATE'
	$(MAKE) iso-uefi TOOLCHAIN64=elf ISO_REUSE_X64_VARIANT=1 \
		ISO_IMG_EFI=$(BUILD)/ci/CapyOS-Smoke-FP-UEFI.iso \
		ISO_LAST_BUILT_FILE=$(BUILD)/ci/CapyOS-Smoke-FP-UEFI.last-built.txt
	$(MAKE) manifest64 TOOLCHAIN64=elf
	python3 tools/scripts/smoke_x64_preemptive_user_2task.py \
	  --fp-full \
	  --log build/ci/smoke_x64_fp_context.log \
	  --debugcon-log build/ci/smoke_x64_fp_context.debugcon.log \
	  --disk build/ci/smoke_x64_fp_context.img \
	  $(SMOKE_X64_FP_CONTEXT_ARGS)

# M5 phase A.7: SYS_FORK + CoW end-to-end smoke.
# Builds the kernel with `-DCAPYOS_PREEMPTIVE_SCHEDULER
# -DCAPYOS_BOOT_RUN_HELLO` and userland `hello` with
# `-DCAPYOS_HELLO_FORK`. The hello binary calls `capy_fork()` once
# and both branches loop forever emitting distinct markers via
# SYS_WRITE. The smoke asserts BOTH `[fork-parent]` AND
# `[fork-child]` markers appear at least N times in the debugcon
# log -- the canonical end-to-end proof that:
#
#   1. SYS_FORK returns +PID in the parent and 0 in the child.
#   2. The kernel arms the child task via the synthetic IRET frame
#      builder so it iretqs into ring 3 at the parent's saved RIP/RSP.
#   3. CoW page faults from BOTH branches are handled correctly
#      (each writes to its own stack page after fork).
#   4. The scheduler keeps both tasks runnable under preemption.
#
# `make clean` is forced for the same reason as the preemptive
# smokes: per-source .d files do not track preprocessor macros.
smoke-x64-fork-cow:
	@echo "Executando smoke test x64 (SYS_FORK + CoW)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_FORK'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_fork_cow.py $(SMOKE_X64_FORK_COW_ARGS)

# M5 phase B.7: SYS_EXEC end-to-end smoke. Builds the kernel with
# `-DCAPYOS_BOOT_RUN_HELLO` and userland `hello` with
# `-DCAPYOS_HELLO_EXEC`. The hello binary writes [before-exec],
# then calls capy_exec("/bin/exectarget"); the kernel resolves the
# path against embedded_progs, replaces the AS, and lands sysret
# at exectarget's _start, which writes [exec-ok] and exits.
#
# Validates end-to-end:
#   1. embedded_progs_lookup correctly maps "/bin/exectarget" to
#      the second embedded blob.
#   2. process_exec_replace builds the new AS, loads the new ELF,
#      and reloads CR3.
#   3. sys_exec rewrites the syscall return frame so sysret jumps
#      to the new entry point with a fresh user RSP.
#   4. The new program runs in ring 3 against the new AS without
#      reusing any state from hello.
smoke-x64-exec:
	@echo "Executando smoke test x64 (SYS_EXEC)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_BOOT_RUN_HELLO' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_EXEC'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_exec.py $(SMOKE_X64_EXEC_ARGS)

# M5 phase C.5: SYS_FORK + SYS_WAIT + SYS_EXIT smoke. Builds the
# kernel with `-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO`
# and userland `hello` with `-DCAPYOS_HELLO_FORKWAIT`. The hello
# binary forks once; the child writes [child-running] and
# capy_exit(42); the parent capy_wait()s and writes [parent-reaped]
# (status==42) or [parent-bad-status] otherwise.
#
# Validates end-to-end:
#   1. SYS_EXIT routes through process_exit and flips the child to
#      PROC_STATE_ZOMBIE (otherwise the parent's wait would spin).
#   2. process_wait correctly walks process_by_pid + busy-yield +
#      reads exit_code + reaps the slot.
#   3. The child's exit code propagates byte-perfect through
#      task_exit -> process_exit -> child->exit_code -> *status.
smoke-x64-fork-wait:
	@echo "Executando smoke test x64 (SYS_FORK + SYS_WAIT)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_FORKWAIT'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_fork_wait.py $(SMOKE_X64_FORK_WAIT_ARGS)

# M5 phase D: SYS_PIPE + fork inheritance smoke. Builds the kernel
# with `-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO` and
# userland `hello` with `-DCAPYOS_HELLO_PIPE`. The hello binary
# pipes "ping" from child to parent and writes [pipe-ok] on
# successful round-trip.
smoke-x64-pipe:
	@echo "Executando smoke test x64 (SYS_PIPE + fork)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_PIPE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_pipe.py $(SMOKE_X64_PIPE_ARGS)

# M5 phase F: multi-process fault isolation smoke. Builds the kernel
# with `-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO` and
# userland `hello` with `-DCAPYOS_HELLO_FORK_CRASH`. Hello forks; the
# child segfaults via NULL deref; the parent's wait() returns the
# 128+vector exit code and emits [parent-saw-crash]. The kernel
# MUST NOT panic.
smoke-x64-fork-crash:
	@echo "Executando smoke test x64 (fork + crash isolation)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO' \
	              EXTRA_USERLAND_CFLAGS='-DCAPYOS_HELLO_FORK_CRASH'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_fork_crash.py $(SMOKE_X64_FORK_CRASH_ARGS)

# M5 phase E.6: capysh interactive shell smoke. Builds the kernel
# with `-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO
# -DCAPYOS_BOOT_RUN_CAPYSH`. The kernel boots straight into capysh
# (the embedded /bin/capysh binary). The harness drives QEMU's HMP
# monitor via a unix socket to type a script (`help`, `pid`,
# `exectarget`, `exit`) and validates the corresponding markers
# show up on the debug console.
#
# Validates end-to-end:
#   1. stdin_buf surfaces keyboard bytes to user space.
#   2. SYS_READ fd 0 blocks correctly until input arrives.
#   3. capysh's parser dispatches builtins (help / pid / exectarget /
#      exit) without falling through to "unknown".
#   4. The `exectarget` builtin completes a fork+exec+wait round-trip
#      with the embedded /bin/exectarget binary (proves A+B+C still
#      compose correctly under the shell).
smoke-x64-capysh:
	@echo "Executando smoke test x64 (capysh shell)..."
	$(MAKE) clean
	$(MAKE) all64 EXTRA_CFLAGS64='-DCAPYOS_PREEMPTIVE_SCHEDULER -DCAPYOS_BOOT_RUN_HELLO -DCAPYOS_BOOT_RUN_CAPYSH'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_capysh.py $(SMOKE_X64_CAPYSH_ARGS)

# Sessao 6 (2026-05-05): target legado de spawn do navegador erradicado.
# Sera reaberto somente por adaptador versionado na etapa correta, com
# seu proprio smoke harness.

# M4 phase 9: aggregate target that runs the FULL preemptive
# scheduler smoke matrix end-to-end. Exists so CI can invoke a
# single Make target instead of listing every smoke individually,
# and so a developer can sanity-check the entire 8a..8f stack
# against a known QEMU/OVMF environment with one command.
#
# Each sub-smoke does its own `make clean` + `make all64` with the
# right `EXTRA_CFLAGS64` because the per-source `.d` files do not
# track preprocessor macros. The aggregate therefore re-builds the
# kernel four times; this is the price of macro-gated boot
# variants and matches the trade-off the existing smokes already
# accept individually.
smoke-x64-preemptive-all:
	@echo "Executando suite completa de smokes preemptivos M4..."
	$(MAKE) smoke-x64-preemptive
	$(MAKE) smoke-x64-preemptive-demo
	$(MAKE) smoke-x64-preemptive-user
	$(MAKE) smoke-x64-preemptive-user-2task
	@echo "[ok] Suite preemptiva completa passou."

.PHONY: smoke-x64-qemu-installer-no-uart
smoke-x64-qemu-installer-no-uart: all64 iso-uefi manifest64
	@echo "Executando regressao QEMU/UEFI do instalador sem UART..."
	python3 tools/scripts/smoke_x64_qemu_installer_no_uart.py \
		$(SMOKE_X64_QEMU_INSTALLER_NO_UART_ARGS)

.PHONY: smoke-x64-vmware-installer-no-uart
smoke-x64-vmware-installer-no-uart: all64 iso-uefi manifest64
	@echo "Executando regressao VMware/UEFI do instalador sem UART..."
	@ISO_PATH="$$(cat $(BUILD)/CapyOS-Installer-UEFI.last-built.txt)"; \
	SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_installer_no_uart.py)"; \
	ISO_WIN="$$(wslpath -w "$$ISO_PATH")"; \
	py.exe -3 "$$SCRIPT_WIN" --iso "$$ISO_WIN" \
		$(SMOKE_X64_VMWARE_INSTALLER_NO_UART_ARGS)

.PHONY: smoke-x64-vmware-installer-no-uart-existing-iso
smoke-x64-vmware-installer-no-uart-existing-iso:
	@if [ -z "$(EXISTING_ISO)" ] || [ ! -f "$(EXISTING_ISO)" ]; then echo "[err] informe EXISTING_ISO=<ISO existente>"; exit 2; fi
	@echo "Executando regressao VMware/UEFI sem UART no ISO exato existente..."
	@SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_installer_no_uart.py)"; \
	ISO_WIN="$$(wslpath -w "$(EXISTING_ISO)")"; \
	py.exe -3 "$$SCRIPT_WIN" --iso "$$ISO_WIN" \
		$(SMOKE_X64_VMWARE_INSTALLER_NO_UART_ARGS)

smoke-x64-iso: smoke-x64-qemu-installer-no-uart
	@echo "Executando smoke test da ISO oficial (instalacao + reboot + persistencia)..."
	python3 tools/scripts/smoke_x64_iso_install.py $(SMOKE_X64_ISO_ARGS)

.PHONY: smoke-x64-vmware-installer-wizard
smoke-x64-vmware-installer-wizard: all64 iso-uefi manifest64
	@echo "Executando gate oficial VMware+UEFI+E1000 do installer wizard..."
	@ISO_PATH="$$(cat $(BUILD)/CapyOS-Installer-UEFI.last-built.txt)"; \
	SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_installer.py)"; \
	ISO_WIN="$$(wslpath -w "$$ISO_PATH")"; \
	py.exe -3 "$$SCRIPT_WIN" --iso "$$ISO_WIN" $(SMOKE_X64_VMWARE_INSTALLER_ARGS)

.PHONY: smoke-x64-vmware-installer-wizard-existing-iso
smoke-x64-vmware-installer-wizard-existing-iso:
	@if [ -z "$(EXISTING_ISO)" ] || [ ! -f "$(EXISTING_ISO)" ]; then echo "[err] informe EXISTING_ISO=<ISO existente>"; exit 2; fi
	@echo "Executando gate VMware do installer wizard no ISO exato existente..."
	@SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_installer.py)"; \
	ISO_WIN="$$(wslpath -w "$(EXISTING_ISO)")"; \
	py.exe -3 "$$SCRIPT_WIN" --iso "$$ISO_WIN" $(SMOKE_X64_VMWARE_INSTALLER_ARGS)

.PHONY: smoke-x64-vmware-pkg-install
smoke-x64-vmware-pkg-install:
	$(MAKE) iso-uefi-local-modules TOOLCHAIN64="$(TOOLCHAIN64)" \
	  LOCAL_MODULES_WORKSPACE="$(LOCAL_MODULES_WORKSPACE)" \
	  LOCAL_MODULES_REPOS="$(LOCAL_MODULES_REPOS)"
	@echo "Executando gate VMware Etapa 9: install FULL + reboot + persistencia..."
	@ISO_PATH="$$(cat $(BUILD)/CapyOS-Installer-UEFI.last-built.txt)"; \
	SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_installer.py)"; \
	ISO_WIN="$$(wslpath -w "$$ISO_PATH")"; \
	py.exe -3 "$$SCRIPT_WIN" --iso "$$ISO_WIN" \
	  --module-profile full --require-module-install --require-desktop-after-login \
	  --evidence build/ci/vmware-pkg-install-evidence.manifest \
	  $(SMOKE_X64_VMWARE_INSTALLER_ARGS)

.PHONY: smoke-x64-qemu-installer-wizard
smoke-x64-qemu-installer-wizard: all64 iso-uefi manifest64
	@echo "Executando preflight QEMU multi-disco do installer wizard..."
	python3 tools/scripts/smoke_x64_iso_install.py \
		--guard-disk build/ci/smoke_x64_iso_install.guard.img \
		--guard-disk-size 3G \
		--target-selection 1 \
		$(SMOKE_X64_ISO_ARGS)

# ── Etapa 8: signed A/B update gate (alpha.319) ─────────────────────────────
# Proves the whole persistent update lifecycle end to end: a signed manifest is
# fetched over HTTP, its payload verified and written to the inactive slot, the
# loader consumes the single attempt, the boot confirms health, and a second
# cycle left unconfirmed is rolled back by the loader and reported.
#
# The production trust anchor is an offline key, so each run generates a
# throwaway Ed25519 keypair and rebuilds the kernel with it. The lab kernel is
# NOT shippable: `iso-uefi` refuses it outside ISO_REUSE_X64_VARIANT=1 and the
# variant fingerprint rebuilds the official kernel afterwards. The publish-side
# proof with the production key stays an operator step (see
# docs/operations/etapa-8-signed-update-playbook.md).
UPDATE_AB_LAB_ENV := $(BUILD)/ci/update-ab/lab.env
UPDATE_AB_PUBLISHED_AT ?= $(shell date -u +%Y-%m-%d)
# The runtime seeds its anti-downgrade baseline from CAPYOS_VERSION_FULL, so the
# lab manifest must declare a strictly newer prerelease number than this.
CAPYOS_RUNTIME_VERSION := $(shell sed -n 's/^#define CAPYOS_VERSION_FULL  *"\(.*\)"$$/\1/p' include/core/version.h)

.PHONY: update-ab-selftest
update-ab-selftest:
	@echo "Executando contrato host do gate de update A/B assinado..."
	python3 tools/scripts/test_update_ab_contract.py
	python3 tools/scripts/verify_update_manifest.py --self-test

.PHONY: smoke-x64-qemu-update-ab
smoke-x64-qemu-update-ab:
	@echo "Preflight QEMU do ciclo A/B assinado (fetch->apply->reboot->confirm->rollback)..."
	python3 tools/scripts/update_ab_lab_config.py --provider qemu --out $(UPDATE_AB_LAB_ENV)
	@set -e; . $(UPDATE_AB_LAB_ENV); \
	$(MAKE) all64 iso-uefi manifest64 \
		CAPYOS_UPDATE_LAB_TRUST_KEY_HEX="$$LAB_PUBLIC_KEY_HEX" \
		CAPYOS_UPDATE_LAB_MANIFEST_URL="$$LAB_MANIFEST_URL" \
		ISO_REUSE_X64_VARIANT=1; \
	python3 tools/scripts/smoke_x64_qemu_update_ab.py \
		--iso "$(SMOKE_ISO_IMG_EFI)" \
		--private-key "$$LAB_PRIVATE_KEY" \
		--expected-public-key-hex "$$LAB_PUBLIC_KEY_HEX" \
		--host "$$LAB_HOST" \
		--current-version $(CAPYOS_RUNTIME_VERSION) \
		--published-at $(UPDATE_AB_PUBLISHED_AT) \
		$(SMOKE_X64_UPDATE_AB_ARGS)

.PHONY: smoke-x64-vmware-update-ab
smoke-x64-vmware-update-ab:
	@echo "Executando gate VMware+UEFI+E1000 de laboratorio do ciclo A/B assinado..."
	python3 tools/scripts/update_ab_lab_config.py --provider vmware --out $(UPDATE_AB_LAB_ENV)
	@set -e; . $(UPDATE_AB_LAB_ENV); \
	$(MAKE) all64 iso-uefi manifest64 \
		CAPYOS_UPDATE_LAB_TRUST_KEY_HEX="$$LAB_PUBLIC_KEY_HEX" \
		CAPYOS_UPDATE_LAB_MANIFEST_URL="$$LAB_MANIFEST_URL" \
		ISO_REUSE_X64_VARIANT=1; \
	ISO_PATH="$$(cat $(SMOKE_ISO_LAST_BUILT_FILE))"; \
	SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_update_ab.py)"; \
	ISO_WIN="$$(wslpath -w "$$ISO_PATH")"; \
	KEY_WIN="$$(wslpath -w "$$LAB_PRIVATE_KEY")"; \
	py.exe -3 "$$SCRIPT_WIN" --iso "$$ISO_WIN" \
		--private-key "$$KEY_WIN" \
		--expected-public-key-hex "$$LAB_PUBLIC_KEY_HEX" \
		--host "$$LAB_HOST" \
		--current-version $(CAPYOS_RUNTIME_VERSION) \
		--published-at $(UPDATE_AB_PUBLISHED_AT) \
		$(SMOKE_X64_VMWARE_UPDATE_AB_ARGS)

# Post-promotion production proof. Unlike the hermetic target above, this never
# builds or signs material and never receives a private key. It installs the
# exact released predecessor ISO, verifies copies downloaded from the public
# release, and makes the guest consume GitHub's public Latest route over HTTPS.
.PHONY: smoke-x64-vmware-update-ab-production-existing-iso
smoke-x64-vmware-update-ab-production-existing-iso:
	@if [ -z "$(EXISTING_ISO)" ] || [ ! -f "$(EXISTING_ISO)" ]; then echo "[err] informe EXISTING_ISO=<ISO predecessora publicada>"; exit 2; fi
	@if [ -z "$(PRODUCTION_PREDECESSOR_VERSION)" ]; then echo "[err] informe PRODUCTION_PREDECESSOR_VERSION=<versao da ISO>"; exit 2; fi
	@if [ -z "$(PRODUCTION_PREDECESSOR_ISO_SHA256)" ]; then echo "[err] informe PRODUCTION_PREDECESSOR_ISO_SHA256=<sha256 publicado da ISO>"; exit 2; fi
	@if [ -z "$(PRODUCTION_MANIFEST)" ] || [ ! -f "$(PRODUCTION_MANIFEST)" ]; then echo "[err] informe PRODUCTION_MANIFEST=<latest.ini publico>"; exit 2; fi
	@if [ -z "$(PRODUCTION_PAYLOAD)" ] || [ ! -f "$(PRODUCTION_PAYLOAD)" ]; then echo "[err] informe PRODUCTION_PAYLOAD=<capyos64.bin publico>"; exit 2; fi
	@echo "Executando gate VMware A/B de producao sobre assets publicos exatos..."
	@SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_update_ab.py)"; \
	ISO_WIN="$$(wslpath -w "$(EXISTING_ISO)")"; \
	MANIFEST_WIN="$$(wslpath -w "$(PRODUCTION_MANIFEST)")"; \
	PAYLOAD_WIN="$$(wslpath -w "$(PRODUCTION_PAYLOAD)")"; \
	py.exe -3 "$$SCRIPT_WIN" --production --iso "$$ISO_WIN" \
		--current-version "$(PRODUCTION_PREDECESSOR_VERSION)" \
		--expected-iso-sha256 "$(PRODUCTION_PREDECESSOR_ISO_SHA256)" \
		--production-manifest "$$MANIFEST_WIN" \
		--production-payload "$$PAYLOAD_WIN" \
		$(SMOKE_X64_VMWARE_UPDATE_AB_PRODUCTION_ARGS)

.PHONY: smoke-x64-iso-modules-net
# Networked full-install regression gate (alpha.287): builds the ISO and runs
# the official install smoke with profile=full + real QEMU user-net (SLIRP NAT)
# so the first-boot bootstrap fetches the aggregated index + payloads over
# DNS+TLS+redirect, then asserts the modules actually installed. Guards the bug
# class fixed in alpha.286 (sin_addr byte-order). Needs outbound network.
SMOKE_X64_MODULES_INDEX_URL ?= https://github.com/henriquefarisco/CapyOS/releases/download/modules-capyos-base-v3-r2/modules-index.txt
smoke-x64-iso-modules-net: all64 iso-uefi manifest64
	@echo "Gate de download real de modulos (instalacao completa networked)..."
	python3 tools/scripts/smoke_x64_iso_install.py --module-profile full --first-boot-net --require-module-install --require-desktop-after-login --modules-index-url $(SMOKE_X64_MODULES_INDEX_URL) --step-timeout 300 $(SMOKE_X64_ISO_ARGS)
	@if grep -q "Install complete" build/ci/smoke_x64_iso_install.boot1.debugcon.log; then echo "[ok] download real de modulos validado (Install complete)"; else echo "[FAIL] modulos nao instalaram no full-install networked"; exit 1; fi

# Host-side GPT/ESP/BOOT audit for installed disks or disk images.
# Usage:
#   make inspect-disk IMG=build/disk-gpt.img
#   make inspect-disk IMG=/mnt/c/.../CapyOSGenII.vhd
.PHONY: inspect-disk
inspect-disk:
	@if [ -z "$(IMG)" ]; then echo "Usage: make inspect-disk IMG=build/disk-gpt.img"; exit 2; fi
	python3 tools/scripts/inspect_disk.py "$(IMG)"

$(TEST_BIN): $(TEST_SRCS) include/boot/installer_input_policy.h include/boot/gpt_types.h include/boot/gpt_identity.h include/boot/boot_slot.h include/boot/boot_slot_store.h include/boot/boot_slot_block_provider.h include/arch/x86_64/storage_boot_provider_policy.h include/fs/block.h include/drivers/storage/ata_status.h include/drivers/nvme/nvme_commands.h src/boot/internal/boot_slot_internal.h | $(BUILD)
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(TEST_SRCS)

clean:
	@if [ ! -d "$(BUILD)" ]; then exit 0; fi; \
	ISO_LOCKED=0; \
	if [ -e "$(ISO_IMG_EFI)" ] && ! rm -f "$(ISO_IMG_EFI)" 2>/dev/null; then \
		ISO_LOCKED=1; \
		echo "[warn] Nao foi possivel remover $(ISO_IMG_EFI) durante clean (provavel lock no host/Hyper-V). Preservando a ISO e limpando o restante de $(BUILD)."; \
	fi; \
	if [ "$$ISO_LOCKED" -eq 0 ]; then \
		rm -rf "$(BUILD)"; \
	else \
		find "$(BUILD)" -mindepth 1 -maxdepth 1 ! -path "$(ISO_IMG_EFI)" -exec rm -rf {} +; \
		rmdir "$(BUILD)" 2>/dev/null || true; \
	fi
.PHONY: all all64 iso-uefi manifest64 release-checksums verify-release-checksums disk-gpt provision-vhd legacy-disabled clean test layout-audit layout-audit-report version-audit boot-perf-baseline boot-perf-baseline-selftest check-toolchain release-check smoke-x64-cli smoke-x64-boot-perf smoke-x64-vmware-dhcp smoke-x64-vmware-gui-session smoke-x64-vmware-mouse-events smoke-x64-vmware-usb-hid-keyboard smoke-x64-vmware-storage-resilience smoke-x64-vmware-scheduler-fairness smoke-x64-vmware-compositor-damage-track smoke-x64-vmware-thread-crash-survives smoke-x64-vmware-etapa-4 smoke-x64-cli-nvme smoke-x64-hello-user smoke-x64-hello-segfault smoke-x64-preemptive smoke-x64-preemptive-demo smoke-x64-preemptive-user smoke-x64-preemptive-user-2task smoke-x64-preemptive-all smoke-x64-fork-cow smoke-x64-exec smoke-x64-fork-wait smoke-x64-pipe smoke-x64-fork-crash smoke-x64-capysh smoke-x64-capyai smoke-x64-qemu-capyai-gui-async smoke-x64-qemu-installer-no-uart smoke-x64-iso inspect-disk capylibc hello-elf hello-blob exectarget-elf exectarget-blob capysh-elf capysh-blob

-include $(CAPYOS64_DEPS) $(UEFI_LOADER_DEPS) $(CAPYGFX_OBJS:.o=.d)

.PHONY: test-acpi-power test-wifi smoke-x64-qemu-acpi-power smoke-x64-qemu-acpi-battery smoke-x64-vmware-acpi-power smoke-x64-vmware-acpi-battery-readout smoke-x64-vmware-wifi-dhcp-roundtrip
test-acpi-power:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c99 -Wall -Wextra -Werror -Iinclude -Isrc/drivers/acpi $(ACPI_TEST_FLAGS) -DACPI_TABLES_TEST_MAIN tests/drivers/test_acpi_tables.c src/drivers/acpi/acpi_tables.c src/drivers/acpi/acpi.c src/drivers/acpi/acpi_aml.c src/drivers/acpi/acpi_aml_eval.c src/drivers/acpi/acpi_ec.c src/drivers/acpi/acpi_power_devices.c src/drivers/acpi/acpi_s3.c -o $(BUILD)/tests/acpi_power_tests
	$(BUILD)/tests/acpi_power_tests
	$(HOST_CC) -std=c99 -Wall -Wextra -Werror -Iinclude -Isrc/drivers/acpi $(ACPI_TEST_FLAGS) tests/drivers/test_acpi_aml.c src/drivers/acpi/acpi_aml.c src/drivers/acpi/acpi_aml_eval.c -o $(BUILD)/tests/acpi_aml_tests
	$(BUILD)/tests/acpi_aml_tests
	$(HOST_CC) -std=c99 -Wall -Wextra -Werror -Iinclude -Isrc/drivers/acpi $(ACPI_TEST_FLAGS) tests/drivers/test_acpi_ec_battery.c src/drivers/acpi/acpi_tables.c src/drivers/acpi/acpi_aml.c src/drivers/acpi/acpi_aml_eval.c src/drivers/acpi/acpi_ec.c src/drivers/acpi/acpi_power_devices.c -o $(BUILD)/tests/acpi_ec_battery_tests
	$(BUILD)/tests/acpi_ec_battery_tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinclude -Isrc/drivers/acpi $(ACPI_TEST_FLAGS) -DACPI_S3_TEST_MAIN tests/drivers/test_acpi_s3.c src/drivers/acpi/acpi_s3.c src/drivers/acpi/acpi_tables.c src/drivers/acpi/acpi_aml.c src/drivers/acpi/acpi_aml_eval.c -o $(BUILD)/tests/acpi_s3_tests
	$(BUILD)/tests/acpi_s3_tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Iinclude -I../CapyUI/src/desktop -I../CapyUI/src/widget -DCAPYOS_HAVE_CAPYUI_WIDGET $(ACPI_TEST_FLAGS) tests/gui/test_taskbar_battery_tray.c ../CapyUI/src/desktop/taskbar.c ../CapyUI/src/desktop/taskbar_display_list.c -o $(BUILD)/tests/taskbar_battery_tray_tests
	$(BUILD)/tests/taskbar_battery_tray_tests
	python3 tools/scripts/test_acpi_ssdt_fixture.py
	$(HOST_CC) $(EFI_CFLAGS) -ffunction-sections -fdata-sections $(ACPI_TEST_FLAGS) tests/boot/test_uefi_acpi.c src/boot/uefi_loader/acpi_log_gop.c -Wl,--gc-sections -L$(EFI_LIB_DIR) -lefi -lgnuefi -o $(BUILD)/tests/uefi_acpi_tests
	$(BUILD)/tests/uefi_acpi_tests

WIFI_TEST_BEARSSL = \
	third_party/bearssl/src/codec/ccopy.c \
	third_party/bearssl/src/codec/dec32be.c \
	third_party/bearssl/src/codec/enc32be.c \
	third_party/bearssl/src/hash/sha1.c \
	third_party/bearssl/src/hash/sha2small.c \
	third_party/bearssl/src/mac/hmac.c \
	third_party/bearssl/src/symcipher/aes_common.c \
	third_party/bearssl/src/symcipher/aes_ct.c \
	third_party/bearssl/src/symcipher/aes_ct_enc.c \
	third_party/bearssl/src/symcipher/aes_ct_dec.c \
	third_party/bearssl/src/symcipher/aes_ct_cbcenc.c \
	third_party/bearssl/src/symcipher/aes_ct_cbcdec.c \
	third_party/bearssl/src/ec/ec_p256_m31.c

WIFI_TEST_FLAGS = -fsanitize=address,undefined -fno-omit-frame-pointer -DUNIT_TEST -DBR_LE_UNALIGNED=0 -DBR_BE_UNALIGNED=0 -DBR_AES_X86NI=0 -DBR_SSE2=0 -Iinclude -Isrc -Ithird_party/bearssl/inc -Ithird_party/bearssl/src

test-wifi:
	@mkdir -p $(BUILD)/tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror $(WIFI_TEST_FLAGS) tests/net/test_wifi_crypto.c src/net/wifi/wpa_crypto.c src/net/wifi/wifi_ccmp.c src/net/wifi/wpa3_sae.c src/net/wifi/wpa_supplicant.c src/net/wifi/wifi_80211.c $(WIFI_TEST_BEARSSL) -o $(BUILD)/tests/wifi_crypto_tests
	$(BUILD)/tests/wifi_crypto_tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror $(WIFI_TEST_FLAGS) tests/net/test_wifi_wpa_stack.c src/net/wifi/wpa_crypto.c src/net/wifi/wifi_ccmp.c src/net/wifi/wpa3_sae.c src/net/wifi/wpa_supplicant.c src/net/wifi/wifi_80211.c src/net/wifi/wifi_core.c src/drivers/net/rtl8821ce.c src/net/core/stack_services.c src/net/core/ipv6_addr.c src/net/core/dhcp_options.c src/net/core/stack_utils.c src/net/services/dns.c $(WIFI_TEST_BEARSSL) -o $(BUILD)/tests/wifi_wpa_stack_tests
	$(BUILD)/tests/wifi_wpa_stack_tests

test: test-acpi-power test-wifi

smoke-x64-qemu-acpi-power:
	$(MAKE) all64
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_cli.py --check-acpi-power --require-shell --log build/ci/smoke_x64_qemu_acpi_power.log --disk build/ci/smoke_x64_qemu_acpi_power.img $(SMOKE_X64_ACPI_POWER_ARGS)

smoke-x64-qemu-acpi-battery:
	$(MAKE) all64
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/acpi_ssdt_fixture.py --out build/ci/acpi_battery_ssdt.aml
	python3 tools/scripts/smoke_x64_cli.py --check-acpi-battery --acpi-table build/ci/acpi_battery_ssdt.aml --require-shell --log build/ci/smoke_x64_qemu_acpi_battery.log --disk build/ci/smoke_x64_qemu_acpi_battery.img $(SMOKE_X64_ACPI_BATTERY_ARGS)

.PHONY: smoke-x64-qemu-acpi-s3
smoke-x64-qemu-acpi-s3:
	$(MAKE) all64
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_acpi_s3.py --log build/ci/smoke_x64_qemu_acpi_s3.log --disk build/ci/smoke_x64_qemu_acpi_s3.img $(SMOKE_X64_ACPI_S3_ARGS)

.PHONY: smoke-x64-qemu-smp smoke-x64-vmware-smp
smoke-x64-qemu-smp: iso-uefi
	python3 tools/scripts/smoke_x64_smp.py --provider qemu --iso "$$(cat $(BUILD)/CapyOS-Installer-UEFI.last-built.txt)"

smoke-x64-vmware-smp: iso-uefi
	python3 tools/scripts/smoke_x64_smp.py --provider vmware --iso "$$(cat $(BUILD)/CapyOS-Installer-UEFI.last-built.txt)"

.PHONY: smp-desktop-artifact smoke-x64-smp-desktop
SMP_DESKTOP_BUILD ?= build/ci/smp-desktop
SMP_DESKTOP_ISO := $(SMP_DESKTOP_BUILD)/ci/CapyOS-Smoke-Media-Player-UEFI.iso
smp-desktop-artifact:
	$(MAKE) media-player-artifact BUILD="$(SMP_DESKTOP_BUILD)" \
		MEDIA_PLAYER_SMOKE_FLAGS='$(MEDIA_PLAYER_SMOKE_FLAGS) -DCAPYOS_SMP_LOAD_SMOKE -DCAPYOS_DESKTOP_LOAD_SMOKE' \
		EXTRA_USERLAND_CFLAGS='-DCAPYGFX_DESKTOP_LOAD_SMOKE $(if $(SMP_DESKTOP_HTTP),-DCAPYGFX_DESKTOP_LOAD_HTTP=\"$(SMP_DESKTOP_HTTP)\")'

smoke-x64-smp-desktop: smp-desktop-artifact
	python3 tools/scripts/smoke_x64_smp.py --iso "$(SMP_DESKTOP_ISO)" --require-desktop

.PHONY: antifreeze-smoke-artifact smoke-x64-qemu-antifreeze-container smoke-x64-vmware-antifreeze-container smoke-x64-vmware-smp-stress compositor-v2-smoke-artifact smoke-x64-qemu-virtio-gpu-effects smoke-x64-vmware-compositor-60fps
COMPOSITOR_V2_BUILD ?= build/ci/compositor-v2-smoke
COMPOSITOR_V2_ISO := $(COMPOSITOR_V2_BUILD)/ci/CapyOS-Smoke-Media-Player-UEFI.iso
compositor-v2-smoke-artifact:
	$(MAKE) media-player-artifact BUILD="$(COMPOSITOR_V2_BUILD)" \
		CAPYOS_COMPOSITOR_V2_SMOKE=1 \
		MEDIA_PLAYER_SMOKE_FLAGS='$(MEDIA_PLAYER_SMOKE_FLAGS) -DCAPYOS_SMP_LOAD_SMOKE -DCAPYOS_COMPOSITOR_V2_SMOKE'

smoke-x64-qemu-virtio-gpu-effects: compositor-v2-smoke-artifact
	python3 tools/scripts/smoke_x64_compositor_v2.py --provider qemu --gpu both --iso "$(COMPOSITOR_V2_ISO)"

smoke-x64-vmware-compositor-60fps: compositor-v2-smoke-artifact
	python3 tools/scripts/smoke_x64_compositor_v2.py --provider vmware --iso "$(COMPOSITOR_V2_ISO)"

ANTIFREEZE_BUILD ?= build/ci/antifreeze-smoke
ANTIFREEZE_ISO := $(ANTIFREEZE_BUILD)/ci/CapyOS-Smoke-Media-Player-UEFI.iso
antifreeze-smoke-artifact:
	$(MAKE) media-player-artifact BUILD="$(ANTIFREEZE_BUILD)" \
		CAPYOS_ANTIFREEZE_SMOKE=1 \
		MEDIA_PLAYER_SMOKE_FLAGS='$(MEDIA_PLAYER_SMOKE_FLAGS) -DCAPYOS_SMP_LOAD_SMOKE -DCAPYOS_ANTIFREEZE_SMOKE'

smoke-x64-qemu-antifreeze-container: antifreeze-smoke-artifact
	python3 tools/scripts/smoke_x64_antifreeze.py --provider qemu --iso "$(ANTIFREEZE_ISO)"

smoke-x64-vmware-antifreeze-container: antifreeze-smoke-artifact
	python3 tools/scripts/smoke_x64_antifreeze.py --provider vmware --iso "$(ANTIFREEZE_ISO)"

CAPYLANG_SMOKE_BUILD ?= build/ci/capylang-smoke
CAPYLANG_SMOKE_ISO := $(CAPYLANG_SMOKE_BUILD)/ci/CapyOS-Smoke-CapyLang-UEFI.iso
.PHONY: capylang-smoke-artifact smoke-x64-qemu-capylang smoke-x64-vmware-capylang-container smoke-x64-vmware-capylang-bench-games
capylang-smoke-artifact:
	$(MAKE) capylang-elf BUILD="$(CAPYLANG_SMOKE_BUILD)" TOOLCHAIN64=host
	$(MAKE) all64 BUILD="$(CAPYLANG_SMOKE_BUILD)" TOOLCHAIN64=host PROFILE=full \
		CAPYOS_CAPYLANG_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_CAPYLANG_SMOKE'
	@mkdir -p "$(CAPYLANG_SMOKE_BUILD)/ci"
	$(MAKE) iso-uefi BUILD="$(CAPYLANG_SMOKE_BUILD)" TOOLCHAIN64=host PROFILE=full \
		ISO_REUSE_X64_VARIANT=1 CAPYOS_CAPYLANG_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_CAPYLANG_SMOKE' \
		ISO_IMG_EFI="$(CAPYLANG_SMOKE_ISO)" \
		ISO_LAST_BUILT_FILE="$(CAPYLANG_SMOKE_BUILD)/ci/CapyOS-Smoke-CapyLang-UEFI.last-built.txt"
	$(MAKE) manifest64 BUILD="$(CAPYLANG_SMOKE_BUILD)" TOOLCHAIN64=host PROFILE=full \
		CAPYOS_CAPYLANG_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_CAPYLANG_SMOKE'

smoke-x64-qemu-capylang: capylang-smoke-artifact
	python3 tools/scripts/smoke_x64_capylang.py --provider qemu --mode all --iso "$(CAPYLANG_SMOKE_ISO)"

smoke-x64-vmware-capylang-container: capylang-smoke-artifact
	python3 tools/scripts/smoke_x64_capylang.py --provider vmware --mode container --iso "$(CAPYLANG_SMOKE_ISO)"

smoke-x64-vmware-capylang-bench-games: capylang-smoke-artifact
	python3 tools/scripts/smoke_x64_capylang.py --provider vmware --mode bench-games --iso "$(CAPYLANG_SMOKE_ISO)"

smoke-x64-vmware-smp-stress:
	$(MAKE) iso-uefi
	python3 tools/scripts/smoke_x64_smp.py --provider vmware --iso "$$(cat $(BUILD)/CapyOS-Installer-UEFI.last-built.txt)"
	@VMNET1_IP="$$(ip -o -4 addr show vmnet1 2>/dev/null | awk '{print $$4}' | cut -d/ -f1 | head -n1)"; \
	if [ -z "$$VMNET1_IP" ]; then echo "[err] vmnet1 IPv4 not found"; exit 2; fi; \
	python3 tools/scripts/smoke_smp_http.py vmware --vmnet1 "$$VMNET1_IP"

smoke-x64-vmware-acpi-power:
	@if command -v wslpath >/dev/null 2>&1 && command -v py.exe >/dev/null 2>&1; then \
	  SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_acpi_power.py)"; \
	  py.exe -3 "$$SCRIPT_WIN" $(SMOKE_X64_VMWARE_ACPI_ARGS); \
	else \
	  python3 tools/scripts/smoke_x64_vmware_acpi_power.py $(SMOKE_X64_VMWARE_ACPI_ARGS); \
	fi

.PHONY: smoke-x64-vmware-acpi-s3
smoke-x64-vmware-acpi-s3:
	$(MAKE) all64
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	@if command -v wslpath >/dev/null 2>&1 && command -v py.exe >/dev/null 2>&1; then \
	  SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_acpi_s3.py)"; \
	  py.exe -3 "$$SCRIPT_WIN" $(SMOKE_X64_VMWARE_ACPI_S3_ARGS); \
	else \
	  python3 tools/scripts/smoke_x64_vmware_acpi_s3.py $(SMOKE_X64_VMWARE_ACPI_S3_ARGS); \
	fi

smoke-x64-vmware-acpi-battery-readout: smoke-x64-vmware-acpi-power

smoke-x64-vmware-wifi-dhcp-roundtrip:
	$(MAKE) all64
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	@if command -v wslpath >/dev/null 2>&1 && command -v py.exe >/dev/null 2>&1; then \
	  SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_wifi_cli.py)"; \
	  py.exe -3 "$$SCRIPT_WIN" $(SMOKE_X64_VMWARE_WIFI_ARGS); \
	else \
	  python3 tools/scripts/smoke_x64_vmware_wifi_cli.py $(SMOKE_X64_VMWARE_WIFI_ARGS); \
	fi

.PHONY: smoke-x64-qemu-browser-js-dom smoke-x64-vmware-browser-js-dom
smoke-x64-qemu-browser-js-dom:
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_BROWSER_JS_DOM_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_BROWSER_JS_DOM_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	python3 tools/scripts/smoke_x64_qemu_browser_js_dom.py $(SMOKE_X64_QEMU_BROWSER_JS_DOM_ARGS)

smoke-x64-vmware-browser-js-dom:
	$(MAKE) clean
	$(MAKE) all64 PROFILE=full CAPYOS_BROWSER_JS_DOM_SMOKE=1 EXTRA_CFLAGS64='-DCAPYOS_BROWSER_JS_DOM_SMOKE'
	$(MAKE) iso-uefi ISO_REUSE_X64_VARIANT=1
	$(MAKE) manifest64
	@if command -v wslpath >/dev/null 2>&1 && command -v py.exe >/dev/null 2>&1; then \
	  SCRIPT_WIN="$$(wslpath -w tools/scripts/smoke_x64_vmware_browser_js_dom.py)"; \
	  py.exe -3 "$$SCRIPT_WIN" $(SMOKE_X64_VMWARE_BROWSER_JS_DOM_ARGS); \
	else \
	  python3 tools/scripts/smoke_x64_vmware_browser_js_dom.py $(SMOKE_X64_VMWARE_BROWSER_JS_DOM_ARGS); \
	fi

.PHONY: test-capypkg-parallel
test-capypkg-parallel: $(BUILD)/tests/capypkg_parallel
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(BUILD)/tests/capypkg_parallel: tests/services/test_capypkg_parallel.c \
		src/services/capypkg/capypkg_fetch_pool.c src/security/sha256.c \
		src/net/services/http/https_stream.c src/net/services/http/http_chunked.c \
		src/net/services/http/url_request_builder.c src/net/services/http/redirect_download.c \
		include/services/capypkg_fetch_pool.h include/net/https_stream.h include/security/tls_poll.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -g -O1 -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(filter %.c,$^)

.PHONY: smoke-x64-qemu-parallel-install
smoke-x64-qemu-parallel-install:
	python3 -u tools/scripts/smoke_x64_qemu_parallel_install.py

.PHONY: smoke-x64-qemu-capyai-parallel
smoke-x64-qemu-capyai-parallel:
	python3 -u tools/scripts/smoke_x64_qemu_capyai_parallel.py --catalog "$(CAPYAI_FG_CATALOG)"

CAPYAI_PARALLEL_TEST_CATALOG := $(BUILD)/tests/capyai-parallel/functiongemma_fixture_catalog.h
CAPYAI_PARALLEL_TEST := $(BUILD)/tests/capyai-parallel/test_model_parallel

.PHONY: test-capyai-model-parallel
test-capyai-model-parallel: $(CAPYAI_PARALLEL_TEST)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $< "$(CAPYAI_DIR)/capyai/data/selector-full-v2"

$(CAPYAI_PARALLEL_TEST_CATALOG): tools/scripts/smoke_x64_qemu_capyai_parallel.py $(CAPYAI_FG_CATALOG)
	python3 $< --catalog "$(CAPYAI_FG_CATALOG)" --catalog-only "$@"

$(CAPYAI_PARALLEL_TEST): tests/services/test_capyai_model_parallel.c \
		src/services/capyai/capyai_model_store.c src/services/capypkg/capypkg_fetch_pool.c \
		src/fs/vfs/vfs.c $(wildcard src/fs/capyfs/runtime/*.c) $(CAPYFS_V3_HOST_SRCS) \
		src/fs/capyfs/capyfs_journal_integration.c src/fs/journal/journal.c \
		src/fs/cache/buffer_cache.c src/fs/storage/block_device.c \
		src/fs/fsck/fsck.c src/fs/fsck/fsck_geometry.c src/drivers/storage/block_error.c \
		src/security/sha256.c src/security/crypt.c $(CAPYAI_PARALLEL_TEST_CATALOG) \
		include/services/capyai_model_store.h include/services/capypkg_fetch_pool.h
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -DCAPYOS_FUNCTIONGEMMA_PARALLEL_SMOKE \
		-I$(dir $(CAPYAI_PARALLEL_TEST_CATALOG)) -I$(CAPYAI_DIR)/src/core \
		-ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ $(filter %.c,$^)

.PHONY: smoke-x64-vmware-installer-parallel smoke-x64-vmware-capyai-parallel
smoke-x64-vmware-installer-parallel: smoke-x64-vmware-capyai-parallel

smoke-x64-vmware-capyai-parallel:
	python3 -u tools/scripts/smoke_x64_qemu_capyai_parallel.py --vmware --catalog "$(CAPYAI_FG_CATALOG)"

.PHONY: test-modules-progress
test: test-modules-progress test-container-quotas test-smp-scheduler
test-modules-progress: $(BUILD)/tests/modules_progress
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

TEST_CONTAINER_QUOTAS_BIN := $(BUILD)/tests/container_quotas_tests
TEST_CONTAINER_QUOTAS_SRCS := \
	tests/kernel/test_container_quotas.c \
	tests/stubs/stub_kmem.c \
	tests/stubs/stub_vmm.c \
	src/kernel/container.c \
	src/kernel/container_oom.c \
	src/kernel/process.c \
	src/kernel/syscall_vfs_ext.c \
	src/kernel/futex.c \
	src/kernel/shm_ipc.c \
	src/kernel/task.c \
	src/kernel/scheduler.c \
	src/kernel/pipe.c \
	src/kernel/spinlock.c \
	src/memory/pmm.c \
	src/memory/pmm_refcount.c \
	src/memory/vmm_regions.c

.PHONY: test-container-quotas
test-container-quotas: $(TEST_CONTAINER_QUOTAS_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_CONTAINER_QUOTAS_BIN): $(TEST_CONTAINER_QUOTAS_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_CONTAINER_QUOTAS_SRCS)

TEST_SMP_SCHED_BIN := $(BUILD)/tests/smp_scheduler_tests
TEST_SMP_SCHED_SRCS := \
	tests/kernel/test_smp_scheduler.c \
	tests/stubs/stub_kmem.c \
	src/kernel/scheduler.c \
	src/kernel/task.c \
	src/kernel/spinlock.c

.PHONY: test-smp-scheduler
test-smp-scheduler: $(TEST_SMP_SCHED_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_SMP_SCHED_BIN): $(TEST_SMP_SCHED_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_SMP_SCHED_SRCS)

$(BUILD)/tests/modules_progress: tests/config/test_modules_progress.c \
		src/config/first_boot/modules_progress.c src/config/internal/modules_progress.h \
		src/util/kstring.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(filter %.c,$^)

TEST_VMM_PROTECT_BIN := $(BUILD)/tests/vmm_protect_tests
TEST_VMM_PROTECT_SRCS := \
	tests/kernel/test_vmm_protect.c \
	src/memory/vmm_protect.c \
	src/memory/vmm_protect_policy.c

.PHONY: test-vmm-protect
test-vmm-protect: $(TEST_VMM_PROTECT_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_VMM_PROTECT_BIN): $(TEST_VMM_PROTECT_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_VMM_PROTECT_SRCS)

TEST_ELF_STREAM_BIN := $(BUILD)/tests/elf_stream_tests
TEST_ELF_STREAM_SRCS := \
	tests/kernel/test_elf_stream.c \
	src/kernel/elf_stream_policy.c \
	src/memory/vmm_protect_policy.c

.PHONY: test-elf-stream
test-elf-stream: $(TEST_ELF_STREAM_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_ELF_STREAM_BIN): $(TEST_ELF_STREAM_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_ELF_STREAM_SRCS)

TEST_PKG_STREAM_BIN := $(BUILD)/tests/pkg_stream_install_tests
TEST_PKG_STREAM_SRCS := \
	tests/services/test_pkg_stream_install.c \
	src/services/pkg_stream_install.c \
	src/security/sha256.c \
	src/security/sha512.c \
	src/security/ed25519.c \
	src/security/ed25519_group.c \
	src/security/ed25519_encode.c \
	src/security/ed25519_scalar.c \
	src/security/fe25519.c

.PHONY: test-pkg-stream-install
test-pkg-stream-install: $(TEST_PKG_STREAM_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_PKG_STREAM_BIN): $(TEST_PKG_STREAM_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_PKG_STREAM_SRCS)

TEST_P05_VFS_QUOTAS_BIN := $(BUILD)/tests/p05_vfs_quotas_tests
TEST_P05_VFS_QUOTAS_SRCS := \
	tests/kernel/test_p05_vfs_quotas.c \
	tests/stubs/stub_kmem.c \
	tests/stubs/stub_vmm.c \
	src/kernel/syscall_vfs_ext.c \
	userland/lib/capylibc/capy_rt.c \
	src/kernel/container.c \
	src/kernel/container_oom.c \
	src/kernel/process.c \
	src/kernel/task.c \
	src/kernel/scheduler.c \
	src/kernel/pipe.c \
	src/kernel/spinlock.c \
	src/memory/pmm.c \
	src/memory/pmm_refcount.c \
	src/memory/vmm_regions.c

.PHONY: test-p05-vfs-quotas
test-p05-vfs-quotas: $(TEST_P05_VFS_QUOTAS_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P05_VFS_QUOTAS_BIN): $(TEST_P05_VFS_QUOTAS_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/include -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P05_VFS_QUOTAS_SRCS)

TEST_BROWSER_FONT_P06_BIN := $(BUILD)/tests/browser_font_p06_tests
TEST_BROWSER_FONT_P06_SRCS := \
	tests/userland/test_browser_font_p06.c \
	userland/bin/capygfx/browser_font.c \
	userland/bin/capygfx/browser_font_ttf.c \
	src/gui/core/font8x8_data.c \
	$(CAPYBROWSER_DIR)/src/text/text_shape.c

.PHONY: test-browser-font-p06
test-browser-font-p06: $(TEST_BROWSER_FONT_P06_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_BROWSER_FONT_P06_BIN): $(TEST_BROWSER_FONT_P06_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capygfx -I$(CAPYBROWSER_DIR)/src/text -I$(CAPYBROWSER_DIR)/src/adapter \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie -fsanitize=address,undefined -o $@ $(TEST_BROWSER_FONT_P06_SRCS)

TEST_P10_BIN := $(BUILD)/tests/p10_threads_futex_tests
TEST_P10_SRCS := \
	tests/kernel/test_p10_threads_futex.c \
	tests/stubs/stub_kmem.c \
	tests/stubs/stub_vmm.c \
	src/kernel/futex.c \
	src/kernel/shm_ipc.c \
	src/kernel/syscall_vfs_ext.c \
	src/kernel/container.c \
	src/kernel/container_oom.c \
	src/kernel/process.c \
	src/kernel/task.c \
	src/kernel/scheduler.c \
	src/kernel/pipe.c \
	src/kernel/spinlock.c \
	src/memory/pmm.c \
	src/memory/pmm_refcount.c \
	src/memory/vmm_regions.c

.PHONY: test-p10-threads-futex
test-p10-threads-futex: $(TEST_P10_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P10_BIN): $(TEST_P10_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P10_SRCS)

TEST_P11_BIN := $(BUILD)/tests/p11_shm_ipc_tests
TEST_P11_SRCS := \
	tests/kernel/test_p11_shm_ipc.c \
	tests/stubs/stub_kmem.c \
	tests/stubs/stub_vmm.c \
	src/kernel/shm_ipc.c \
	src/kernel/shm_ipc_ctrl.c \
	src/kernel/futex.c \
	src/kernel/syscall_vfs_ext.c \
	src/kernel/container.c \
	src/kernel/container_oom.c \
	src/kernel/process.c \
	src/kernel/task.c \
	src/kernel/scheduler.c \
	src/kernel/pipe.c \
	src/kernel/spinlock.c \
	src/memory/pmm.c \
	src/memory/pmm_refcount.c \
	src/memory/vmm_regions.c

.PHONY: test-p11-shm-ipc
test-p11-shm-ipc: $(TEST_P11_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P11_BIN): $(TEST_P11_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P11_SRCS)

TEST_P12_BIN := $(BUILD)/tests/p12_poll_net_ipv6_tests
TEST_P12_SRCS := \
	tests/kernel/test_p12_poll_net_ipv6.c \
	tests/stubs/stub_kmem.c \
	tests/stubs/stub_vmm.c \
	src/kernel/syscall_poll.c \
	src/net/core/ipv6_addr.c \
	src/kernel/shm_ipc.c \
	src/kernel/shm_ipc_ctrl.c \
	src/kernel/futex.c \
	src/kernel/syscall_vfs_ext.c \
	src/kernel/container.c \
	src/kernel/container_oom.c \
	src/kernel/process.c \
	src/kernel/task.c \
	src/kernel/scheduler.c \
	src/kernel/pipe.c \
	src/kernel/spinlock.c \
	src/memory/pmm.c \
	src/memory/pmm_refcount.c \
	src/memory/vmm_regions.c

.PHONY: test-p12-poll-net-ipv6
test-p12-poll-net-ipv6: $(TEST_P12_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P12_BIN): $(TEST_P12_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P12_SRCS)

TEST_P13_BIN := $(BUILD)/tests/p13_resources_transport_tests
TEST_P13_SRCS := \
	tests/userland/test_p13_resources_transport.c \
	userland/bin/capybrowse/browser_resources.c \
	$(CAPYBROWSER_DIR)/src/html/dom.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse.c \
	$(CAPYBROWSER_DIR)/src/html/html_parse_stream.c \
	$(CAPYBROWSER_DIR)/src/text/html_tokenizer.c \
	$(CAPYBROWSER_DIR)/src/text/html_entities.c \
	$(CAPYBROWSER_DIR)/src/url/url_parse.c \
	$(CAPYBROWSER_DIR)/src/url/url_normalize.c \
	$(CAPYBROWSER_DIR)/src/url/origin.c

.PHONY: test-p13-resources-transport
test-p13-resources-transport: $(TEST_P13_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P13_BIN): $(TEST_P13_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capybrowse \
		-I$(CAPYBROWSER_DIR)/src/html -I$(CAPYBROWSER_DIR)/src/text \
		-I$(CAPYBROWSER_DIR)/src/url \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P13_SRCS)

TEST_P14_BIN := $(BUILD)/tests/p14_fetch_downloads_tests
TEST_P14_SRCS := \
	tests/userland/test_p14_fetch_downloads.c \
	userland/bin/capybrowse/browser_downloads.c \
	userland/bin/capybrowse/browser_navigation.c \
	src/net/services/http/http_privacy.c

.PHONY: test-p14-fetch-downloads
test-p14-fetch-downloads: $(TEST_P14_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P14_BIN): $(TEST_P14_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capybrowse -Iinclude \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P14_SRCS)

TEST_P16_BIN := $(BUILD)/tests/p16_storage_isolation_tests
TEST_P16_SRCS := \
	tests/userland/test_p16_storage_isolation.c \
	userland/bin/capygfx/browser_app_rt_storage.c \
	userland/bin/capybrowse/browser_indexeddb.c

.PHONY: test-p16-storage-isolation
test-p16-storage-isolation: $(TEST_P16_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P16_BIN): $(TEST_P16_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capygfx -Iuserland/bin/capybrowse \
		-Iinclude -I$(CAPYBROWSER_DIR)/src/html -I$(CAPYBROWSER_DIR)/src/page \
		-I$(CAPYBROWSER_DIR)/src/url -I$(CAPYBROWSER_DIR)/src/css \
		-I$(CAPYBROWSER_DIR)/src/layout -I$(CAPYBROWSER_DIR)/src/js \
		-I$(CAPYBROWSER_DIR)/src/displaylist \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P16_SRCS)

TEST_P18_BIN := $(BUILD)/tests/p18_surface_audio_stream_tests
TEST_P18_SRCS := \
	tests/kernel/test_p18_surface_audio_stream.c \
	src/audio/audio_stream_client.c

.PHONY: test-p18-surface-audio-stream
test-p18-surface-audio-stream: $(TEST_P18_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P18_BIN): $(TEST_P18_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iinclude \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P18_SRCS)

TEST_SOCKET_QUOTAS_BIN := $(BUILD)/tests/socket_quotas_tests
TEST_SOCKET_QUOTAS_SRCS := \
	tests/net/test_socket_quotas.c \
	src/net/services/socket.c

.PHONY: test-socket-quotas
test-socket-quotas: $(TEST_SOCKET_QUOTAS_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_SOCKET_QUOTAS_BIN): $(TEST_SOCKET_QUOTAS_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iinclude \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_SOCKET_QUOTAS_SRCS)

TEST_STACK_IPV6_BIN := $(BUILD)/tests/stack_ipv6_tests
TEST_STACK_IPV6_SRCS := \
	tests/net/test_stack_ipv6.c \
	src/net/protocols/stack_ipv6.c

.PHONY: test-stack-ipv6
test-stack-ipv6: $(TEST_STACK_IPV6_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_STACK_IPV6_BIN): $(TEST_STACK_IPV6_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iinclude \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_STACK_IPV6_SRCS)

TEST_P13_H2_BIN := $(BUILD)/tests/p13_http2_hpack_tests
TEST_P13_H2_SRCS := \
	tests/userland/test_p13_http2_hpack.c \
	userland/lib/capylibc-net/capy_net_http2.c \
	userland/lib/capylibc-net/capy_net_http2_huffman.c

.PHONY: test-p13-http2-hpack
test-p13-http2-hpack: $(TEST_P13_H2_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P13_H2_BIN): $(TEST_P13_H2_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/lib/capylibc-net \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P13_H2_SRCS)

TEST_P13_H2C_BIN := $(BUILD)/tests/p13_http2_client_tests
TEST_P13_H2C_SRCS := \
	tests/userland/test_p13_http2_client.c \
	userland/lib/capylibc-net/capy_net_http2_client.c \
	userland/lib/capylibc-net/capy_net_http2.c \
	userland/lib/capylibc-net/capy_net_http2_huffman.c

.PHONY: test-p13-http2-client
test-p13-http2-client: $(TEST_P13_H2C_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P13_H2C_BIN): $(TEST_P13_H2C_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/lib/capylibc-net \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P13_H2C_SRCS)

TEST_P14_OAUTH_BIN := $(BUILD)/tests/p14_oauth_pkce_tests
TEST_P14_OAUTH_SRCS := \
	tests/userland/test_p14_oauth_pkce.c \
	userland/bin/capybrowse/browser_oauth_pkce.c \
	third_party/bearssl/src/hash/sha2small.c \
	third_party/bearssl/src/codec/dec32be.c \
	third_party/bearssl/src/codec/enc32be.c

.PHONY: test-p14-oauth-pkce
test-p14-oauth-pkce: $(TEST_P14_OAUTH_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P14_OAUTH_BIN): $(TEST_P14_OAUTH_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capybrowse \
		-I$(BEARSSL_DIR)/inc -I$(BEARSSL_DIR)/src \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P14_OAUTH_SRCS)

TEST_P16_IFRAME_BIN := $(BUILD)/tests/p16_iframe_sandbox_tests
TEST_P16_IFRAME_SRCS := \
	tests/userland/test_p16_iframe_sandbox.c \
	userland/bin/capybrowse/browser_iframe_sandbox.c

.PHONY: test-p16-iframe-sandbox
test-p16-iframe-sandbox: $(TEST_P16_IFRAME_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P16_IFRAME_BIN): $(TEST_P16_IFRAME_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capybrowse \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P16_IFRAME_SRCS)

TEST_P16_IDB_BIN := $(BUILD)/tests/p16_indexeddb_tests
TEST_P16_IDB_SRCS := \
	tests/userland/test_p16_indexeddb.c \
	userland/bin/capybrowse/browser_indexeddb.c

.PHONY: test-p16-indexeddb
test-p16-indexeddb: $(TEST_P16_IDB_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P16_IDB_BIN): $(TEST_P16_IDB_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capybrowse \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P16_IDB_SRCS)

TEST_P17_IME_BIN := $(BUILD)/tests/p17_ime_clipboard_tests
TEST_P17_IME_SRCS := \
	tests/userland/test_p17_ime_clipboard.c \
	userland/bin/capygfx/browser_ime_clipboard.c

.PHONY: test-p17-ime-clipboard
test-p17-ime-clipboard: $(TEST_P17_IME_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P17_IME_BIN): $(TEST_P17_IME_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/bin/capygfx \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P17_IME_SRCS)

TEST_P16_IPC_BIN := $(BUILD)/tests/p16_ipc_origin_ctrl_tests
TEST_P16_IPC_SRCS := \
	tests/kernel/test_p16_ipc_origin_ctrl.c \
	src/kernel/shm_ipc_ctrl.c

.PHONY: test-p16-ipc-origin-ctrl
test-p16-ipc-origin-ctrl: $(TEST_P16_IPC_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P16_IPC_BIN): $(TEST_P16_IPC_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iinclude \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P16_IPC_SRCS)

TEST_P18_GPU_BIN := $(BUILD)/tests/p18_gpu_surface_slots_tests
TEST_P18_GPU_SRCS := \
	tests/kernel/test_p18_gpu_surface_slots.c \
	src/drivers/gpu/virtio_gpu.c \
	src/drivers/gpu/vmware_svga.c \
	src/audio/audio_stream_client.c \
	src/audio/audio_stream_syscall.c

.PHONY: test-p18-gpu-surface-slots
test-p18-gpu-surface-slots: $(TEST_P18_GPU_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P18_GPU_BIN): $(TEST_P18_GPU_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iinclude \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P18_GPU_SRCS)

TEST_P12B_BIN := $(BUILD)/tests/p12b_tcp32_ipv6_quotas_tests
TEST_P12B_SRCS := \
	tests/net/test_p12b_tcp32_ipv6_quotas.c \
	src/net/protocols/tcp.c \
	src/net/services/socket.c \
	src/net/protocols/stack_ipv6.c \
	src/net/core/ipv6_addr.c \
	src/net/core/stack_services.c \
	src/net/core/dhcp_options.c \
	src/net/services/dns.c

.PHONY: test-p12b-tcp32-ipv6-quotas
test-p12b-tcp32-ipv6-quotas: $(TEST_P12B_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P12B_BIN): $(TEST_P12B_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iinclude -Isrc \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P12B_SRCS)

TEST_P13_ALPN_BIN := $(BUILD)/tests/p13_alpn_h2_fallback_tests
TEST_P13_ALPN_SRCS := \
	tests/userland/test_p13_alpn_h2_fallback.c \
	userland/lib/capylibc-net/capy_net_http_client.c \
	userland/lib/capylibc-net/capy_net_http_transport.c \
	userland/lib/capylibc-net/capy_net_http_pool.c \
	userland/lib/capylibc-net/capy_net_http_chunked.c \
	userland/lib/capylibc-net/capy_net_http_request.c \
	userland/lib/capylibc-net/capy_net_http.c \
	userland/lib/capylibc-net/capy_net_http2.c \
	userland/lib/capylibc-net/capy_net_http2_client.c \
	userland/lib/capylibc-net/capy_net_http2_huffman.c \
	userland/lib/capylibc-net/capy_net_url.c \
	$(TINF_ALL_SRCS)

.PHONY: test-p13-alpn-h2-fallback
test-p13-alpn-h2-fallback: $(TEST_P13_ALPN_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P13_ALPN_BIN): $(TEST_P13_ALPN_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/lib/capylibc-net -Ithird_party/tinf \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P13_ALPN_SRCS)

TEST_P13_H2S_BIN := $(BUILD)/tests/p13_h2_rfc9113_stress_tests
TEST_P13_H2S_SRCS := \
	tests/userland/test_p13_h2_rfc9113_stress.c \
	userland/lib/capylibc-net/capy_net_http_client.c \
	userland/lib/capylibc-net/capy_net_http_transport.c \
	userland/lib/capylibc-net/capy_net_http_pool.c \
	userland/lib/capylibc-net/capy_net_http_chunked.c \
	userland/lib/capylibc-net/capy_net_http_request.c \
	userland/lib/capylibc-net/capy_net_http.c \
	userland/lib/capylibc-net/capy_net_http2.c \
	userland/lib/capylibc-net/capy_net_http2_client.c \
	userland/lib/capylibc-net/capy_net_http2_huffman.c \
	userland/lib/capylibc-net/capy_net_url.c \
	$(TINF_ALL_SRCS)

.PHONY: test-p13-h2-rfc9113-stress
test-p13-h2-rfc9113-stress: $(TEST_P13_H2S_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P13_H2S_BIN): $(TEST_P13_H2S_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/lib/capylibc-net -Ithird_party/tinf \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P13_H2S_SRCS)

TEST_P14_SCRATCH_BIN := $(BUILD)/tests/p14_fetch_scratch_oauth_cors_tests
TEST_P14_SCRATCH_SRCS := \
	tests/userland/test_p14_fetch_scratch_oauth_cors.c \
	userland/bin/capybrowse/browser_fetch.c \
	userland/bin/capybrowse/browser_fetch_cors.c \
	userland/bin/capybrowse/browser_downloads.c \
	userland/bin/capybrowse/browser_oauth_pkce.c \
	userland/lib/capylibc-net/capy_net_url.c \
	userland/lib/capylibc-net/capy_net_error.c \
	src/net/services/http/http_session.c \
	src/net/services/http/http_cache.c \
	src/net/services/http/http_cookies.c \
	src/net/services/http/http_fetch_policy.c \
	src/net/services/http/http_hsts.c \
	src/net/services/http/http_privacy.c \
	src/net/services/http/http_csp.c \
	third_party/bearssl/src/hash/sha2small.c \
	third_party/bearssl/src/codec/enc32be.c \
	third_party/bearssl/src/codec/dec32be.c

.PHONY: test-p14-fetch-scratch-oauth-cors
test-p14-fetch-scratch-oauth-cors: $(TEST_P14_SCRATCH_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P14_SCRATCH_BIN): $(TEST_P14_SCRATCH_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -pthread -DCAPYOS_HTTP_CLIENT_EX \
		-Iuserland/bin/capybrowse -I$(BEARSSL_DIR)/inc -I$(BEARSSL_DIR)/src \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P14_SCRATCH_SRCS)

TEST_P13_BROTLI_BIN := $(BUILD)/tests/p13_brotli_and_pool_tests
TEST_P13_BROTLI_SRCS := \
	tests/userland/test_p13_brotli_and_pool.c \
	userland/lib/capylibc-net/capy_brotli_tables.c \
	userland/lib/capylibc-net/capy_brotli_huff.c \
	userland/lib/capylibc-net/capy_brotli.c \
	third_party/brotli/rfc7932_dict.c \
	userland/lib/capylibc-net/capy_net_http_client.c \
	userland/lib/capylibc-net/capy_net_http_transport.c \
	userland/lib/capylibc-net/capy_net_http_pool.c \
	userland/lib/capylibc-net/capy_net_http_chunked.c \
	userland/lib/capylibc-net/capy_net_http_request.c \
	userland/lib/capylibc-net/capy_net_http.c \
	userland/lib/capylibc-net/capy_net_http2.c \
	userland/lib/capylibc-net/capy_net_http2_client.c \
	userland/lib/capylibc-net/capy_net_http2_huffman.c \
	userland/lib/capylibc-net/capy_net_url.c \
	userland/lib/capylibc-net/capy_net_error.c \
	$(TINF_ALL_SRCS)

.PHONY: test-p13-brotli-and-pool
test-p13-brotli-and-pool: $(TEST_P13_BROTLI_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P13_BROTLI_BIN): $(TEST_P13_BROTLI_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -Iuserland/lib/capylibc-net -Ithird_party/tinf -Ithird_party/brotli \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P13_BROTLI_SRCS) -lbrotlienc -lbrotlicommon

TEST_P13_TLS13_BIN := $(BUILD)/tests/p13_tls13_loopback_tests
TEST_P13_TLS13_SRCS := \
	tests/userland/test_p13_tls13_loopback.c \
	userland/lib/capylibc-tls/capy_tls13_kdf.c \
	userland/lib/capylibc-tls/capy_tls13_rec.c \
	userland/lib/capylibc-tls/capy_tls13_hs.c \
	$(BEARSSL_SRCS)

.PHONY: test-p13-tls13-loopback
test-p13-tls13-loopback: $(TEST_P13_TLS13_BIN)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 $<

$(TEST_P13_TLS13_BIN): $(TEST_P13_TLS13_SRCS) | $(BUILD)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -pthread -DBR_AES_X86NI=0 -DBR_SSE2=0 -DBR_LE_UNALIGNED=0 -DBR_BE_UNALIGNED=0 \
		-Iuserland/lib/capylibc-tls -I$(BEARSSL_DIR)/inc -I$(BEARSSL_DIR)/src \
		-O1 -g -fno-omit-frame-pointer -fno-pie -no-pie \
		-fsanitize=address,undefined -o $@ $(TEST_P13_TLS13_SRCS) -lssl -lcrypto
