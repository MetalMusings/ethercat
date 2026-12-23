/******************************************************************************
 *
 *  Copyright (C) 2026  the contributors of this fork
 *
 *  This file is part of the IgH EtherCAT Master.
 *
 *  The IgH EtherCAT Master is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License version 2, as
 *  published by the Free Software Foundation.
 *
 *****************************************************************************/

/**
 * \file
 * The network card's receive interrupt coalescing, switched off while a
 * master uses the card and put back when it is done.
 *
 * Coalescing makes the card wait before it raises the receive interrupt
 * (ethtool's rx-usecs), to gather several packets per interrupt. EtherCAT
 * sends one frame and waits for it, so every microsecond of that wait is
 * added to the frame's round trip. Measured 2026-12-23 on an Intel i226
 * (igc) at a 250 us cycle: the driver's default rx-usecs 3 (dynamic) gave a
 * median round trip of 108 us with a third of the frames later than 187
 * us; rx-usecs 0 gave 36 us. The setting is the card's, not the socket's,
 * and is lost when the driver is reloaded, so the master sets it each time
 * it opens the card.
 */

#ifndef __EC_TRANSPORT_COALESCE_H__
#define __EC_TRANSPORT_COALESCE_H__

#include <linux/ethtool.h>
#include <net/if.h>

/** The card's coalescing as it was before ec_coalesce_rx_off(). */
typedef struct {
    int saved;                    /**< orig holds what was changed. */
    struct ethtool_coalesce orig; /**< As read before the change. */
} ec_coalesce_t;

/**
 * Switch off the receive coalescing of \a iface (rx-usecs 0, adaptive
 * receive coalescing off), keeping what it was in \a c.
 *
 * \return 1 when it was changed, 0 when it was off already, or a negative
 *         errno: the driver has no coalescing to read (-EOPNOTSUPP) or
 *         refused the change. Nothing is kept then.
 */
int ec_coalesce_rx_off(ec_coalesce_t *c, const char *iface);

/**
 * Put back what ec_coalesce_rx_off() changed. Does nothing when nothing was
 * changed; the record is dropped either way.
 *
 * \return 1 when put back, 0 when there was nothing to do, or a negative
 *         errno.
 */
int ec_coalesce_restore(ec_coalesce_t *c, const char *iface);

/** For tests: the SIOCETHTOOL call (NULL: the real one). */
void ec_coalesce_set_ioctl(int (*fn)(struct ifreq *ifr));

#endif
