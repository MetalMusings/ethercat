/*****************************************************************************
 *
 *  Copyright (C) 2026  the contributors of this fork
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
 * Busy polling in the XDP receive (ecrt_lib_set_busy_poll()).
 *
 * Without it an answer frame is taken from the card by its interrupt: the
 * IRQ, the IRQ thread's wake-up and the kernel's NAPI poll, then the cyclic
 * thread finds it in the socket's ring. With busy polling the cyclic
 * thread's receive runs the NAPI poll itself when the ring is empty
 * (SO_PREFER_BUSY_POLL). The card's napi_defer_hard_irqs and
 * gro_flush_timeout keep its interrupts off meanwhile, so that the
 * interrupt thread does not take the frame first; the kernel switches them
 * back on when nobody has polled for gro_flush_timeout.
 *
 * Measured 2026-12-23 on an Intel i226 (igc), 250 us cycle, 60 s: the
 * kernel saw the answer 6 us earlier (median 34 -> 28 us from the send),
 * and the cyclic thread had it at 31.6 us instead of 36.0 (99 % 42 -> 36).
 * Busy polling with the interrupts left on gained only 2.7 us: interrupt
 * thread and cyclic thread then race for the frame.
 *
 * A receive polls only while a frame it sent is not back (frames not
 * answered within 1 ms of the last send count as back): a pass finds
 * nothing otherwise and costs several us. Measured in ecat (turn-around one cycle: one frame waited for in the
 * read, another sent at the end of the cycle and taken in the next read):
 * a poll at every receive made its read 4 us slower than by interrupt;
 * polling only while a frame is out gave the interrupt's figures, no gain,
 * since the answer to the frame sent at the end of the cycle then waits in
 * the card for the next read's poll instead of being taken by the
 * interrupt thread meanwhile (2026-12-23).
 *
 * The two sysfs values are the card's, for every program using it; the
 * master sets them when it opens the card and puts back what it found when
 * it closes. A master that ended without closing leaves them set: frames
 * to the kernel's own stack then wait up to gro_flush_timeout, which an
 * EtherCAT-only card does not notice. The next master finds its own values
 * and puts the kernel's defaults (0, 0) back at its close.
 */

#ifndef __EC_TRANSPORT_BUSYPOLL_H__
#define __EC_TRANSPORT_BUSYPOLL_H__

/** napi_defer_hard_irqs while busy polling: empty NAPI polls before the
 * interrupts come back on. */
#define EC_BUSY_POLL_DEFER_IRQS 2

/** gro_flush_timeout while busy polling, ns. Longer than the cycles the
 * master is run at: after a cycle longer than this the card's interrupt
 * comes back for the next frame (which works, at the time without busy
 * polling). */
#define EC_BUSY_POLL_FLUSH_NS 2000000

/** SO_BUSY_POLL (us; a receive with MSG_DONTWAIT polls once whatever the
 * value) and SO_BUSY_POLL_BUDGET. */
#define EC_BUSY_POLL_US 20
#define EC_BUSY_POLL_BUDGET 16

/** The library's setting (ecrt_lib_set_busy_poll()): 1 on, 0 off. */
void ec_busy_poll_set(int on);
int ec_busy_poll_get(void);

/** The card's two values as they were before ec_napi_defer_on(). */
typedef struct {
    int saved;                /**< The fields hold what was changed. */
    unsigned long defer_irqs; /**< napi_defer_hard_irqs before. */
    unsigned long flush_ns;   /**< gro_flush_timeout before. */
    int ours;                 /**< They were ours already (a master that did
                                   not close): put back as 0, 0. */
} ec_napi_defer_t;

/**
 * Set napi_defer_hard_irqs and gro_flush_timeout of \a iface for busy
 * polling, keeping what they were in \a d.
 * \return 1 when changed, 0 when they had these values already (then 0, 0
 *         is put back at the restore: d->ours), or a negative errno (no
 *         such files: an older kernel; no permission). Nothing is changed
 *         on an error: a half-made change is put back.
 */
int ec_napi_defer_on(ec_napi_defer_t *d, const char *iface);

/**
 * Put back what ec_napi_defer_on() changed (or 0, 0 for d->ours). Does
 * nothing when nothing was saved; the record is dropped either way.
 * \return 1 when put back, 0 when there was nothing to do, or a negative
 *         errno.
 */
int ec_napi_defer_restore(ec_napi_defer_t *d, const char *iface);

/** For tests: the directory that holds the interfaces (NULL:
 * /sys/class/net). */
void ec_napi_defer_set_root(const char *dir);

#endif
