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
 * Tests for switching the card's receive coalescing off and back
 * (coalesce.c), against a fake SIOCETHTOOL that behaves like a card with
 * paired queues (igb, igc: the transmit side follows the receive side and
 * cannot be set on its own) or with separate ones.
 */

#include <errno.h>
#include <string.h>

#include "coalesce.h"
#include "test.h"

static struct {
    unsigned int rx, tx, adaptive;
    int paired;          /* tx follows rx; a different tx is refused */
    int fail_get, fail_set;
    int gets, sets;
    char name[IFNAMSIZ];
} card;

static int fake_ioctl(struct ifreq *ifr)
{
    struct ethtool_coalesce *ec = (struct ethtool_coalesce *) ifr->ifr_data;

    strncpy(card.name, ifr->ifr_name, IFNAMSIZ - 1);
    if (ec->cmd == ETHTOOL_GCOALESCE) {
        card.gets++;
        if (card.fail_get) {
            return -card.fail_get;
        }
        ec->rx_coalesce_usecs = card.rx;
        ec->tx_coalesce_usecs = card.tx;
        ec->use_adaptive_rx_coalesce = card.adaptive;
        return 0;
    }
    if (ec->cmd == ETHTOOL_SCOALESCE) {
        card.sets++;
        if (card.fail_set) {
            return -card.fail_set;
        }
        if (card.paired && ec->tx_coalesce_usecs != card.tx) {
            return -EINVAL;
        }
        card.rx = ec->rx_coalesce_usecs;
        card.adaptive = ec->use_adaptive_rx_coalesce;
        card.tx = card.paired ? card.rx : ec->tx_coalesce_usecs;
        return 0;
    }
    return -EOPNOTSUPP;
}

static void reset(unsigned int rx, unsigned int tx, int paired)
{
    memset(&card, 0, sizeof(card));
    card.rx = rx;
    card.tx = tx;
    card.paired = paired;
}

int main(void)
{
    ec_coalesce_t c;

    ec_coalesce_set_ioctl(fake_ioctl);

    /* igc's default: dynamic rx-usecs 3, paired queues; off, then back */
    reset(3, 3, 1);
    memset(&c, 0, sizeof(c));
    TEST_CHECK_EQ(1, ec_coalesce_rx_off(&c, "enp2s0"));
    TEST_CHECK_STREQ("enp2s0", card.name);
    TEST_CHECK_EQ(0, card.rx);
    TEST_CHECK_EQ(0, card.tx);
    TEST_CHECK_EQ(3, c.orig.rx_coalesce_usecs);
    TEST_CHECK_EQ(1, ec_coalesce_restore(&c, "enp2s0"));
    TEST_CHECK_EQ(3, card.rx);
    TEST_CHECK_EQ(3, card.tx);
    /* the record is dropped: a second restore does nothing */
    card.sets = 0;
    TEST_CHECK_EQ(0, ec_coalesce_restore(&c, "enp2s0"));
    TEST_CHECK_EQ(0, card.sets);

    /* separate queues: the transmit side is left as it was */
    reset(50, 20, 0);
    TEST_CHECK_EQ(1, ec_coalesce_rx_off(&c, "eth1"));
    TEST_CHECK_EQ(0, card.rx);
    TEST_CHECK_EQ(20, card.tx);
    card.tx = 25;   /* changed by someone meanwhile: put back as found */
    TEST_CHECK_EQ(1, ec_coalesce_restore(&c, "eth1"));
    TEST_CHECK_EQ(50, card.rx);
    TEST_CHECK_EQ(20, card.tx);

    /* already off: nothing set, nothing to put back */
    reset(0, 0, 1);
    TEST_CHECK_EQ(0, ec_coalesce_rx_off(&c, "enp2s0"));
    TEST_CHECK_EQ(0, card.sets);
    TEST_CHECK_EQ(0, ec_coalesce_restore(&c, "enp2s0"));
    TEST_CHECK_EQ(0, card.sets);

    /* adaptive coalescing with rx-usecs 0 still counts as on */
    reset(0, 0, 0);
    card.adaptive = 1;
    TEST_CHECK_EQ(1, ec_coalesce_rx_off(&c, "eth2"));
    TEST_CHECK_EQ(0, card.adaptive);
    TEST_CHECK_EQ(1, ec_coalesce_restore(&c, "eth2"));
    TEST_CHECK_EQ(1, card.adaptive);

    /* a driver without coalescing, and one that refuses the change */
    reset(3, 3, 1);
    card.fail_get = EOPNOTSUPP;
    TEST_CHECK_EQ(-EOPNOTSUPP, ec_coalesce_rx_off(&c, "eth3"));
    TEST_CHECK_EQ(0, card.sets);
    TEST_CHECK_EQ(0, ec_coalesce_restore(&c, "eth3"));
    reset(3, 3, 1);
    card.fail_set = EPERM;
    TEST_CHECK_EQ(-EPERM, ec_coalesce_rx_off(&c, "eth3"));
    TEST_CHECK_EQ(3, card.rx);
    card.fail_set = 0;
    TEST_CHECK_EQ(0, ec_coalesce_restore(&c, "eth3"));
    TEST_CHECK_EQ(3, card.rx);

    TEST_CHECK_EQ(-EINVAL, ec_coalesce_rx_off(NULL, "eth0"));

    ec_coalesce_set_ioctl(NULL);
    return test_done("test_coalesce");
}
