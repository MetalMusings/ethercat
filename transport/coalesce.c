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
 * Receive interrupt coalescing off while the master uses the card, see
 * coalesce.h.
 */

#include "coalesce.h"

#include <errno.h>
#include <linux/sockios.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int (*coalesce_ioctl)(struct ifreq *ifr) = NULL;

void ec_coalesce_set_ioctl(int (*fn)(struct ifreq *ifr))
{
    coalesce_ioctl = fn;
}

/** One SIOCETHTOOL call on \a iface with \a ec; 0 or a negative errno. */
static int ethtool_call(const char *iface, struct ethtool_coalesce *ec)
{
    struct ifreq ifr;
    int fd, ret;

    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, iface, IFNAMSIZ - 1);
    ifr.ifr_data = (void *) ec;
    if (coalesce_ioctl) {
        return coalesce_ioctl(&ifr);
    }
    fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -errno;
    }
    ret = ioctl(fd, SIOCETHTOOL, &ifr) < 0 ? -errno : 0;
    close(fd);
    return ret;
}

int ec_coalesce_rx_off(ec_coalesce_t *c, const char *iface)
{
    struct ethtool_coalesce now;
    int ret;

    if (!c || !iface) {
        return -EINVAL;
    }
    c->saved = 0;
    memset(&now, 0, sizeof(now));
    now.cmd = ETHTOOL_GCOALESCE;
    ret = ethtool_call(iface, &now);
    if (ret < 0) {
        return ret;
    }
    if (now.rx_coalesce_usecs == 0 && !now.use_adaptive_rx_coalesce) {
        return 0;
    }
    c->orig = now;
    /* As ethtool -C does: what was read, with the receive side changed.
     * A driver whose queues share one interrupt per pair (igb, igc) moves
     * the transmit side with it. */
    now.cmd = ETHTOOL_SCOALESCE;
    now.rx_coalesce_usecs = 0;
    now.use_adaptive_rx_coalesce = 0;
    ret = ethtool_call(iface, &now);
    if (ret < 0) {
        return ret;
    }
    c->saved = 1;
    return 1;
}

int ec_coalesce_restore(ec_coalesce_t *c, const char *iface)
{
    struct ethtool_coalesce now;
    unsigned int cur_tx;
    int ret;

    if (!c || !c->saved || !iface) {
        return 0;
    }
    c->saved = 0;
    memset(&now, 0, sizeof(now));
    now.cmd = ETHTOOL_GCOALESCE;
    ret = ethtool_call(iface, &now);
    if (ret < 0) {
        return ret;
    }
    cur_tx = now.tx_coalesce_usecs;
    now.cmd = ETHTOOL_SCOALESCE;
    now.rx_coalesce_usecs = c->orig.rx_coalesce_usecs;
    now.use_adaptive_rx_coalesce = c->orig.use_adaptive_rx_coalesce;
    now.tx_coalesce_usecs = c->orig.tx_coalesce_usecs;
    ret = ethtool_call(iface, &now);
    if (ret == -EINVAL && now.tx_coalesce_usecs != cur_tx) {
        /* paired queues (igb, igc): the transmit side cannot be set on
         * its own and follows the receive side */
        now.tx_coalesce_usecs = cur_tx;
        ret = ethtool_call(iface, &now);
    }
    return ret < 0 ? ret : 1;
}
