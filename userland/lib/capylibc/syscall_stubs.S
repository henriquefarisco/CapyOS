# capylibc syscall stubs.
#
# Each `capy_*` symbol is a thin wrapper that:
#   1. Loads the syscall number into %rax (from the canonical
#      header kernel/syscall_numbers.h).
#   2. Re-shuffles the C calling convention (rdi, rsi, rdx, rcx, r8,
#      r9) into the SYSCALL ABI (rdi, rsi, rdx, r10, r8, r9). Only
#      arg index 3 needs to move (rcx -> r10) because SYSCALL itself
#      clobbers %rcx with the saved RIP.
#   3. Executes `syscall`, which traps into the kernel's
#      syscall_entry (src/arch/x86_64/syscall/syscall_entry.S).
#   4. Returns whatever the kernel placed in %rax.
#
# The stubs are __attribute__((naked))-style: no prologue/epilogue,
# no red zone use beyond what SYSCALL guarantees. None of these
# functions are called recursively or take callbacks, so the simple
# layout is safe.
#
# tests/test_capylibc_abi.c locks the syscall numbers used here
# against the kernel's source of truth.

#include "kernel/syscall_numbers.h"

.text

# void capy_exit(int status) __attribute__((noreturn));
# C ABI: %edi = status. We sign-extend through %rdi (kernel reads it
# as int64_t). SYS_EXIT is noreturn on the kernel side, but defend
# against future regressions with an infinite hlt loop.
.global capy_exit
capy_exit:
    movq $SYS_EXIT, %rax
    syscall
1:  hlt
    jmp 1b
.size capy_exit, .-capy_exit

# int capy_getpid(void);
.global capy_getpid
capy_getpid:
    movq $SYS_GETPID, %rax
    syscall
    ret
.size capy_getpid, .-capy_getpid

# int capy_getppid(void);
.global capy_getppid
capy_getppid:
    movq $SYS_GETPPID, %rax
    syscall
    ret
.size capy_getppid, .-capy_getppid

# long capy_write(int fd, const void *buf, size_t len);
# C ABI: %rdi=fd, %rsi=buf, %rdx=len -> identical to SYSCALL ABI for
# the first three args, no shuffle needed.
.global capy_write
capy_write:
    movq $SYS_WRITE, %rax
    syscall
    ret
.size capy_write, .-capy_write

# long capy_read(int fd, void *buf, size_t len);
.global capy_read
capy_read:
    movq $SYS_READ, %rax
    syscall
    ret
.size capy_read, .-capy_read

# void capy_yield(void);
.global capy_yield
capy_yield:
    movq $SYS_YIELD, %rax
    syscall
    ret
.size capy_yield, .-capy_yield

# void capy_sleep(unsigned long ticks);
.global capy_sleep
capy_sleep:
    movq $SYS_SLEEP, %rax
    syscall
    ret
.size capy_sleep, .-capy_sleep

# long capy_time(void);
.global capy_time
capy_time:
    movq $SYS_TIME, %rax
    syscall
    ret
.size capy_time, .-capy_time

# int capy_fork(void); (M5 phase A.4)
#
# Returns the child PID in the parent, 0 in the child.
#
# The kernel side (sys_fork) hands the child a synthetic IRET frame
# whose RIP equals the parent's saved RIP (the instruction RIGHT
# AFTER `syscall`) and whose RSP equals the parent's user RSP at
# syscall time. SYSCALL semantics clobber RCX and R11 (caller-saved),
# and SysV-AMD64 callee-saved regs (RBX, RBP, R12-R15) are not
# observable via the kernel-side `struct syscall_frame`. To preserve
# them across fork from BOTH branches' point of view, this stub
# spills them onto the user stack BEFORE issuing `syscall` and
# restores them AFTER. Both branches then pop the same saved values
# (the parent reads its own page; the child reads its CoW copy of
# the same page, which is byte-identical until the next write).
#
# Stack effect at the moment SYSCALL traps:
#
#     [ RSP +  0 ] saved r15
#     [ RSP +  8 ] saved r14
#     [ RSP + 16 ] saved r13
#     [ RSP + 24 ] saved r12
#     [ RSP + 32 ] saved rbp
#     [ RSP + 40 ] saved rbx
#     [ RSP + 48 ] return address (saved by `call capy_fork`)
#
# The kernel records this RSP into the child's IRET frame, so when
# the child first runs in ring 3 it lands at "post-syscall" with
# RSP pointing at saved r15 -- ready to pop just like the parent.
.global capy_fork
capy_fork:
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq $SYS_FORK, %rax
    syscall
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret
.size capy_fork, .-capy_fork

