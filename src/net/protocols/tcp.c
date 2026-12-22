#include "net/tcp.h"
#include "net/stack.h"
#include "security/csprng.h"
#include "memory/kmem.h"
#include "kernel/spinlock.h"
#include <stddef.h>

static struct tcp_connection tcp_conns[TCP_MAX_CONNECTIONS];
static struct tcp_stats tcp_global_stats;
static struct spinlock tcp_lock = SPINLOCK_INIT;

struct tcp_tx_plan {
  uint32_t local_ip;
  uint32_t remote_ip;
  uint16_t local_port;
  uint16_t remote_port;
  uint32_t seq_num;
  uint32_t ack_num;
  uint16_t window;
  uint16_t mss;
  uint8_t flags;
  uint8_t send_wscale;
  uint8_t wscale_val;
  uint8_t valid;
};

static inline void tcp_memset(void *dst, int val, size_t len) {
  if (dst && len) __builtin_memset(dst, val, len);
}

static inline void tcp_memcpy(void *dst, const void *src, size_t len) {
  if (dst && src && len) __builtin_memcpy(dst, src, len);
}

static inline uint16_t tcp_htons(uint16_t v) {
  return (uint16_t)((v >> 8) | (v << 8));
}

static inline uint32_t tcp_htonl(uint32_t v) {
  return ((v >> 24) & 0xFFu) | ((v >> 8) & 0xFF00u) |
         ((v << 8) & 0xFF0000u) | ((v << 24) & 0xFF000000u);
}

static inline uint32_t tcp_ntohl(uint32_t v) { return tcp_htonl(v); }
static inline uint16_t tcp_ntohs(uint16_t v) { return tcp_htons(v); }

static uint32_t tcp_gen_isn(void) {
  uint8_t buf[4];
  csprng_fill(buf, 4);
  return ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
         ((uint32_t)buf[2] << 8) | buf[3];
}

static uint16_t tcp_checksum(uint32_t src_ip, uint32_t dst_ip,
                             const uint8_t *tcp_data, size_t tcp_len) {
  uint64_t sum = 0;
  const uint8_t *p = tcp_data;
  size_t rem = tcp_len;
  while (rem >= 8u) {
    uint64_t w = 0;
    __builtin_memcpy(&w, p, 8u);
    sum += w;
    if (sum < w) sum++;
    p += 8u;
    rem -= 8u;
  }
  while (rem >= 4u) {
    uint32_t w = 0;
    __builtin_memcpy(&w, p, 4u);
    sum += w;
    if (sum < w) sum++;
    p += 4u;
    rem -= 4u;
  }
  while (rem >= 2u) {
    uint16_t w = 0;
    __builtin_memcpy(&w, p, 2u);
    sum += w;
    if (sum < w) sum++;
    p += 2u;
    rem -= 2u;
  }
  if (rem) {
    uint16_t tail = (uint16_t)p[0];
    sum += tail;
    if (sum < tail) sum++;
  }
  while (sum >> 16) {
    sum = (sum & 0xFFFFu) + (sum >> 16);
  }
  uint32_t total = (uint32_t)tcp_ntohs((uint16_t)sum);
  total += (src_ip >> 16) & 0xFFFFu;
  total += src_ip & 0xFFFFu;
  total += (dst_ip >> 16) & 0xFFFFu;
  total += dst_ip & 0xFFFFu;
  total += 6u;
  total += (uint32_t)(tcp_len & 0xFFFFu);
  while (total >> 16) {
    total = (total & 0xFFFFu) + (total >> 16);
  }
  return (uint16_t)~total;
}

static uint32_t tcp_free_space(const struct tcp_connection *c) {
  if (!c || !c->recv_buf || c->recv_cap <= c->recv_len) {
    return 0u;
  }
  return c->recv_cap - c->recv_len;
}

static uint16_t tcp_advertised_window_raw(const struct tcp_connection *c,
                                          int is_syn) {
  uint32_t free_bytes = tcp_free_space(c);
  if (!is_syn && c && c->wscale_enabled) {
    uint32_t scaled = free_bytes >> c->rcv_wscale;
    return scaled > 65535u ? 65535u : (uint16_t)scaled;
  }
  return free_bytes > 65535u ? 65535u : (uint16_t)free_bytes;
}

uint8_t tcp_compute_wscale_for_buf(uint32_t recv_cap) {
  if (recv_cap <= 65535u) {
    return 0u;
  }
  for (uint8_t shift = 1u; shift <= 14u; ++shift) {
    if ((65535u << shift) >= recv_cap) {
      return shift;
    }
  }
  return 14u;
}

