/*****************************************************************************
 *
 *  This file is part of the IgH EtherCAT Master.
 *
 *  The IgH EtherCAT Master is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License version 2, as
 *  published by the Free Software Foundation.
 *
 ****************************************************************************/

/**
 * \file
 * Frame round trip: pairing and histograms (see rtt.h).
 */

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "rtt.h"
#include "../master/ec_ioctl_data.h"

/****************************************************************************/

/** What is known of a frame in flight. */
#define RTT_SENT    0x1 /**< Sent while measuring; t_send is valid. */
#define RTT_TX_HW   0x2 /**< tx_hw is valid. */
#define RTT_RX_HW   0x4 /**< rx_hw is valid (answer came first). */
#define RTT_ANSWER  0x8 /**< The answer was counted. */

typedef struct {
    uint64_t t_send;
    uint64_t tx_hw;
    uint64_t rx_hw;
    uint8_t state;
} rtt_frame_t;

struct ec_rtt {
    atomic_int measuring;
    atomic_uint caps;
    void (*hook)(int on, void *arg);
    void *hook_arg;
    uint64_t start_ns; /**< CLOCK_MONOTONIC at start. */
    uint64_t stop_ns;  /**< At stop, 0 while measuring. */
    uint64_t sent;
    rtt_frame_t frames[256]; /**< By the first datagram's index. */
    uint64_t count[2], over[2], min_ns[2], max_ns[2], sum_ns[2];
    uint32_t hist[2][EC_RTT_BINS];
};

/****************************************************************************/

static uint64_t mono_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000000000ULL + (uint64_t) ts.tv_nsec;
}

/** The frame's key: the first datagram's index; -1 if not EtherCAT. */
static int frame_key(const uint8_t *frame, size_t len) ECRT_RT_ATTR;
static int frame_key(const uint8_t *frame, size_t len)
{
    if (!frame || len < 18 || frame[12] != 0x88 || frame[13] != 0xA4) {
        return -1;
    }
    return frame[17];
}

static void count(ec_rtt_t *rtt, int which, uint64_t ns) ECRT_RT_ATTR;
static void count(ec_rtt_t *rtt, int which, uint64_t ns)
{
    uint64_t bin = ns / EC_RTT_BIN_NS;

    if (bin < EC_RTT_BINS) {
        rtt->hist[which][bin]++;
    } else {
        rtt->over[which]++;
    }
    if (!rtt->count[which] || ns < rtt->min_ns[which]) {
        rtt->min_ns[which] = ns;
    }
    if (ns > rtt->max_ns[which]) {
        rtt->max_ns[which] = ns;
    }
    rtt->sum_ns[which] += ns;
    rtt->count[which]++;
}

static void wire(ec_rtt_t *rtt, rtt_frame_t *f) ECRT_RT_ATTR;
static void wire(ec_rtt_t *rtt, rtt_frame_t *f)
{
    if ((f->state & (RTT_TX_HW | RTT_RX_HW)) == (RTT_TX_HW | RTT_RX_HW)) {
        if (f->rx_hw >= f->tx_hw) {
            count(rtt, EC_RTT_WIRE, f->rx_hw - f->tx_hw);
        }
        f->state &= (uint8_t) ~(RTT_TX_HW | RTT_RX_HW);
    }
}

/****************************************************************************/

ec_rtt_t *ec_rtt_create(unsigned int caps)
{
    ec_rtt_t *rtt = calloc(1, sizeof(*rtt));

    if (rtt) {
        atomic_init(&rtt->measuring, 0);
        atomic_init(&rtt->caps, caps);
    }
    return rtt;
}

void ec_rtt_destroy(ec_rtt_t *rtt)
{
    free(rtt);
}

void ec_rtt_set_caps(ec_rtt_t *rtt, unsigned int caps)
{
    if (rtt) {
        atomic_store(&rtt->caps, caps);
    }
}

void ec_rtt_set_hook(ec_rtt_t *rtt, void (*hook)(int on, void *arg),
        void *arg)
{
    if (rtt) {
        rtt->hook = hook;
        rtt->hook_arg = arg;
    }
}

int ec_rtt_on(const ec_rtt_t *rtt)
{
    return rtt && atomic_load_explicit(&rtt->measuring, memory_order_acquire);
}

void ec_rtt_sent(ec_rtt_t *rtt, const uint8_t *frame, size_t len,
        uint64_t t_ns)
{
    int key = frame_key(frame, len);
    rtt_frame_t *f;

    if (key < 0 || !ec_rtt_on(rtt)) {
        return;
    }
    f = &rtt->frames[key];
    f->t_send = t_ns;
    f->state = RTT_SENT;
    rtt->sent++;
}

