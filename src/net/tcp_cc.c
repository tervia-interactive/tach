/*
 * net/tcp_cc.c - TCP congestion control: RTO, sliding window, TIME_WAIT
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Implements RFC 6298 (RTO), RFC 5681 (congestion control), TIME_WAIT.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>

#define TCP_RTO_MIN_MS      200
#define TCP_RTO_MAX_MS    32000
#define TCP_INIT_CWND         2
#define TCP_INIT_SSTHRESH    32
#define TCP_MSS             512
#define TCP_WINDOW_MAX     4096
#define TCP_TIME_WAIT_MS  30000
#define TCP_MAX_RETRANS      12

struct tcp_cc_state {
    uint32_t cwnd;
    uint32_t ssthresh;
    uint32_t rto_ms;
    uint32_t srtt_ms;
    uint32_t rttvar_ms;
    uint32_t dup_acks;
    uint32_t in_flight;
    uint32_t send_una;
    uint32_t recv_wnd;
    uint64_t last_send_ms;
    uint64_t last_recv_ms;
    uint32_t retransmits;
    uint32_t total_retrans;
    uint32_t time_wait_ms;
    uint8_t  in_time_wait;
    uint8_t  fast_recovery;
};

void tcp_cc_init(struct tcp_cc_state* cc) {
    cc->cwnd = TCP_INIT_CWND;
    cc->ssthresh = TCP_INIT_SSTHRESH;
    cc->rto_ms = 3000;
    cc->srtt_ms = 0;
    cc->rttvar_ms = 0;
    cc->dup_acks = 0;
    cc->in_flight = 0;
    cc->send_una = 0;
    cc->recv_wnd = TCP_WINDOW_MAX;
    cc->retransmits = 0;
    cc->total_retrans = 0;
    cc->time_wait_ms = 0;
    cc->in_time_wait = 0;
    cc->fast_recovery = 0;
}

void tcp_cc_rtt_update(struct tcp_cc_state* cc, uint32_t rtt_ms) {
    if (cc->srtt_ms == 0) {
        cc->srtt_ms = rtt_ms;
        cc->rttvar_ms = rtt_ms / 2;
    } else {
        int diff = (int)rtt_ms - (int)cc->srtt_ms;
        if (diff < 0) diff = -diff;
        cc->rttvar_ms = (3 * cc->rttvar_ms + (uint32_t)diff) / 4;
        cc->srtt_ms = (7 * cc->srtt_ms + rtt_ms) / 8;
    }
    uint32_t rto = cc->srtt_ms + 4 * cc->rttvar_ms;
    if (rto < TCP_RTO_MIN_MS) rto = TCP_RTO_MIN_MS;
    if (rto > TCP_RTO_MAX_MS) rto = TCP_RTO_MAX_MS;
    cc->rto_ms = rto;
}

void tcp_cc_timeout(struct tcp_cc_state* cc) {
    cc->rto_ms *= 2;
    if (cc->rto_ms > TCP_RTO_MAX_MS) cc->rto_ms = TCP_RTO_MAX_MS;
    cc->retransmits++;
    cc->total_retrans++;
    cc->ssthresh = cc->cwnd / 2;
    if (cc->ssthresh < 2) cc->ssthresh = 2;
    cc->cwnd = 1;
    cc->fast_recovery = 0;
    cc->dup_acks = 0;
}

void tcp_cc_ack(struct tcp_cc_state* cc, uint32_t acked_bytes) {
    (void)acked_bytes;
    cc->retransmits = 0;
    cc->dup_acks = 0;
    if (cc->fast_recovery) {
        cc->fast_recovery = 0;
        cc->cwnd = cc->ssthresh;
    } else if (cc->cwnd < cc->ssthresh) {
        cc->cwnd++;
    } else if (cc->cwnd < TCP_WINDOW_MAX / TCP_MSS) {
        cc->cwnd++;
    }
}

int tcp_cc_dup_ack(struct tcp_cc_state* cc) {
    cc->dup_acks++;
    if (cc->dup_acks == 3 && !cc->fast_recovery) {
        cc->ssthresh = cc->cwnd / 2;
        if (cc->ssthresh < 2) cc->ssthresh = 2;
        cc->cwnd = cc->ssthresh + 3;
        cc->fast_recovery = 1;
        return 1;
    }
    return 0;
}

uint32_t tcp_cc_send_window(const struct tcp_cc_state* cc) {
    uint32_t w = cc->cwnd * TCP_MSS;
    if (w > cc->recv_wnd) w = cc->recv_wnd;
    if (w > TCP_WINDOW_MAX) w = TCP_WINDOW_MAX;
    return w;
}

int tcp_cc_retransmit_due(const struct tcp_cc_state* cc, uint64_t now_ms) {
    if (cc->in_time_wait) return 0;
    if (cc->in_flight == 0) return 0;
    return (now_ms - cc->last_send_ms) >= cc->rto_ms;
}

int tcp_cc_give_up(const struct tcp_cc_state* cc) {
    return cc->retransmits >= TCP_MAX_RETRANS;
}

void tcp_cc_enter_time_wait(struct tcp_cc_state* cc) {
    cc->in_time_wait = 1;
    cc->time_wait_ms = 0;
}

int tcp_cc_time_wait_tick(struct tcp_cc_state* cc, uint32_t elapsed_ms) {
    if (!cc->in_time_wait) return 0;
    cc->time_wait_ms += elapsed_ms;
    if (cc->time_wait_ms >= TCP_TIME_WAIT_MS) {
        cc->in_time_wait = 0;
        return 1;
    }
    return 0;
}