size_t tcp_effective_send_chunk(uint32_t snd_wnd, uint32_t inflight,
                                uint16_t mss, size_t remaining) {
  size_t eff_mss = mss ? (size_t)mss : (size_t)TCP_MSS_DEFAULT;
  if (remaining == 0u) {
    return 0u;
  }
  if (snd_wnd == 0u) {
    return inflight == 0u ? (remaining < eff_mss ? remaining : eff_mss) : 0u;
  }
  uint32_t avail = snd_wnd > inflight ? (snd_wnd - inflight) : 0u;
  if (avail == 0u) {
    return 0u;
  }
  size_t chunk = remaining < eff_mss ? remaining : eff_mss;
  return chunk < (size_t)avail ? chunk : (size_t)avail;
}

static void tcp_prepare_tx_locked(struct tcp_connection *c, uint8_t flags,
                                  size_t len, uint32_t seq_override,
                                  int use_seq_override, int bump_snd_nxt,
                                  struct tcp_tx_plan *plan) {
  int is_syn = (flags & TCP_FLAG_SYN) != 0;
  tcp_memset(plan, 0, sizeof(*plan));
  if (!c || len > TCP_MSS_DEFAULT) {
    return;
  }
  plan->local_ip = c->local_ip;
  plan->remote_ip = c->remote_ip;
  plan->local_port = c->local_port;
  plan->remote_port = c->remote_port;
  plan->seq_num = use_seq_override ? seq_override : c->snd_nxt;
  plan->ack_num = (flags & TCP_FLAG_ACK) ? c->rcv_nxt : 0u;
  plan->window = tcp_advertised_window_raw(c, is_syn);
  plan->mss = c->mss ? c->mss : TCP_MSS_DEFAULT;
  plan->flags = flags;
  if (is_syn && c->recv_cap > 65535u &&
      (((flags & TCP_FLAG_ACK) == 0u) || c->wscale_enabled)) {
    plan->send_wscale = 1u;
    plan->wscale_val = tcp_compute_wscale_for_buf(c->recv_cap);
  }
  plan->valid = 1u;
  c->last_ack_wnd = tcp_free_space(c);
  c->pending_ack_segs = 0u;
  if (bump_snd_nxt) {
    if (flags & TCP_FLAG_SYN) c->snd_nxt++;
    else if (flags & TCP_FLAG_FIN) c->snd_nxt++;
    else c->snd_nxt += (uint32_t)len;
  }
}

static int tcp_send_raw_segment(const struct tcp_tx_plan *plan,
                                const void *data, size_t len) {
  uint8_t pkt[28 + TCP_MSS_DEFAULT];
  size_t hdr_len = 20u;
  if (!plan || !plan->valid || len > TCP_MSS_DEFAULT) {
    return -1;
  }
  if (plan->flags & TCP_FLAG_SYN) {
    hdr_len = plan->send_wscale ? 28u : 24u;
  }
  struct tcp_header *hdr = (struct tcp_header *)pkt;
  hdr->src_port = tcp_htons(plan->local_port);
  hdr->dst_port = tcp_htons(plan->remote_port);
  hdr->seq_num = tcp_htonl(plan->seq_num);
  hdr->ack_num = tcp_htonl(plan->ack_num);
  hdr->data_offset = (uint8_t)((hdr_len / 4u) << 4);
  hdr->flags = plan->flags;
  hdr->window = tcp_htons(plan->window);
  hdr->checksum = 0u;
  hdr->urgent = 0u;

  if (plan->flags & TCP_FLAG_SYN) {
    pkt[20] = 2u;
    pkt[21] = 4u;
    pkt[22] = (uint8_t)(plan->mss >> 8);
    pkt[23] = (uint8_t)plan->mss;
    if (plan->send_wscale) {
      pkt[24] = 1u; /* NOP */
      pkt[25] = 3u; /* WSCALE */
      pkt[26] = 3u; /* Length */
      pkt[27] = plan->wscale_val;
    }
  }
  if (data && len > 0u) {
    tcp_memcpy(pkt + hdr_len, data, len);
  }
  size_t total = hdr_len + len;
  hdr->checksum = tcp_htons(
      tcp_checksum(plan->local_ip, plan->remote_ip, pkt, total));
  int r = net_stack_send_ipv4(NET_L4_PROTO_TCP, plan->remote_ip, pkt, total);
  if (r == 0) {
    __sync_fetch_and_add(&tcp_global_stats.segments_sent, 1u);
  }
  return r;
}