# int capy_exec(const char *path, const char **argv); (M5 phase B.5)
#
# Replaces the calling process's address space with the binary
# resolved from `path` against the in-kernel embedded-progs
# registry, then implicitly transfers control to the new image's
# `_start`. On success the kernel overrides the syscall return
# frame so this stub NEVER returns to its caller; the new image
# starts with a fresh user RSP and RAX=0.
#
# On failure (NULL path, lookup miss, ELF validation failure, AS
# allocation failure) the kernel leaves the syscall frame intact
# and returns -1 in RAX; this stub then unwinds normally and
# capy_exec returns -1 to its C caller.
#
# C ABI: %rdi = path, %rsi = argv -- both forwarded as-is to
# SYSCALL ABI slots arg0/arg1 (no shuffle). The kernel ignores
# argv this phase but the slot is reserved.
.global capy_exec
capy_exec:
    movq $SYS_EXEC, %rax
    syscall
    ret
.size capy_exec, .-capy_exec

# int capy_wait(unsigned int pid, int *status); (M5 phase C.3)
#
# Block the caller until the child process identified by `pid`
# becomes a zombie, then write its exit code through `status` and
# reap the slot. Returns the reaped pid on success, -1 on failure.
#
# C ABI: %rdi = pid (zero-extended), %rsi = status pointer.
# Both forward as-is to SYSCALL ABI arg0/arg1.
.global capy_wait
capy_wait:
    movq $SYS_WAIT, %rax
    syscall
    ret
.size capy_wait, .-capy_wait

# int capy_pipe(int fds[2]); (M5 phase D)
#
# Allocates a fresh kernel pipe and binds its read end to fds[0]
# and its write end to fds[1]. Returns 0 on success and -1 on
# failure (NULL fds, kernel pipe table full, FD table full).
#
# C ABI: %rdi = fds (int *) -- forwarded as-is to SYSCALL ABI arg0.
.global capy_pipe
capy_pipe:
    movq $SYS_PIPE, %rax
    syscall
    ret
.size capy_pipe, .-capy_pipe

# int capy_close(int fd); (F4 seção c parte 2/2, 2026-05-08)
#
# Releases the underlying kernel resource backing the FD slot
# (VFS file, pipe end, or socket -- dispatched by FD type) and
# clears the slot. Required by libcapy-net to roll back a
# half-open socket when capy_connect fails after capy_socket
# succeeded. Pre-F4-seção-c, no caller in userland needed to
# close a non-stdio FD, so the stub was never wired; landing
# the socket family forced the gap.
#
# Returns 0 on success, -1 on failure (out-of-range fd, slot
# already free, etc.).
.global capy_close
capy_close:
    movq $SYS_CLOSE, %rax
    syscall
    ret
.size capy_close, .-capy_close

# === F4 seção c (2026-05-08) — userland socket family ============
#
# All seven entries follow the standard 3-arg / 4-arg shape. Calls
# with at most 3 arguments need no register shuffle; the 4-arg
# entries (capy_send, capy_recv) move %rcx into %r10 to satisfy the
# SYSCALL ABI (the SYSCALL instruction itself clobbers %rcx).
#
# A handler returning -1 indicates either an invalid argument or a
# missing kernel-side backend (the table-of-ops in syscall_net.c
# is not populated until syscall_net_install_default_ops runs at
# boot). Userland never sees a partially-completed FD: sys_socket
# rolls back the kernel socket on FD-table OOM.

