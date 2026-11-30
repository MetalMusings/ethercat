/*****************************************************************************
 *
 *  Unit test: the frame round trip's pairing and histograms (transport/rtt.c).
 *
 *  A frame is known by its first datagram's index. The computer time is
 *  the kernel's receive stamp minus the send time; the wire time the
 *  card's receive stamp minus its send stamp, which may come after the
 *  answer. Nothing is counted while no measurement runs, an answer only
 *  once, a frame not sent while measuring never; a start clears.
 *
 *  This file is part of the IgH EtherCAT Master.
 *
 *  The IgH EtherCAT Master is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License version 2, as
 *  published by the Free Software Foundation.
 *
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "rtt.h"
#include "ec_ioctl_data.h"

#include "test.h"

static uint8_t frame[60];

static const uint8_t *fr(uint8_t idx)
{
    memset(frame, 0, sizeof(frame));
    frame[12] = 0x88;
    frame[13] = 0xA4;
    frame[17] = idx;
    return frame;
}

static ec_ioctl_rtt_t *io;

static void act(ec_rtt_t *rtt, uint32_t action)
{
    memset(io, 0, sizeof(*io));
    io->action = action;
    TEST_CHECK_EQ(0, ec_rtt_control(rtt, io));
}

int main(void)
{
    ec_rtt_t *rtt = ec_rtt_create(EC_RTT_CAN_COMPUTER | EC_RTT_CAN_WIRE);
    uint8_t other[60];

    io = calloc(1, sizeof(*io));
    TEST_CHECK(rtt != NULL && io != NULL);
    if (!rtt || !io) {
        return test_done("test_rtt");
    }

    /* not measuring: nothing counted, the card's abilities shown */
    ec_rtt_sent(rtt, fr(1), 60, 1000);
    ec_rtt_received(rtt, fr(1), 60, 71000, 0);
    act(rtt, EC_RTT_READ);
    TEST_CHECK_EQ(EC_RTT_CAN_COMPUTER | EC_RTT_CAN_WIRE, io->flags);
    TEST_CHECK_EQ(0, io->sent);
    TEST_CHECK_EQ(0, io->count[EC_RTT_COMPUTER]);
    TEST_CHECK_EQ(EC_RTT_BINS, io->bins);
    TEST_CHECK_EQ(EC_RTT_BIN_NS, io->bin_ns);

    act(rtt, EC_RTT_START);
    TEST_CHECK(io->flags & EC_RTT_MEASURING);
    TEST_CHECK(ec_rtt_on(rtt));

    /* computer time: 70 us */
    ec_rtt_sent(rtt, fr(1), 60, 1000);
    ec_rtt_received(rtt, fr(1), 60, 71000, 0);
    /* the card's stamp first, then the answer: wire 60.5 us */
    ec_rtt_sent(rtt, fr(2), 60, 100000);
    ec_rtt_tx_hw(rtt, fr(2), 60, 5000000);
    ec_rtt_received(rtt, fr(2), 60, 190000, 5060500);
    /* the answer first, the card's send stamp after it: wire 61 us */
    ec_rtt_sent(rtt, fr(3), 60, 200000);
    ec_rtt_received(rtt, fr(3), 60, 269999, 6061000);
    ec_rtt_tx_hw(rtt, fr(3), 60, 6000000);
    /* the same answer again: not counted */
    ec_rtt_received(rtt, fr(3), 60, 300000, 6100000);
    /* an answer to a frame never sent while measuring: not counted */
    ec_rtt_received(rtt, fr(9), 60, 300000, 6100000);
    /* not EtherCAT: not counted */
    memcpy(other, fr(4), sizeof(other));
    other[13] = 0x00;
    ec_rtt_sent(rtt, other, 60, 1);
    ec_rtt_received(rtt, other, 60, 2, 0);
    /* too short */
    ec_rtt_sent(rtt, fr(5), 17, 1);
    /* a frame whose answer never comes */
    ec_rtt_sent(rtt, fr(6), 60, 400000);
    /* beyond the last bin: 6 ms */
    ec_rtt_sent(rtt, fr(7), 60, 500000);
    ec_rtt_received(rtt, fr(7), 60, 6500000, 0);
    /* a stamp earlier than the send (clock stepped): not counted */
    ec_rtt_sent(rtt, fr(8), 60, 900000);
    ec_rtt_received(rtt, fr(8), 60, 800000, 0);

    act(rtt, EC_RTT_READ);
    TEST_CHECK_EQ(6, io->sent);
    TEST_CHECK_EQ(4, io->count[EC_RTT_COMPUTER]);
    TEST_CHECK_EQ(1, io->hist[EC_RTT_COMPUTER][70]);
    TEST_CHECK_EQ(1, io->hist[EC_RTT_COMPUTER][90]);
    TEST_CHECK_EQ(1, io->hist[EC_RTT_COMPUTER][69]);
    TEST_CHECK_EQ(1, io->over[EC_RTT_COMPUTER]);
    TEST_CHECK_EQ(69999, io->min_ns[EC_RTT_COMPUTER]);
    TEST_CHECK_EQ(6000000, io->max_ns[EC_RTT_COMPUTER]);
    TEST_CHECK_EQ(70000 + 90000 + 69999 + 6000000,
            io->sum_ns[EC_RTT_COMPUTER]);
    TEST_CHECK_EQ(2, io->count[EC_RTT_WIRE]);
    TEST_CHECK_EQ(1, io->hist[EC_RTT_WIRE][60]);
    TEST_CHECK_EQ(1, io->hist[EC_RTT_WIRE][61]);
    TEST_CHECK_EQ(60500, io->min_ns[EC_RTT_WIRE]);
    TEST_CHECK_EQ(61000, io->max_ns[EC_RTT_WIRE]);

    /* stopped: nothing more counted, the result stays */
    act(rtt, EC_RTT_STOP);
    TEST_CHECK(!(io->flags & EC_RTT_MEASURING));
    TEST_CHECK(!ec_rtt_on(rtt));
    ec_rtt_sent(rtt, fr(10), 60, 1000);
    ec_rtt_received(rtt, fr(10), 60, 71000, 0);
    act(rtt, EC_RTT_READ);
    TEST_CHECK_EQ(6, io->sent);
    TEST_CHECK_EQ(4, io->count[EC_RTT_COMPUTER]);

    /* a frame sent before a start is not paired after it */
    ec_rtt_sent(rtt, fr(11), 60, 1000);
    act(rtt, EC_RTT_START);
    TEST_CHECK_EQ(0, io->sent);
    TEST_CHECK_EQ(0, io->count[EC_RTT_COMPUTER]);
    TEST_CHECK_EQ(0, io->hist[EC_RTT_COMPUTER][70]);
    TEST_CHECK_EQ(0, io->max_ns[EC_RTT_COMPUTER]);
    ec_rtt_received(rtt, fr(11), 60, 71000, 0);
    ec_rtt_received(rtt, fr(1), 60, 71000, 0);
    act(rtt, EC_RTT_READ);
    TEST_CHECK_EQ(0, io->count[EC_RTT_COMPUTER]);

    /* a card without stamps */
    ec_rtt_set_caps(rtt, EC_RTT_CAN_COMPUTER);
    act(rtt, EC_RTT_READ);
    TEST_CHECK_EQ(EC_RTT_CAN_COMPUTER | EC_RTT_MEASURING, io->flags);

    /* bad action; no round trip */
    memset(io, 0, sizeof(*io));
    io->action = 7;
    TEST_CHECK_EQ(-EINVAL, ec_rtt_control(rtt, io));
    TEST_CHECK_EQ(-EOPNOTSUPP, ec_rtt_control(NULL, io));
    TEST_CHECK_EQ(-EOPNOTSUPP, ec_transport_roundtrip(NULL, io));

    ec_rtt_destroy(rtt);
    free(io);
    return test_done("test_rtt");
}