static void tcp_parse_syn_options(struct tcp_connection *c,
                                  const uint8_t *segment, size_t data_off,
                                  int can_scale_local) {
  size_t i = 20u;
  int peer_wscale = -1;
  while (i < data_off) {
    uint8_t kind = segment[i];
    if (kind == 0u) {
      break;
    }
    if (kind == 1u) {
      ++i;
      continue;
    }
    if (i + 1u >= data_off) {
      break;
    }
    uint8_t opt_len = segment[i + 1u];
    if (opt_len < 2u || i + opt_len > data_off) {
      break;
    }
    if (kind == 2u && opt_len == 4u) {
      uint16_t peer_mss =
          (uint16_t)(((uint16_t)segment[i + 2u] << 8) | segment[i + 3u]);
      if (peer_mss < 536u) peer_mss = 536u;
      if (peer_mss < c->mss) c->mss = peer_mss;
    } else if (kind == 3u && opt_len == 3u) {
      uint8_t shift = segment[i + 2u];
      if (shift > 14u) shift = 14u;
      peer_wscale = (int)shift;
    }
    i += opt_len;
  }
  if (peer_wscale >= 0) {
    c->snd_wscale = (uint8_t)peer_wscale;
    c->wscale_enabled = 1u;
    c->rcv_wscale =
        can_scale_local ? tcp_compute_wscale_for_buf(c->recv_cap) : 0u;
  } else {
    c->snd_wscale = 0u;
    c->rcv_wscale = 0u;
    c->wscale_enabled = 0u;
  }
}

static void tcp_ring_write_at(struct tcp_connection *c, uint32_t rel_off,
                              const uint8_t *data, size_t len) {
  if (!c || !c->recv_buf || len == 0u) return;
  uint32_t pos = (c->recv_head + c->recv_len + rel_off) & c->recv_mask;
  uint32_t first = c->recv_cap - pos;
  if (first > len) first = (uint32_t)len;
  tcp_memcpy(c->recv_buf + pos, data, first);
  if ((size_t)first < len) {
    tcp_memcpy(c->recv_buf, data + first, len - (size_t)first);
  }
}

static void tcp_ooo_insert(struct tcp_connection *c, uint32_t seq,
                           uint32_t len) {
  if (!c || len == 0u) return;
  uint32_t start = seq - c->rcv_nxt;
  uint32_t stop = start + len;
  uint32_t out_n = 0u;
  for (uint32_t i = 0u; i < c->ooo_count; ++i) {
    uint32_t s_start = c->ooo[i].seq - c->rcv_nxt;
    uint32_t s_stop = s_start + c->ooo[i].len;
    if (start <= s_stop && s_start <= stop) {
      if (s_start < start) start = s_start;
      if (s_stop > stop) stop = s_stop;
      continue;
    }
    c->ooo[out_n++] = c->ooo[i];
  }
  c->ooo_count = (uint8_t)out_n;
  if (c->ooo_count == TCP_OOO_MAX_SPANS) {
    uint32_t tail_start = c->ooo[TCP_OOO_MAX_SPANS - 1u].seq - c->rcv_nxt;
    if (start >= tail_start) {
      return;
    }
    c->ooo_count = TCP_OOO_MAX_SPANS - 1u;
  }
  uint32_t ins = c->ooo_count;
  while (ins > 0u) {
    uint32_t prev_start = c->ooo[ins - 1u].seq - c->rcv_nxt;
    if (prev_start <= start) break;
    c->ooo[ins] = c->ooo[ins - 1u];
    --ins;
  }
  c->ooo[ins].seq = c->rcv_nxt + start;
  c->ooo[ins].len = stop - start;
  c->ooo_count++;
}

static void tcp_ooo_drain(struct tcp_connection *c) {
  while (c->ooo_count > 0u) {
    int32_t rel_start = (int32_t)(c->ooo[0].seq - c->rcv_nxt);
    if (rel_start > 0) break;
    int32_t rel_end =
        (int32_t)((c->ooo[0].seq + c->ooo[0].len) - c->rcv_nxt);
    if (rel_end > 0) {
      uint32_t adv = (uint32_t)rel_end;
      uint32_t free_b = tcp_free_space(c);
      if (adv > free_b) adv = free_b;
      c->recv_len += adv;
      c->rcv_nxt += adv;
    }
    for (uint32_t i = 1u; i < c->ooo_count; ++i) {
      c->ooo[i - 1u] = c->ooo[i];
    }
    c->ooo_count--;
  }
}

static void tcp_alloc_buffers(struct tcp_connection *c) {
  c->send_buf = (uint8_t *)kmalloc(TCP_SEND_BUF_SIZE);
  c->send_cap = c->send_buf ? TCP_SEND_BUF_SIZE : 0u;
  c->recv_buf = (uint8_t *)kmalloc(TCP_RECV_BUF_DEFAULT);
  if (c->recv_buf) {
    c->recv_cap = TCP_RECV_BUF_DEFAULT;
  } else {
    c->recv_buf = (uint8_t *)kmalloc(65536u);
    c->recv_cap = c->recv_buf ? 65536u : 0u;
  }
  c->recv_mask = c->recv_cap ? (c->recv_cap - 1u) : 0u;
  c->rcv_wnd = tcp_advertised_window_raw(c, 1);
  c->last_ack_wnd = c->recv_cap;
}