# int capy_socket(int domain, int type, int protocol);
.global capy_socket
capy_socket:
    movq $SYS_SOCKET, %rax
    syscall
    ret
.size capy_socket, .-capy_socket

# int capy_bind(int fd, const struct sockaddr_in *addr, unsigned int addrlen);
.global capy_bind
capy_bind:
    movq $SYS_BIND, %rax
    syscall
    ret
.size capy_bind, .-capy_bind

# int capy_listen(int fd, int backlog);
.global capy_listen
capy_listen:
    movq $SYS_LISTEN, %rax
    syscall
    ret
.size capy_listen, .-capy_listen

# int capy_accept(int fd, struct sockaddr_in *addr, unsigned int *addrlen);
.global capy_accept
capy_accept:
    movq $SYS_ACCEPT, %rax
    syscall
    ret
.size capy_accept, .-capy_accept

# int capy_connect(int fd, const struct sockaddr_in *addr, unsigned int addrlen);
.global capy_connect
capy_connect:
    movq $SYS_CONNECT, %rax
    syscall
    ret
.size capy_connect, .-capy_connect

# long capy_send(int fd, const void *buf, size_t len, int flags);
# C ABI puts arg index 3 in %rcx; SYSCALL needs it in %r10.
.global capy_send
capy_send:
    movq %rcx, %r10
    movq $SYS_SEND, %rax
    syscall
    ret
.size capy_send, .-capy_send

# long capy_recv(int fd, void *buf, size_t len, int flags);
.global capy_recv
capy_recv:
    movq %rcx, %r10
    movq $SYS_RECV, %rax
    syscall
    ret
.size capy_recv, .-capy_recv

# === F4 seção c parte 3/3 (2026-05-08) — DNS resolver ============
#
# int capy_dns_resolve(const char *name, uint32_t *out_ip, int flags);
#
# 3-argument SYSCALL: name in %rdi, out_ip in %rsi, flags in %rdx.
# Returns 0 on cache hit (and *out_ip is populated host-order),
# -1 on miss / NULL args / no installed resolver / non-zero flags.
# `flags` is reserved for future "blocking allowed?" hint; pass 0.
.global capy_dns_resolve
capy_dns_resolve:
    movq $SYS_DNS_RESOLVE, %rax
    syscall
    ret
.size capy_dns_resolve, .-capy_dns_resolve

# === Etapa 5 / Slice 5.1 — userland CSPRNG entropy =================
#
# long capy_getrandom(void *buf, size_t len, unsigned int flags);
#
# 3-argument SYSCALL: buf in %rdi, len in %rsi, flags in %rdx (no
# shuffle). Fills up to 256 bytes of kernel CSPRNG entropy into buf;
# returns the byte count (0..min(len,256)) or -1 on NULL buf with
# len>0 / non-zero flags. This is the entropy source libcapy-tls uses
# to seed BearSSL's DRBG in ring 3.
.global capy_getrandom
capy_getrandom:
    movq $SYS_GETRANDOM, %rax
    syscall
    ret
.size capy_getrandom, .-capy_getrandom

# long capy_clock_realtime(void);
#
# Wall-clock seconds since the Unix epoch, from the kernel RTC. Distinct
# from capy_time (APIC ticks since boot); libcapy-tls uses this to check
# X.509 certificate validity in ring 3. No arguments.
.global capy_clock_realtime
capy_clock_realtime:
    movq $SYS_CLOCK_REALTIME, %rax
    syscall
    ret
.size capy_clock_realtime, .-capy_clock_realtime

# long capy_get_session_lang(void);
#
# Active session UI language code (CAPY_SESSION_LANG_*: 0=pt-BR, 1=en, 2=es).
# No arguments. Lets a ring-3 app localize its user-facing diagnostics to the
# logged-in user's language; no session -> pt-BR (the selection default).
.global capy_get_session_lang
capy_get_session_lang:
    movq $SYS_GET_SESSION_LANG, %rax
    syscall
    ret
.size capy_get_session_lang, .-capy_get_session_lang

