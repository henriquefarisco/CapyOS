#include "internal/system_info_internal.h"

#include "fs/capyfs_v3.h"
#ifndef CAPYOS_PROFILE_CORE_ONLY
#include "gui/compositor.h"
#endif
#include "kernel/process_iter.h"
#include "kernel/task_iter.h"

static void perf_print_u64(uint64_t value) {
    char buf[24];
    char tmp[24];
    int pos = 0;
    int tp = 0;
    if (value == 0) {
        shell_print("0");
        return;
    }
    while (value > 0 && tp < (int)sizeof(tmp)) {
        tmp[tp++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (tp > 0 && pos < (int)sizeof(buf) - 1) {
        buf[pos++] = tmp[--tp];
    }
    buf[pos] = '\0';
    shell_print(buf);
}

static void perf_print_size_kib(size_t bytes) {
    perf_print_u64((uint64_t)(bytes / 1024u));
    shell_print(" KiB");
}

int cmd_perf_boot(struct shell_context *ctx, int argc, char **argv) {
    struct boot_metrics metrics;
    (void)ctx;
    if (shell_help_requested(argc, argv)) {
        shell_print("Usage: perf-boot\nShows boot timing metrics by stage.\n");
        return 0;
    }
    boot_metrics_get(&metrics);
    shell_print("Boot performance:\n");
    shell_print("  stages: ");
    shell_print_number(metrics.count);
    shell_newline();
    for (uint32_t i = 0; i < metrics.count; i++) {
        shell_print("  ");
        shell_print(metrics.stages[i].name[0] ? metrics.stages[i].name : "(unnamed)");
        shell_print(": ");
        perf_print_u64(metrics.stages[i].duration_us);
        shell_print(" us\n");
    }
    shell_print("  total_boot_to_login: ");
    perf_print_u64(metrics.total_boot_us);
    shell_print(" us\n");
    return 0;
}

int cmd_perf_net(struct shell_context *ctx, int argc, char **argv) {
    struct dns_cache_stats dns;
    (void)ctx;
    if (shell_help_requested(argc, argv)) {
        shell_print("Usage: perf-net\nShows network stack and DNS cache counters.\n");
        return 0;
    }
    shell_print("Network performance:\n");
#if defined(__x86_64__)
    {
        struct net_stack_status st;
        if (net_stack_status(&st) == 0) {
            shell_print("  driver: ");
            shell_print(net_driver_name(st.nic.kind));
            shell_print(" ready=");
            shell_print(st.ready ? "yes" : "no");
            shell_print(" dhcp_attempts=");
            shell_print_number(st.dhcp_attempts);
            shell_print(" dhcp_lease=");
            shell_print(st.dhcp_lease_acquired ? "yes" : "no");
            shell_newline();
            shell_print("  frames_rx=");
            perf_print_u64(st.stats.frames_rx);
            shell_print(" frames_tx=");
            perf_print_u64(st.stats.frames_tx);
            shell_print(" drop=");
            perf_print_u64(st.stats.frames_drop);
            shell_newline();
            shell_print("  arp_hits=");
            perf_print_u64(st.stats.arp_hits);
            shell_print(" arp_misses=");
            perf_print_u64(st.stats.arp_misses);
            shell_print(" tcp_rx=");
            perf_print_u64(st.stats.tcp_rx);
            shell_print(" tcp_tx=");
            perf_print_u64(st.stats.tcp_tx);
            shell_newline();
        } else {
            shell_print("  stack: unavailable\n");
        }
    }
#else
    shell_print("  stack: unavailable on this architecture\n");
#endif
    dns_cache_stats_get(&dns);
    shell_print("  dns_entries=");
    shell_print_number(dns.entries);
    shell_print(" dns_hits=");
    perf_print_u64(dns.hits);
    shell_print(" dns_misses=");
    perf_print_u64(dns.misses);
    shell_print(" dns_expired=");
    perf_print_u64(dns.expired);
    shell_newline();
    return 0;
}

int cmd_perf_fs(struct shell_context *ctx, int argc, char **argv) {
    struct buffer_cache_stats stats;
    struct super_block *root = vfs_root();
    struct capy_super_v3 sb3;
    (void)ctx;
    if (shell_help_requested(argc, argv)) {
        shell_print("Usage: perf-fs [--reset-latency]\nShows filesystem, CapyFS v3 and compositor latency counters.\n");
        return 0;
    }
#ifndef CAPYOS_PROFILE_CORE_ONLY
    if (argc > 1 && shell_string_equal(argv[1], "--reset-latency")) {
        compositor_latency_reset();
    }
#endif
    buffer_cache_stats_get(&stats);
    shell_print("Filesystem performance:\n");
    shell_print("  buffer_cache valid=");
    shell_print_number(stats.valid);
    shell_print("/");
    shell_print_number(stats.capacity);
    shell_print(" dirty=");
    shell_print_number(stats.dirty);
    shell_print(" pinned=");
    shell_print_number(stats.pinned);
    shell_newline();
    shell_print("  hits=");
    perf_print_u64(stats.hits);
    shell_print(" misses=");
    perf_print_u64(stats.misses);
    shell_print(" evictions=");
    perf_print_u64(stats.evictions);
    shell_print(" writebacks=");
    perf_print_u64(stats.writebacks);
    shell_newline();
    shell_print("  read_errors=");
    perf_print_u64(stats.read_errors);
    shell_print(" write_errors=");
    perf_print_u64(stats.write_errors);
    shell_newline();
    shell_print("  readaheads=");
    perf_print_u64(stats.readaheads);
    shell_print(" writeback_passes=");
    perf_print_u64(stats.writeback_passes);
    shell_newline();
    if (root && root->bdev && capyfs_v3_probe_super(root->bdev, &sb3) == 0) {
        shell_print("  capyfs_v3 txg=");
        perf_print_u64(sb3.txg);
        shell_print(" ag_count=");
        shell_print_number(sb3.ag_count);
        shell_print(" inodes=");
        perf_print_u64(sb3.inodes_used);
        shell_print("/");
        perf_print_u64(sb3.inode_capacity);
        shell_print(" blocks_used=");
        perf_print_u64(sb3.blocks_used);
        shell_print("/");
        perf_print_u64(sb3.block_count);
        shell_newline();
    }
#ifndef CAPYOS_PROFILE_CORE_ONLY
    {
        struct compositor_stats cs;
        compositor_stats_get(&cs);
        shell_print("  compositor frames=");
        perf_print_u64(cs.frames_rendered);
        shell_print(" last_frame_delta_us=");
        perf_print_u64(cs.last_frame_delta_us);
        shell_print(" max_frame_delta_us=");
        perf_print_u64(cs.max_frame_delta_us);
        shell_print(" stalls_over_50ms=");
        perf_print_u64(cs.frame_stalls_over_50ms);
        shell_newline();
    }
#endif
    return 0;
}

int cmd_perf_mem(struct shell_context *ctx, int argc, char **argv) {
    (void)ctx;
    if (shell_help_requested(argc, argv)) {
        shell_print("Usage: perf-mem\nShows kernel heap usage counters.\n");
        return 0;
    }
    shell_print("Memory performance:\n");
    shell_print("  heap_used=");
    perf_print_size_kib(kheap_used());
    shell_print(" (");
    perf_print_u64((uint64_t)kheap_used());
    shell_print(" bytes)\n");
    shell_print("  heap_size=");
    perf_print_size_kib(kheap_size());
    shell_print(" (");
    perf_print_u64((uint64_t)kheap_size());
    shell_print(" bytes)\n");
    return 0;
}

int cmd_perf_task(struct shell_context *ctx, int argc, char **argv) {
    struct task_iter tit;
    struct task_stats tstats;
    struct process_iter pit;
    struct process_stats pstats;
    int ok;
    uint32_t task_total = 0u;
    uint32_t proc_total = 0u;

    (void)ctx;
    if (shell_help_requested(argc, argv)) {
        shell_print(
            "Usage: perf-task\n"
            "Lists active kernel tasks and processes with state, priority,\n"
            "CPU time and memory hints. CPU time and RSS show 0 until\n"
            "M4 phase 7 wires per-task accounting; treat them as placeholders.\n");
        return 0;
    }

    shell_print("Task performance:\n");
    shell_print("  Tasks:\n");
    shell_print("    PID  PPID STATE     PRI     CPU_NS  NAME\n");
    for (ok = task_iter_first(&tit, &tstats); ok;
         ok = task_iter_next(&tit, &tstats)) {
        shell_print("    ");
        shell_print_number(tstats.pid);
        shell_print(" ");
        shell_print_number(tstats.ppid);
        shell_print(" ");
        shell_print(task_state_label(tstats.state));
        shell_print(" ");
        shell_print(task_priority_label(tstats.priority));
        shell_print(" ");
        perf_print_u64(tstats.cpu_time_ns);
        shell_print(" ");
        shell_print(tstats.name[0] ? tstats.name : "(unnamed)");
        shell_newline();
        task_total++;
    }
    if (task_total == 0u) {
        shell_print("    (no active tasks)\n");
    }
    shell_print("  task_total=");
    shell_print_number(task_total);
    shell_newline();

    shell_print("  Processes:\n");
    shell_print("    PID  PPID STATE    UID  RSS_PG  NAME\n");
    for (ok = process_iter_first(&pit, &pstats); ok;
         ok = process_iter_next(&pit, &pstats)) {
        shell_print("    ");
        shell_print_number(pstats.pid);
        shell_print(" ");
        shell_print_number(pstats.ppid);
        shell_print(" ");
        shell_print(process_state_label(pstats.state));
        shell_print(" ");
        shell_print_number(pstats.uid);
        shell_print(" ");
        perf_print_u64(pstats.rss_pages);
        shell_print(" ");
        shell_print(pstats.name[0] ? pstats.name : "(unnamed)");
        shell_newline();
        proc_total++;
    }
    if (proc_total == 0u) {
        shell_print("    (no active processes)\n");
    }
    shell_print("  process_total=");
    shell_print_number(proc_total);
    shell_newline();
    return 0;
}
