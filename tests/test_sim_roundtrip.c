/*****************************************************************************
 *
 *  Integration test: the frame round trip (EC_CMD_ROUNDTRIP) on the
 *  simulated bus.
 *
 *  The simulated card answers after the reply delay (the computer time)
 *  and stamps a wire time of its own. In OP every frame sent while
 *  measuring is counted once in each histogram; lost frames are sent and
 *  never answered; after a stop nothing more is counted.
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
#include <unistd.h>

#include "transport_sim.h"
#include "rtt.h"
#include "ec_ioctl_data.h"

#include "test.h"

#define SM2_PHYS 0x1100
#define SM3_PHYS 0x1400
#define VENDOR_ID 0x00000E17
#define PRODUCT_CODE 0x51340004
#define MAX_CYCLES 15000

static const sim_slave_identity_t identities[1] = {
    { .vendor_id = VENDOR_ID, .product_code = PRODUCT_CODE,
      .revision_number = 1, .serial_number = 5002, .alias = 0,
      .sm2_phys = SM2_PHYS, .sm2_len = 8,
      .sm3_phys = SM3_PHYS, .sm3_len = 8 },
};

static ec_pdo_entry_info_t out_entries[] = { { 0x7000, 0x01, 16 } };
static ec_pdo_entry_info_t in_entries[] = { { 0x6000, 0x01, 16 } };
static ec_pdo_info_t rx_pdos[] = { { 0x1600, 1, out_entries } };
static ec_pdo_info_t tx_pdos[] = { { 0x1A00, 1, in_entries } };
static ec_sync_info_t syncs[] = {
    { 2, EC_DIR_OUTPUT, 1, rx_pdos, EC_WD_ENABLE },
    { 3, EC_DIR_INPUT, 1, tx_pdos, EC_WD_DISABLE },
    { 0xff, EC_DIR_INVALID, 0, NULL, EC_WD_DEFAULT }
};

static void cycle(ec_master_t *master, ec_domain_t *domain)
{
    ecrt_master_receive(master);
    ecrt_domain_process(domain);
    ecrt_domain_queue(domain);
    ecrt_master_send(master);
    usleep(1000);
}

static ec_ioctl_rtt_t *io;

static int act(sim_bus_t *bus, uint32_t action)
{
    memset(io, 0, sizeof(*io));
    io->action = action;
    return ec_transport_roundtrip(sim_bus_transport(bus), io);
}

static uint64_t sum_bins(int w, unsigned int from, unsigned int to)
{
    uint64_t n = 0;
    unsigned int i;

    for (i = from; i < to && i < EC_RTT_BINS; i++) {
        n += io->hist[w][i];
    }
    return n;
}

int main(void)
{
    sim_bus_t *bus = sim_bus_create(1, identities);
    ec_master_t *master;
    ec_domain_t *domain;
    ec_slave_config_t *sc;
    ec_slave_config_state_t sc_state;
    ec_domain_state_t dstate;
    unsigned int cycles;
    uint64_t sent, counted;
    int reached = 0;

    io = calloc(1, sizeof(*io));
    TEST_CHECK(bus != NULL && io != NULL);
    if (!bus || !io) {
        return test_done("test_sim_roundtrip");
    }
    TEST_CHECK_EQ(0, ecrt_lib_init(NULL, NULL));
    master = ecrt_startup_master(0, sim_bus_transport(bus), NULL, 0, -1, -1);
    TEST_CHECK(master != NULL);
    if (!master) {
        goto out_cleanup;
    }

    domain = ecrt_master_create_domain(master);
    sc = ecrt_master_slave_config(master, 0, 0, VENDOR_ID, PRODUCT_CODE);
    TEST_CHECK(domain != NULL && sc != NULL);
    if (!domain || !sc) {
        goto out_release;
    }
    TEST_CHECK_EQ(0, ecrt_slave_config_pdos(sc, EC_END, syncs));
    TEST_CHECK(ecrt_slave_config_reg_pdo_entry(sc, 0x7000, 0x01, domain, NULL) >= 0);
    TEST_CHECK_EQ(0, ecrt_master_activate(master));

    for (cycles = 0; cycles < MAX_CYCLES && reached < 50; cycles++) {
        cycle(master, domain);
        ecrt_slave_config_state(sc, &sc_state);
        ecrt_domain_state(domain, &dstate);
        reached = sc_state.operational && dstate.wc_state == EC_WC_COMPLETE ? reached + 1 : 0;
    }
    TEST_CHECK(reached >= 50);

    /* not started: both times available, nothing measured */
    TEST_CHECK_EQ(0, act(bus, EC_RTT_READ));
    TEST_CHECK_EQ(EC_RTT_CAN_COMPUTER | EC_RTT_CAN_WIRE, io->flags);
    TEST_CHECK_EQ(0, io->sent);

    /* answers 300 us after sending, a wire time of 40 us; the cycle
     * (1 ms) is longer, so every answer is in before the next receive */
    sim_bus_set_reply_delay(bus, 300);
    sim_bus_set_wire_time(bus, 40);
    TEST_CHECK_EQ(0, act(bus, EC_RTT_START));
    for (cycles = 0; cycles < 300; cycles++) {
        cycle(master, domain);
    }
    ecrt_master_receive(master);
    TEST_CHECK_EQ(0, act(bus, EC_RTT_READ));
    TEST_CHECK(io->flags & EC_RTT_MEASURING);
    TEST_CHECK(io->sent >= 300);
    /* every frame answered, the one just sent excepted */
    TEST_CHECK(io->count[EC_RTT_COMPUTER] + 2 >= io->sent);
    TEST_CHECK_EQ(io->count[EC_RTT_COMPUTER], io->count[EC_RTT_WIRE]);
    TEST_CHECK(io->min_ns[EC_RTT_COMPUTER] >= 300000);
    TEST_CHECK_EQ(0, sum_bins(EC_RTT_COMPUTER, 0, 300));
    TEST_CHECK_EQ(io->count[EC_RTT_WIRE], io->hist[EC_RTT_WIRE][40]);
    TEST_CHECK_EQ(40000, io->min_ns[EC_RTT_WIRE]);
    TEST_CHECK_EQ(40000, io->max_ns[EC_RTT_WIRE]);
    TEST_CHECK(io->elapsed_ns >= 300000000ULL);

    /* three frames lost: sent, never answered */
    sent = io->sent;
    counted = io->count[EC_RTT_COMPUTER];
    sim_bus_lose_frames(bus, 3);
    for (cycles = 0; cycles < 100; cycles++) {
        cycle(master, domain);
    }
    ecrt_master_receive(master);
    TEST_CHECK_EQ(0, act(bus, EC_RTT_STOP));
    TEST_CHECK(!(io->flags & EC_RTT_MEASURING));
    TEST_CHECK(io->sent >= sent + 100);
    TEST_CHECK(io->sent - io->count[EC_RTT_COMPUTER] >= 3
            + (sent - counted) - 2);
    TEST_CHECK(io->sent - io->count[EC_RTT_COMPUTER] <= 3 + 2);

    /* stopped: nothing more counted */
    sent = io->sent;
    counted = io->count[EC_RTT_COMPUTER];
    for (cycles = 0; cycles < 50; cycles++) {
        cycle(master, domain);
    }
    TEST_CHECK_EQ(0, act(bus, EC_RTT_READ));
    TEST_CHECK_EQ(sent, io->sent);
    TEST_CHECK_EQ(counted, io->count[EC_RTT_COMPUTER]);

out_release:
    ecrt_release_master(master);
out_cleanup:
    ecrt_lib_cleanup();
    sim_bus_destroy(bus);
    free(io);
    return test_done("test_sim_roundtrip");
}