# === Etapa 7 / Slice 7.2 — ring-3 graphical surface ABI ============
#
# Six syscalls so a ring-3 app can own a compositor window and draw the
# decoupled display-list to pixels without ever touching a kernel surface
# pointer (Option A isolation). Numbers from kernel/syscall_numbers.h; ABI
# structs from kernel/syscall_gfx_abi.h. A handler returning -1 means an invalid
# argument, an unowned handle, or no installed backend (the compositor backend
# is wired by syscall_gfx_install_default_ops at GUI bring-up).

# int capy_window_create(const char *title, unsigned int w, unsigned int h);
# 3 args (title, w, h) -> rdi, rsi, rdx; no shuffle. Returns a handle > 0, or -1.
.global capy_window_create
capy_window_create:
    movq $SYS_WINDOW_CREATE, %rax
    syscall
    ret
.size capy_window_create, .-capy_window_create

# int capy_surface_fill(int handle, unsigned int x, unsigned int y,
#                       unsigned int w, unsigned int h, unsigned int argb);
# 6 args: C ABI puts arg index 3 (w) in %rcx; SYSCALL needs it in %r10.
# args 4,5 (h, argb) are already in %r8,%r9. Returns 0 | -1.
.global capy_surface_fill
capy_surface_fill:
    movq %rcx, %r10
    movq $SYS_SURFACE_FILL, %rax
    syscall
    ret
.size capy_surface_fill, .-capy_surface_fill

# int capy_surface_blit(int handle, const unsigned int *src, unsigned int sw,
#                       unsigned int sh, unsigned int dx, unsigned int dy);
# 6 args: arg index 3 (sh) moves %rcx -> %r10; dx,dy already in %r8,%r9.
# Returns 0 | -1. `src` is sw*sh ARGB32 pixels in the caller's address space.
.global capy_surface_blit
capy_surface_blit:
    movq %rcx, %r10
    movq $SYS_SURFACE_BLIT, %rax
    syscall
    ret
.size capy_surface_blit, .-capy_surface_blit

# int capy_window_poll_event(int handle, struct capy_gfx_event *out);
# 2 args; no shuffle. Returns 1 (event written), 0 (none), or -1.
.global capy_window_poll_event
capy_window_poll_event:
    movq $SYS_WINDOW_POLL_EVENT, %rax
    syscall
    ret
.size capy_window_poll_event, .-capy_window_poll_event

# int capy_window_present(int handle);
.global capy_window_present
capy_window_present:
    movq $SYS_WINDOW_PRESENT, %rax
    syscall
    ret
.size capy_window_present, .-capy_window_present

# int capy_window_destroy(int handle);
.global capy_window_destroy
capy_window_destroy:
    movq $SYS_WINDOW_DESTROY, %rax
    syscall
    ret
.size capy_window_destroy, .-capy_window_destroy

# void *capy_mmap(void *addr_hint, size_t len, unsigned int prot, unsigned int flags);
# 4 args -> move %rcx (flags) into %r10.
.global capy_mmap
capy_mmap:
    movq %rcx, %r10
    movq $SYS_MMAP, %rax
    syscall
    ret
.size capy_mmap, .-capy_mmap

# int capy_munmap(void *addr, size_t len);
.global capy_munmap
capy_munmap:
    movq $SYS_MUNMAP, %rax
    syscall
    ret
.size capy_munmap, .-capy_munmap

# long capy_brk(unsigned long addr);
.global capy_brk
capy_brk:
    movq $SYS_BRK, %rax
    syscall
    ret
.size capy_brk, .-capy_brk

# int capy_kill(unsigned int pid, int signal);
.global capy_kill
capy_kill:
    movq $SYS_KILL, %rax
    syscall
    ret
.size capy_kill, .-capy_kill

# int capy_stat(const char *path, struct capy_stat *out);
.global capy_stat
capy_stat:
    movq $SYS_STAT, %rax
    syscall
    ret
.size capy_stat, .-capy_stat

# int capy_open(const char *path, unsigned int flags);
.global capy_open
capy_open:
    movq $SYS_OPEN, %rax
    syscall
    ret