void tcp_init(void) {
  spinlock_init(&tcp_lock);
  tcp_memset(tcp_conns, 0, sizeof(tcp_conns));
  tcp_memset(&tcp_global_stats, 0, sizeof(tcp_global_stats));
}

int tcp_open(uint32_t local_ip, uint16_t local_port,
             uint32_t remote_ip, uint16_t remote_port, int socket_fd) {
  struct tcp_tx_plan plan;
  uint64_t lock_flags = 0;
  uint8_t *send_buf = (uint8_t *)kmalloc(TCP_SEND_BUF_SIZE);
  uint8_t *recv_buf = (uint8_t *)kmalloc(TCP_RECV_BUF_DEFAULT);
  uint32_t recv_cap = recv_buf ? TCP_RECV_BUF_DEFAULT : 0u;
  if (!recv_buf) {
    recv_buf = (uint8_t *)kmalloc(65536u);
    recv_cap = recv_buf ? 65536u : 0u;
  }
  uint32_t isn = tcp_gen_isn();
  int slot = -1;

  spin_lock_irqsave(&tcp_lock, &lock_flags);
  for (int i = 0; i < TCP_MAX_CONNECTIONS; i++) {
    if (!tcp_conns[i].active) {
      struct tcp_connection *c = &tcp_conns[i];
      tcp_memset(c, 0, sizeof(*c));
      c->active = 1;
      c->local_ip = local_ip;
      c->local_port = local_port;
      c->remote_ip = remote_ip;
      c->remote_port = remote_port;
      c->socket_fd = socket_fd;
      c->parent_conn_id = -1;
      c->accepted = 1u;
      c->state = TCP_STATE_SYN_SENT;
      c->iss = isn;
      c->snd_una = isn;
      c->snd_nxt = isn;
      c->snd_wnd = TCP_WINDOW_SIZE;
      c->mss = TCP_MSS_DEFAULT;
      c->rto_ms = TCP_RTO_INIT_MS;
      c->send_buf = send_buf;
      c->send_cap = send_buf ? TCP_SEND_BUF_SIZE : 0u;
      c->recv_buf = recv_buf;
      c->recv_cap = recv_cap;
      c->recv_mask = recv_cap ? (recv_cap - 1u) : 0u;
      c->rcv_wnd = tcp_advertised_window_raw(c, 1);
      c->last_ack_wnd = recv_cap;
      tcp_prepare_tx_locked(c, TCP_FLAG_SYN, 0u, 0u, 0, 1, &plan);
      slot = i;
      break;
    }
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  if (slot < 0) {
    if (send_buf) kfree(send_buf);
    if (recv_buf) kfree(recv_buf);
    return -1;
  }
  (void)tcp_send_raw_segment(&plan, NULL, 0u);
  return slot;
}

int tcp_listen(uint32_t local_ip, uint16_t local_port, int socket_fd) {
  uint64_t lock_flags = 0;
  int slot = -1;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  for (int i = 0; i < TCP_MAX_CONNECTIONS; i++) {
    if (!tcp_conns[i].active) {
      struct tcp_connection *c = &tcp_conns[i];
      tcp_memset(c, 0, sizeof(*c));
      c->active = 1;
      c->local_ip = local_ip;
      c->local_port = local_port;
      c->socket_fd = socket_fd;
      c->parent_conn_id = -1;
      c->accepted = 1u;
      c->state = TCP_STATE_LISTEN;
      c->mss = TCP_MSS_DEFAULT;
      slot = i;
      break;
    }
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  return slot;
}

int tcp_accept_ready(int listener_id) {
  uint64_t lock_flags = 0;
  int ready = 0;
  if (listener_id < 0 || listener_id >= TCP_MAX_CONNECTIONS) return 0;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  for (int i = 0; i < TCP_MAX_CONNECTIONS; i++) {
    if (tcp_conns[i].active && tcp_conns[i].state == TCP_STATE_ESTABLISHED &&
        tcp_conns[i].parent_conn_id == listener_id && !tcp_conns[i].accepted) {
      ready = 1;
      break;
    }
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  return ready;
}

int tcp_accept(int listener_id, uint32_t *remote_ip, uint16_t *remote_port) {
  uint64_t lock_flags = 0;
  int slot = -1;
  if (listener_id < 0 || listener_id >= TCP_MAX_CONNECTIONS) return -1;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  for (int i = 0; i < TCP_MAX_CONNECTIONS; i++) {
    if (tcp_conns[i].active && tcp_conns[i].state == TCP_STATE_ESTABLISHED &&
        tcp_conns[i].parent_conn_id == listener_id && !tcp_conns[i].accepted) {
      tcp_conns[i].accepted = 1u;
      if (remote_ip) *remote_ip = tcp_conns[i].remote_ip;
      if (remote_port) *remote_port = tcp_conns[i].remote_port;
      slot = i;
      break;
    }
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  return slot;
}

int tcp_send(int conn_id, const void *data, size_t len) {
  if (conn_id < 0 || conn_id >= TCP_MAX_CONNECTIONS) return -1;
  struct tcp_connection *c = &tcp_conns[conn_id];
  size_t sent = 0;
  uint32_t wnd_wait = 0u;
  while (sent < len) {
    struct tcp_tx_plan plan;
    uint64_t lock_flags = 0;
    spin_lock_irqsave(&tcp_lock, &lock_flags);
    if (!c->active || c->state != TCP_STATE_ESTABLISHED || !c->send_buf) {
      spin_unlock_irqrestore(&tcp_lock, lock_flags);
      return sent > 0u ? (int)sent : -1;
    }
    uint16_t mss = c->mss ? c->mss : TCP_MSS_DEFAULT;
    uint32_t inflight = c->snd_nxt - c->snd_una;
    size_t chunk =
        tcp_effective_send_chunk(c->snd_wnd, inflight, mss, len - sent);
    if (chunk == 0u) {
      spin_unlock_irqrestore(&tcp_lock, lock_flags);
#ifndef UNIT_TEST
      if (++wnd_wait > 500u) {
        return sent > 0u ? (int)sent : -1;
      }
      (void)net_stack_poll();
      __asm__ volatile("pause");
      continue;
#else
      (void)wnd_wait;
      return sent > 0u ? (int)sent : -1;
#endif
    }
    wnd_wait = 0u;
    tcp_prepare_tx_locked(c, TCP_FLAG_ACK | TCP_FLAG_PSH, chunk, 0u, 0, 1, &plan);
    spin_unlock_irqrestore(&tcp_lock, lock_flags);
    if (tcp_send_raw_segment(&plan, (const uint8_t *)data + sent, chunk) != 0) {
      spin_lock_irqsave(&tcp_lock, &lock_flags);
      if (c->active && c->snd_nxt == plan.seq_num + (uint32_t)chunk) {
        c->snd_nxt = plan.seq_num;
      }
      spin_unlock_irqrestore(&tcp_lock, lock_flags);
      return sent > 0u ? (int)sent : -1;
    }
    sent += chunk;
  }
  return (int)sent;
}

int tcp_recv(int conn_id, void *buf, size_t len) {
  if (conn_id < 0 || conn_id >= TCP_MAX_CONNECTIONS || !buf) return -1;
  struct tcp_connection *c = &tcp_conns[conn_id];
  struct tcp_tx_plan ack_plan;
  uint64_t lock_flags = 0;
  uint32_t avail;
  ack_plan.valid = 0u;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  if (!c->active) {
    spin_unlock_irqrestore(&tcp_lock, lock_flags);
    return -1;
  }
  if (c->recv_len == 0u || !c->recv_buf) {
    int eof = (c->state == TCP_STATE_CLOSE_WAIT || c->state == TCP_STATE_CLOSED);
    spin_unlock_irqrestore(&tcp_lock, lock_flags);
    return eof ? 0 : -1;
  }
  uint32_t free_before = tcp_free_space(c);
  avail = c->recv_len;
  if (avail > len) avail = (uint32_t)len;
  uint32_t first = c->recv_cap - c->recv_head;
  if (first > avail) first = avail;
  tcp_memcpy(buf, c->recv_buf + c->recv_head, first);
  if (avail > first) {
    tcp_memcpy((uint8_t *)buf + first, c->recv_buf, avail - first);
  }
  c->recv_head = (c->recv_head + avail) & c->recv_mask;
  c->recv_len -= avail;
  uint32_t free_after = tcp_free_space(c);
  uint16_t mss = c->mss ? c->mss : TCP_MSS_DEFAULT;
  if (c->state == TCP_STATE_ESTABLISHED &&
      ((free_before < 2u * mss && free_after >= 2u * mss) ||
       (free_after >= c->last_ack_wnd + (c->recv_cap >> 2)))) {
    tcp_prepare_tx_locked(c, TCP_FLAG_ACK, 0u, 0u, 0, 0, &ack_plan);
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  if (ack_plan.valid) {
    (void)tcp_send_raw_segment(&ack_plan, NULL, 0u);
  }
  return (int)avail;
}

int tcp_close(int conn_id) {
  if (conn_id < 0 || conn_id >= TCP_MAX_CONNECTIONS) return -1;
  struct tcp_connection *c = &tcp_conns[conn_id];
  struct tcp_tx_plan fin_plan;
  uint64_t lock_flags = 0;
  uint8_t *old_send = NULL;
  uint8_t *old_recv = NULL;
  fin_plan.valid = 0u;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  if (!c->active) {
    spin_unlock_irqrestore(&tcp_lock, lock_flags);
    return -1;
  }
  if (c->state == TCP_STATE_ESTABLISHED) {
    tcp_prepare_tx_locked(c, TCP_FLAG_FIN | TCP_FLAG_ACK, 0u, 0u, 0, 1, &fin_plan);
    c->retries = 0u; c->state = TCP_STATE_FIN_WAIT_1;
  } else if (c->state == TCP_STATE_CLOSE_WAIT) {
    tcp_prepare_tx_locked(c, TCP_FLAG_FIN | TCP_FLAG_ACK, 0u, 0u, 0, 1, &fin_plan);
    c->retries = 0u; c->state = TCP_STATE_LAST_ACK;
  } else {
    c->active = 0;
    c->state = TCP_STATE_CLOSED;
  }
  old_send = c->send_buf;
  old_recv = c->recv_buf;
  c->send_buf = NULL;
  c->recv_buf = NULL;
  c->send_cap = 0u;
  c->recv_cap = 0u;
  c->recv_mask = 0u;
  c->ooo_count = 0u;
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  if (fin_plan.valid) {
    (void)tcp_send_raw_segment(&fin_plan, NULL, 0u);
  }
  if (old_send) kfree(old_send);
  if (old_recv) kfree(old_recv);
  return 0;
}

void tcp_receive_segment(uint32_t src_ip, uint32_t dst_ip,
                         const uint8_t *segment, size_t len) {
  if (!segment || len < 20u) return;
  const struct tcp_header *hdr = (const struct tcp_header *)segment;
  uint16_t src_port = tcp_ntohs(hdr->src_port);
  uint16_t dst_port = tcp_ntohs(hdr->dst_port);
  uint32_t seq = tcp_ntohl(hdr->seq_num);
  uint32_t ack = tcp_ntohl(hdr->ack_num);
  uint16_t raw_win = tcp_ntohs(hdr->window);
  uint8_t flags = hdr->flags;
  uint32_t data_off = ((uint32_t)(hdr->data_offset >> 4)) * 4u;
  struct tcp_tx_plan tx_plan;
  uint64_t lock_flags = 0;

  __sync_fetch_and_add(&tcp_global_stats.segments_received, 1u);
  if (data_off < 20u || data_off > len) return;
  if (tcp_checksum(src_ip, dst_ip, segment, len) != 0u) return;

  tx_plan.valid = 0u;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  struct tcp_connection *c = NULL, *listener = NULL;
  for (int i = 0; i < TCP_MAX_CONNECTIONS; i++) {
    if (!tcp_conns[i].active || tcp_conns[i].local_port != dst_port) continue;
    if (tcp_conns[i].state == TCP_STATE_LISTEN) {
      listener = &tcp_conns[i];
    } else if (tcp_conns[i].remote_port == src_port &&
               tcp_conns[i].remote_ip == src_ip) {
      c = &tcp_conns[i];
      break;
    }
  }
  if (!c) c = listener;
  if (!c) {
    spin_unlock_irqrestore(&tcp_lock, lock_flags);
    return;
  }
  if (flags & TCP_FLAG_RST) {
    c->state = TCP_STATE_CLOSED;
    c->active = 0;
    tcp_global_stats.resets++;
    spin_unlock_irqrestore(&tcp_lock, lock_flags);
    return;
  }

  switch (c->state) {
  case TCP_STATE_SYN_SENT:
    if ((flags & (TCP_FLAG_SYN | TCP_FLAG_ACK)) == (TCP_FLAG_SYN | TCP_FLAG_ACK)) {
      c->irs = seq;
      c->rcv_nxt = seq + 1u;
      c->snd_una = ack;
      tcp_parse_syn_options(c, segment, data_off, 1);
      c->snd_wnd = ((uint32_t)raw_win) << c->snd_wscale;
      c->state = TCP_STATE_ESTABLISHED;
      tcp_prepare_tx_locked(c, TCP_FLAG_ACK, 0u, 0u, 0, 0, &tx_plan);
    }
    break;

  case TCP_STATE_LISTEN:
    if (flags & TCP_FLAG_SYN) {
      int j;
      for (j = 0; j < TCP_MAX_CONNECTIONS; j++) {
        if (!tcp_conns[j].active) break;
      }
      if (j < TCP_MAX_CONNECTIONS) {
        struct tcp_connection *ch = &tcp_conns[j];
        tcp_memset(ch, 0, sizeof(*ch));
        ch->active = 1;
        ch->local_ip = dst_ip;
        ch->local_port = dst_port;
        ch->remote_ip = src_ip;
        ch->remote_port = src_port;
        ch->parent_conn_id = (int)(c - tcp_conns);
        ch->accepted = 0u;
        ch->socket_fd = -1;
        ch->irs = seq;
        ch->rcv_nxt = seq + 1u;
        ch->iss = tcp_gen_isn();
        ch->snd_nxt = ch->iss;
        ch->snd_una = ch->iss;
        ch->mss = TCP_MSS_DEFAULT;
        tcp_alloc_buffers(ch);
        tcp_parse_syn_options(ch, segment, data_off, 1);
        ch->snd_wnd = ((uint32_t)raw_win) << ch->snd_wscale;
        ch->state = TCP_STATE_SYN_RCVD;
        tcp_prepare_tx_locked(ch, TCP_FLAG_SYN | TCP_FLAG_ACK, 0u, 0u, 0, 1, &tx_plan);
      }
    }
    break;

  case TCP_STATE_SYN_RCVD:
    if (flags & TCP_FLAG_ACK) {
      c->snd_una = ack;
      c->snd_wnd = ((uint32_t)raw_win) << c->snd_wscale;
      c->state = TCP_STATE_ESTABLISHED;
    }
    break;

  case TCP_STATE_ESTABLISHED: {
    size_t orig_len = len - data_off;
    size_t data_len = orig_len;
    const uint8_t *payload = segment + data_off;
    uint32_t free_b = tcp_free_space(c);
    int send_ack_now = 0;

    if (flags & TCP_FLAG_ACK) {
      c->snd_una = ack;
      c->snd_wnd = ((uint32_t)raw_win) << c->snd_wscale;
    }
    if (data_len > 0u && c->recv_buf) {
      int32_t diff = (int32_t)(seq - c->rcv_nxt);
      if (diff < 0) {
        uint32_t overlap = (uint32_t)(-diff);
        if (overlap >= data_len) {
          send_ack_now = 1;
          data_len = 0u;
        } else {
          payload += overlap;
          data_len -= overlap;
          seq += overlap;
          diff = 0;
        }
      }
      if (data_len > 0u) {
        if ((uint32_t)diff >= free_b) {
          send_ack_now = 1;
        } else {
          if (data_len > free_b - (uint32_t)diff) {
            data_len = free_b - (uint32_t)diff;
          }
          tcp_ring_write_at(c, (uint32_t)diff, payload, data_len);
          if (diff == 0) {
            c->recv_len += (uint32_t)data_len;
            c->rcv_nxt += (uint32_t)data_len;
            tcp_ooo_drain(c);
            c->pending_ack_segs++;
            if (c->pending_ack_segs >= 4u || c->ooo_count > 0u) {
              send_ack_now = 1;
            }
          } else {
            tcp_ooo_insert(c, seq, (uint32_t)data_len);
            send_ack_now = 1;
          }
        }
      }
    }
    if (flags & TCP_FLAG_FIN) {
      c->fin_received = 1u;
      c->fin_seq = (uint32_t)(tcp_ntohl(hdr->seq_num) + (uint32_t)orig_len);
      send_ack_now = 1;
    }
    if (c->fin_received && c->fin_seq == c->rcv_nxt) {
      c->fin_received = 0u;
      c->rcv_nxt++;
      c->state = TCP_STATE_CLOSE_WAIT;
      send_ack_now = 1;
    }
    if (send_ack_now) {
      tcp_prepare_tx_locked(c, TCP_FLAG_ACK, 0u, 0u, 0, 0, &tx_plan);
    }
    break;
  }

  case TCP_STATE_FIN_WAIT_1:
    if (flags & TCP_FLAG_ACK) {
      c->snd_una = ack;
      if (flags & TCP_FLAG_FIN) {
        c->rcv_nxt++;
        c->state = TCP_STATE_TIME_WAIT;
        tcp_prepare_tx_locked(c, TCP_FLAG_ACK, 0u, 0u, 0, 0, &tx_plan);
      } else {
        c->state = TCP_STATE_FIN_WAIT_2;
      }
    }
    break;

  case TCP_STATE_FIN_WAIT_2:
    if (flags & TCP_FLAG_FIN) {
      c->rcv_nxt++;
      c->state = TCP_STATE_TIME_WAIT;
      tcp_prepare_tx_locked(c, TCP_FLAG_ACK, 0u, 0u, 0, 0, &tx_plan);
    }
    break;

  case TCP_STATE_LAST_ACK:
    if (flags & TCP_FLAG_ACK) {
      c->state = TCP_STATE_CLOSED;
      c->active = 0;
    }
    break;

  case TCP_STATE_TIME_WAIT:
    c->active = 0;
    c->state = TCP_STATE_CLOSED;
    break;

  default:
    break;
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  if (tx_plan.valid) {
    (void)tcp_send_raw_segment(&tx_plan, NULL, 0u);
  }
}

void tcp_flush_acks(void) {
  struct tcp_tx_plan plans[TCP_MAX_CONNECTIONS];
  uint64_t lock_flags = 0;
  int count = 0;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  for (int i = 0; i < TCP_MAX_CONNECTIONS; i++) {
    struct tcp_connection *c = &tcp_conns[i];
    if (c->active && c->state == TCP_STATE_ESTABLISHED && c->pending_ack_segs > 0u) {
      tcp_prepare_tx_locked(c, TCP_FLAG_ACK, 0u, 0u, 0, 0, &plans[count]);
      if (plans[count].valid) count++;
    }
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  for (int i = 0; i < count; i++) {
    (void)tcp_send_raw_segment(&plans[i], NULL, 0u);
  }
}

int tcp_send_window_ack(int conn_id) {
  if (conn_id < 0 || conn_id >= TCP_MAX_CONNECTIONS) return -1;
  struct tcp_tx_plan p; uint64_t f = 0; p.valid = 0u;
  spin_lock_irqsave(&tcp_lock, &f);
  struct tcp_connection *c = &tcp_conns[conn_id];
  if (c->active && c->state == TCP_STATE_ESTABLISHED)
    tcp_prepare_tx_locked(c, TCP_FLAG_ACK, 0u, 0u, 0, 0, &p);
  spin_unlock_irqrestore(&tcp_lock, f);
  return p.valid ? tcp_send_raw_segment(&p, NULL, 0u) : 0;
}

int tcp_is_healthy_idle(int conn_id) {
  if (conn_id < 0 || conn_id >= TCP_MAX_CONNECTIONS) return 0;
  uint64_t lock_flags = 0;
  int healthy = 0;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  const struct tcp_connection *c = &tcp_conns[conn_id];
  if (c->active && c->state == TCP_STATE_ESTABLISHED &&
      c->recv_len == 0u && c->ooo_count == 0u && !c->fin_received) {
    healthy = 1;
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  return healthy;
}

void tcp_timer_tick(void) {
  uint64_t lock_flags = 0;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  for (int i = 0; i < TCP_MAX_CONNECTIONS; i++) {
    struct tcp_connection *c = &tcp_conns[i];
    if (!c->active) continue;
    int closing = (c->state == TCP_STATE_FIN_WAIT_1 || c->state == TCP_STATE_FIN_WAIT_2 ||
                   c->state == TCP_STATE_CLOSING || c->state == TCP_STATE_LAST_ACK);
    if (c->state == TCP_STATE_TIME_WAIT || (closing && ++c->retries >= 30u)) {
      c->active = 0; c->state = TCP_STATE_CLOSED;
    }
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
}

void tcp_stats_get(struct tcp_stats *out) {
  if (out) *out = tcp_global_stats;
}

int tcp_connection_state(int conn_id) {
  if (conn_id < 0 || conn_id >= TCP_MAX_CONNECTIONS) return TCP_STATE_CLOSED;
  return tcp_conns[conn_id].state;
}

int tcp_retransmit_syn(int conn_id) {
  if (conn_id < 0 || conn_id >= TCP_MAX_CONNECTIONS) return -1;
  struct tcp_tx_plan plan;
  uint64_t lock_flags = 0;
  plan.valid = 0u;
  spin_lock_irqsave(&tcp_lock, &lock_flags);
  struct tcp_connection *c = &tcp_conns[conn_id];
  if (c->active && c->state == TCP_STATE_SYN_SENT) {
    tcp_prepare_tx_locked(c, TCP_FLAG_SYN, 0u, c->iss, 1, 0, &plan);
  }
  spin_unlock_irqrestore(&tcp_lock, lock_flags);
  if (!plan.valid) return -1;
  int r = tcp_send_raw_segment(&plan, NULL, 0u);
  if (r == 0) __sync_fetch_and_add(&tcp_global_stats.retransmits, 1u);
  return r;
}

size_t tcp_available(int conn_id) {
  if (conn_id < 0 || conn_id >= TCP_MAX_CONNECTIONS) return 0;
  if (!tcp_conns[conn_id].active || !tcp_conns[conn_id].recv_buf) return 0;
  return (size_t)tcp_conns[conn_id].recv_len;
}