void ec_rtt_tx_hw(ec_rtt_t *rtt, const uint8_t *frame, size_t len,
        uint64_t hw_ns)
{
    int key = frame_key(frame, len);
    rtt_frame_t *f;

    if (key < 0 || !hw_ns || !ec_rtt_on(rtt)) {
        return;
    }
    f = &rtt->frames[key];
    if (!(f->state & RTT_SENT)) {
        return;
    }
    f->tx_hw = hw_ns;
    f->state |= RTT_TX_HW;
    wire(rtt, f);
}

void ec_rtt_received(ec_rtt_t *rtt, const uint8_t *frame, size_t len,
        uint64_t sw_ns, uint64_t hw_ns)
{
    int key = frame_key(frame, len);
    rtt_frame_t *f;

    if (key < 0 || !ec_rtt_on(rtt)) {
        return;
    }
    f = &rtt->frames[key];
    /* An answer only once (a frame seen twice, e.g. a looped copy, is not
     * counted again). */
    if (!(f->state & RTT_SENT) || (f->state & RTT_ANSWER)) {
        return;
    }
    f->state |= RTT_ANSWER;
    if (sw_ns && sw_ns >= f->t_send) {
        count(rtt, EC_RTT_COMPUTER, sw_ns - f->t_send);
    }
    if (hw_ns) {
        f->rx_hw = hw_ns;
        f->state |= RTT_RX_HW;
        wire(rtt, f);
    }
}

/****************************************************************************/

int ec_rtt_control(ec_rtt_t *rtt, struct ec_ioctl_rtt *io)
{
    uint64_t now;
    int on;

    if (!rtt) {
        return -EOPNOTSUPP;
    }

    switch (io->action) {
        case EC_RTT_READ:
            break;
        case EC_RTT_START:
            /* Stop first, so that the cyclic thread leaves the tables
             * before they are cleared; a frame it is handling meanwhile is
             * counted in the old measurement or not at all. */
            atomic_store_explicit(&rtt->measuring, 0, memory_order_release);
            memset(rtt->frames, 0, sizeof(rtt->frames));
            memset(rtt->count, 0, sizeof(rtt->count));
            memset(rtt->over, 0, sizeof(rtt->over));
            memset(rtt->min_ns, 0, sizeof(rtt->min_ns));
            memset(rtt->max_ns, 0, sizeof(rtt->max_ns));
            memset(rtt->sum_ns, 0, sizeof(rtt->sum_ns));
            memset(rtt->hist, 0, sizeof(rtt->hist));
            rtt->sent = 0;
            if (rtt->hook) {
                rtt->hook(1, rtt->hook_arg);
            }
            rtt->start_ns = mono_ns();
            rtt->stop_ns = 0;
            atomic_store_explicit(&rtt->measuring, 1, memory_order_release);
            break;
        case EC_RTT_STOP:
            if (atomic_exchange(&rtt->measuring, 0)) {
                rtt->stop_ns = mono_ns();
                if (rtt->hook) {
                    rtt->hook(0, rtt->hook_arg);
                }
            }
            break;
        default:
            return -EINVAL;
    }

    on = atomic_load(&rtt->measuring);
    now = on ? mono_ns() : rtt->stop_ns;
    io->flags = atomic_load(&rtt->caps) | (on ? EC_RTT_MEASURING : 0);
    io->bin_ns = EC_RTT_BIN_NS;
    io->bins = EC_RTT_BINS;
    io->elapsed_ns = rtt->start_ns && now > rtt->start_ns
        ? now - rtt->start_ns : 0;
    io->sent = rtt->sent;
    memcpy(io->count, rtt->count, sizeof(io->count));
    memcpy(io->over, rtt->over, sizeof(io->over));
    memcpy(io->min_ns, rtt->min_ns, sizeof(io->min_ns));
    memcpy(io->max_ns, rtt->max_ns, sizeof(io->max_ns));
    memcpy(io->sum_ns, rtt->sum_ns, sizeof(io->sum_ns));
    memcpy(io->hist, rtt->hist, sizeof(io->hist));
    return 0;
}

int ec_transport_roundtrip(ec_transport_t *transport, struct ec_ioctl_rtt *io)
{
    if (!transport || !transport->rtt) {
        return -EOPNOTSUPP;
    }
    return ec_rtt_control(transport->rtt, io);
}