.size capy_open, .-capy_open

# int capy_mkdir(const char *path);
.global capy_mkdir
capy_mkdir:
    movq $SYS_MKDIR, %rax
    syscall
    ret
.size capy_mkdir, .-capy_mkdir

# int capy_rmdir(const char *path);
.global capy_rmdir
capy_rmdir:
    movq $SYS_RMDIR, %rax
    syscall
    ret
.size capy_rmdir, .-capy_rmdir

# int capy_unlink(const char *path);
.global capy_unlink
capy_unlink:
    movq $SYS_UNLINK, %rax
    syscall
    ret
.size capy_unlink, .-capy_unlink

# int capy_fstat(int fd, struct capy_stat *out);
.global capy_fstat
capy_fstat:
    movq $SYS_FSTAT, %rax
    syscall
    ret
.size capy_fstat, .-capy_fstat

# long capy_lseek(int fd, long offset, int whence);
.global capy_lseek
capy_lseek:
    movq $SYS_LSEEK, %rax
    syscall
    ret
.size capy_lseek, .-capy_lseek

# uint64_t capy_clock_monotonic_us(void);
.global capy_clock_monotonic_us
capy_clock_monotonic_us:
    movq $SYS_CLOCK_MONOTONIC_US, %rax
    syscall
    ret
.size capy_clock_monotonic_us, .-capy_clock_monotonic_us

# int capy_audio_tone(uint32_t freq_hz, uint32_t duration_ms,
#                     uint32_t gain_q15, uint32_t app_id);
# 4 args -> move %rcx (app_id) into %r10.
.global capy_audio_tone
capy_audio_tone:
    movq %rcx, %r10
    movq $SYS_AUDIO_TONE, %rax
    syscall
    ret
.size capy_audio_tone, .-capy_audio_tone

# int capy_audio_status(struct capy_audio_status_abi *out);
.global capy_audio_status
capy_audio_status:
    movq $SYS_AUDIO_STATUS, %rax
    syscall
    ret
.size capy_audio_status, .-capy_audio_status

# int capy_container_self(struct capy_container_info_abi *out);
.global capy_container_self
capy_container_self:
    movq $SYS_CONTAINER_SELF, %rax
    syscall
    ret
.size capy_container_self, .-capy_container_self

# int capy_audio_play_wav(const void *wav_data, size_t wav_len, uint32_t app_id);
.global capy_audio_play_wav
capy_audio_play_wav:
    movq $SYS_AUDIO_PCM_PLAY, %rax
    syscall
    ret
.size capy_audio_play_wav, .-capy_audio_play_wav

# int capy_query_caps(struct capy_caps_info_abi *out);
.global capy_query_caps
capy_query_caps:
    movq $SYS_QUERY_CAPS, %rax
    syscall
    ret
.size capy_query_caps, .-capy_query_caps

# int capy_mprotect(void *addr, size_t len, unsigned int prot);
.global capy_mprotect
capy_mprotect:
    movq $SYS_MPROTECT, %rax
    syscall
    ret
.size capy_mprotect, .-capy_mprotect

.global capy_dup
capy_dup:
    movq $SYS_DUP, %rax
    syscall
    ret
.size capy_dup, .-capy_dup

.global capy_dup2
capy_dup2:
    movq $SYS_DUP2, %rax
    syscall
    ret
.size capy_dup2, .-capy_dup2

.global capy_rename
capy_rename:
    movq $SYS_RENAME, %rax
    syscall
    ret
.size capy_rename, .-capy_rename

.global capy_getcwd
capy_getcwd:
    movq $SYS_GETCWD, %rax
    syscall
    ret
.size capy_getcwd, .-capy_getcwd

.global capy_chdir
capy_chdir:
    movq $SYS_CHDIR, %rax
    syscall
    ret
.size capy_chdir, .-capy_chdir

# int capy_ioctl(int fd, unsigned long req, void *arg);
.global capy_ioctl
capy_ioctl:
    movq $SYS_IOCTL, %rax
    syscall
    ret
.size capy_ioctl, .-capy_ioctl

