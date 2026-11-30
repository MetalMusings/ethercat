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
 * Frame round trip: pairing of a frame's time stamps and the histograms
 * (EC_CMD_ROUNDTRIP).
 *
 * A transport that can stamp frames creates an ec_rtt_t when it opens and
 * reports to it from its send and receive functions while ec_rtt_on() is
 * true. A frame is known by the index of its first datagram (byte 17 of
 * the Ethernet frame), which the answer carries back unchanged.
 *
 * Threads: the send/receive functions run in the application's cyclic
 * thread; ec_rtt_control() runs in the IPC thread. Only control() changes
 * the measuring flag; the histograms are cleared while it is off, so the
 * cyclic thread never sees them half cleared. A read during a measurement
 * may see one frame counted in one field and not yet in another.
 */

#ifndef __EC_RTT_H__
#define __EC_RTT_H__

#include <stddef.h>
#include <stdint.h>

#include "ectp.h"

struct ec_ioctl_rtt;

typedef struct ec_rtt ec_rtt_t;

/** Create; \a caps are EC_RTT_CAN_* flags. NULL when out of memory. */
ec_rtt_t *ec_rtt_create(unsigned int caps);
void ec_rtt_destroy(ec_rtt_t *rtt);

/** Change what the transport can give (e.g. no card stamps after all). */
void ec_rtt_set_caps(ec_rtt_t *rtt, unsigned int caps);

/** \a hook(on, arg) is called (in the IPC thread) when a measurement
 * starts (on 1, before the first frame is counted) and stops (on 0): for a
 * transport whose stamps must be switched on, such as an XDP program's
 * flag. */
void ec_rtt_set_hook(ec_rtt_t *rtt, void (*hook)(int on, void *arg),
        void *arg);

/** True while a measurement runs. */
int ec_rtt_on(const ec_rtt_t *rtt) ECRT_RT_ATTR;

/** A frame was sent at \a t_ns, in the clock of the transport's receive
 * stamps (raw: CLOCK_REALTIME, the kernel's; XDP: CLOCK_MONOTONIC, the
 * program's bpf_ktime_get_ns()). */
void ec_rtt_sent(ec_rtt_t *rtt, const uint8_t *frame, size_t len,
        uint64_t t_ns) ECRT_RT_ATTR;

/** The card's stamp of a sent frame (it may come before or after the
 * answer). */
void ec_rtt_tx_hw(ec_rtt_t *rtt, const uint8_t *frame, size_t len,
        uint64_t hw_ns) ECRT_RT_ATTR;

/** An answer came: the kernel's stamp \a sw_ns and the card's \a hw_ns,
 * either 0 when missing. */
void ec_rtt_received(ec_rtt_t *rtt, const uint8_t *frame, size_t len,
        uint64_t sw_ns, uint64_t hw_ns) ECRT_RT_ATTR;

/** EC_CMD_ROUNDTRIP: carry out io->action, then fill in the rest. */
int ec_rtt_control(ec_rtt_t *rtt, struct ec_ioctl_rtt *io);

/** The same for a transport, -EOPNOTSUPP when it has no round trip. */
int ec_transport_roundtrip(ec_transport_t *transport, struct ec_ioctl_rtt *io);

#endif