# int64_t capy_audio_stream(const struct capy_audio_stream_req *req);
.global capy_audio_stream
capy_audio_stream:
    movq $SYS_AUDIO_STREAM, %rax
    syscall
    ret
.size capy_audio_stream, .-capy_audio_stream

# int64_t capy_futex(uint32_t *uaddr, uint32_t op, uint32_t val, uint64_t timeout_us);
.global capy_futex
capy_futex:
    movq %rcx, %r10
    movq $SYS_FUTEX, %rax
    syscall
    ret
.size capy_futex, .-capy_futex

# int64_t capy_thread_create(rip, rsp, arg, tls_base, flags, guard_va);
.global capy_thread_create
capy_thread_create:
    movq %rcx, %r10
    movq $SYS_THREAD_CREATE, %rax
    syscall
    ret
.size capy_thread_create, .-capy_thread_create

# void capy_thread_exit(int code) __attribute__((noreturn));
.global capy_thread_exit
capy_thread_exit:
    movq $SYS_THREAD_EXIT, %rax
    syscall
    ud2
.size capy_thread_exit, .-capy_thread_exit

# int64_t capy_thread_join(uint32_t tid, int *out_code);
.global capy_thread_join
capy_thread_join:
    movq $SYS_THREAD_JOIN, %rax
    syscall
    ret
.size capy_thread_join, .-capy_thread_join

# int64_t capy_set_tls(uint64_t base);
.global capy_set_tls
capy_set_tls:
    movq $SYS_SET_TLS, %rax
    syscall
    ret
.size capy_set_tls, .-capy_set_tls

# int64_t capy_shm_create(uint64_t size, uint32_t flags, struct capy_gen_handle *out);
.global capy_shm_create
capy_shm_create:
    movq $SYS_SHM_CREATE, %rax
    syscall
    ret
.size capy_shm_create, .-capy_shm_create

# int64_t capy_shm_map(uint32_t id, uint32_t gen, uint32_t perms, uint64_t *out_va);
.global capy_shm_map
capy_shm_map:
    movq %rcx, %r10
    movq $SYS_SHM_MAP, %rax
    syscall
    ret
.size capy_shm_map, .-capy_shm_map

# int64_t capy_shm_unmap(uint32_t id, uint32_t gen, uint64_t va);
.global capy_shm_unmap
capy_shm_unmap:
    movq $SYS_SHM_UNMAP, %rax
    syscall
    ret
.size capy_shm_unmap, .-capy_shm_unmap

# int64_t capy_ipc_send(uint32_t ch_id, uint32_t ch_gen, const struct capy_ipc_msg_hdr *msg);
.global capy_ipc_send
capy_ipc_send:
    movq $SYS_IPC_SEND, %rax
    syscall
    ret
.size capy_ipc_send, .-capy_ipc_send

# int64_t capy_ipc_recv(uint32_t ch_id, uint32_t ch_gen, struct capy_ipc_msg_hdr *out);
.global capy_ipc_recv
capy_ipc_recv:
    movq $SYS_IPC_RECV, %rax
    syscall
    ret
.size capy_ipc_recv, .-capy_ipc_recv

# int64_t capy_poll(struct capy_pollfd *fds, size_t nfds, int32_t timeout_ms);
.global capy_poll
capy_poll:
    movq $SYS_POLL, %rax
    syscall
    ret
.size capy_poll, .-capy_poll

# int64_t capy_shm_ctl(const struct capy_shm_ctl_req *req);
.global capy_shm_ctl
capy_shm_ctl:
    movq $SYS_SHM_CTL, %rax
    syscall
    ret
.size capy_shm_ctl, .-capy_shm_ctl

# int64_t capy_ipc_ctl(const struct capy_ipc_ctl_req *req);
.global capy_ipc_ctl
capy_ipc_ctl:
    movq $SYS_IPC_CTL, %rax
    syscall
    ret
.size capy_ipc_ctl, .-capy_ipc_ctl

# Mark stack as non-executable to satisfy modern binutils hardening.
.section .note.GNU-stack,"",@progbits
