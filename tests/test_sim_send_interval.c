/*****************************************************************************
 *
 *  Integration test: the application's send interval limits what the
 *  master adds to each cycle.
 *
 *  The master puts its own datagrams (mailbox transfers: SDO requests, the
 *  object dictionaries it reads by itself after start) into the cycle's
 *  frames up to what the send interval leaves room for on the wire.  The
 *  userspace master had no ecrt_master_set_send_interval(), so it always
 *  assumed the idle phase's 4 ms: at a servo period of 125 us it put the
 *  mailbox reads of four slaves (512 bytes each) into one cycle while it
 *  read their dictionaries, the frames came back after the next cycle had
 *  started, and the process data was lost in those cycles.
 *
 *  This test brings four CoE slaves with 512-byte mailboxes to OP with a
 *  send interval of 125 us, lets the automatic dictionary fetch run, and
 *  checks that no cycle sent more bytes than 125 us of wire time -- and that
 *  the dictionaries still arrive.  A second run with a send interval so
 *  short that a mailbox does not fit checks that the mailbox transfers
 *  still go, one per cycle.
 *
 *  This file is part of the IgH EtherCAT Master.
 *
 *  The IgH EtherCAT Master is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License version 2, as
 *  published by the Free Software Foundation.
 *
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "transport_sim.h"

#include "test.h"

#define SM2_PHYS 0x1100
#define SM3_PHYS 0x1400

#define VENDOR_ID 0x00000E17
#define PRODUCT_COE 0x51340007

#define NUM_SLAVES 4
#define MBOX_LEN 512

/** Objects preset on each slave, so that the fetch spans many cycles. */
#define EXTRA_OBJECTS 20
#define MIN_SDO_COUNT (EXTRA_OBJECTS + 2)

#define MAX_CYCLES 30000

/** 100 Mbit/s: 80 ns a byte. */
#define WIRE_BYTES(us) ((us) * 1000 / 80)

static sim_slave_identity_t identities[NUM_SLAVES];

static ec_pdo_entry_info_t out_entries[] = { { 0x7000, 0x01, 16 } };
static ec_pdo_entry_info_t in_entries[] = { { 0x6000, 0x01, 16 } };
static ec_pdo_info_t rx_pdos[] = { { 0x1600, 1, out_entries } };
static ec_pdo_info_t tx_pdos[] = { { 0x1A00, 1, in_entries } };

static ec_sync_info_t syncs[] = {
    { 2, EC_DIR_OUTPUT, 1, rx_pdos, EC_WD_ENABLE },
    { 3, EC_DIR_INPUT, 1, tx_pdos, EC_WD_DISABLE },
    { 0xff, EC_DIR_INVALID, 0, NULL, EC_WD_DEFAULT }
};

/** Run one bus cycle; the bytes it sent. */
static unsigned long cycle(sim_bus_t *bus, ec_master_t *master,
        ec_domain_t *domain)
{
    unsigned long before;

    ecrt_master_receive(master);
    ecrt_domain_process(domain);
    ecrt_domain_queue(domain);
    before = sim_bus_tx_bytes(bus);
    ecrt_master_send(master);
    usleep(1000);
    return sim_bus_tx_bytes(bus) - before;
}

/** Number of objects cached for slave \a pos, or 0. */
static unsigned int sdo_count(ec_master_t *master, uint16_t pos)
{
    ec_slave_info_t info;

    if (ecrt_master_get_slave(master, pos, &info) != 0) {
        return 0;
    }
    return info.sdo_count;
}

static unsigned int all_fetched(ec_master_t *master)
{
    unsigned int i;

    for (i = 0; i < NUM_SLAVES; i++) {
        if (sdo_count(master, i) < MIN_SDO_COUNT) {
            return 0;
        }
    }
    return 1;
}

/** Bring the bus up with \a interval_us and let the dictionaries be read;
 * the largest number of bytes one cycle sent while they were read, or 0 if
 * the bus did not come up or the dictionaries did not arrive. */
static unsigned long run(size_t interval_us)
{
    sim_bus_t *bus;
    ec_master_t *master;
    ec_domain_t *domain;
    ec_slave_config_t *sc;
    ec_slave_config_state_t sc_state;
    ec_master_state_t ms;
    unsigned int i, j, cycles, all_op;
    unsigned long bytes, most = 0, result = 0;
    uint8_t buf[4];
    uint8_t zero = 0;

    for (i = 0; i < NUM_SLAVES; i++) {
        identities[i].vendor_id = VENDOR_ID;
        identities[i].product_code = PRODUCT_COE;
        identities[i].revision_number = 1;
        identities[i].serial_number = 8100 + i;
        identities[i].sm2_phys = SM2_PHYS;
        identities[i].sm2_len = 8;
        identities[i].sm3_phys = SM3_PHYS;
        identities[i].sm3_len = 8;
        identities[i].mbox_out_phys = 0x1000;
        identities[i].mbox_out_len = MBOX_LEN;
        identities[i].mbox_in_phys = 0x1000 + MBOX_LEN;
        identities[i].mbox_in_len = MBOX_LEN;
    }

    bus = sim_bus_create(NUM_SLAVES, identities);
    TEST_CHECK(bus != NULL);
    if (!bus) {
        return 0;
    }
    for (i = 0; i < NUM_SLAVES; i++) {
        TEST_CHECK_EQ(0, sim_bus_od_set(bus, i, 0x1600, 0, &zero, 1));
        TEST_CHECK_EQ(0, sim_bus_od_set(bus, i, 0x1A00, 0, &zero, 1));
        for (j = 0; j < EXTRA_OBJECTS; j++) {
            memset(buf, (int) j, sizeof(buf));
            TEST_CHECK_EQ(0, sim_bus_od_set(bus, i,
                        (uint16_t) (0x2000 + j), 1, buf, sizeof(buf)));
        }
    }

    TEST_CHECK_EQ(0, ecrt_lib_init(NULL, NULL));
    master = ecrt_startup_master(0, sim_bus_transport(bus), NULL, 0, -1, -1);
    TEST_CHECK(master != NULL);
    if (!master) {
        goto out_cleanup;
    }

    domain = ecrt_master_create_domain(master);
    TEST_CHECK(domain != NULL);
    if (!domain) {
        goto out_release;
    }
    for (i = 0; i < NUM_SLAVES; i++) {
        sc = ecrt_master_slave_config(master, 0, (uint16_t) i, VENDOR_ID,
                PRODUCT_COE);
        TEST_CHECK(sc != NULL);
        if (!sc) {
            goto out_release;
        }
        TEST_CHECK_EQ(0, ecrt_slave_config_pdos(sc, EC_END, syncs));
        TEST_CHECK(ecrt_slave_config_reg_pdo_entry(sc, 0x7000, 0x01,
                    domain, NULL) >= 0);
        TEST_CHECK(ecrt_slave_config_reg_pdo_entry(sc, 0x6000, 0x01,
                    domain, NULL) >= 0);
    }

    TEST_CHECK_EQ(0, ecrt_master_set_send_interval(master, interval_us));
    TEST_CHECK_EQ(0, ecrt_master_activate(master));
    /* Applied at activation, while no thread of the master runs. */
    TEST_CHECK_EQ(-EBUSY, ecrt_master_set_send_interval(master, interval_us));

    for (cycles = 0; cycles < MAX_CYCLES; cycles++) {
        cycle(bus, master, domain);
        all_op = 1;
        for (i = 0; i < NUM_SLAVES; i++) {
            sc = ecrt_master_slave_config(master, 0, (uint16_t) i, VENDOR_ID,
                    PRODUCT_COE);
            ecrt_slave_config_state(sc, &sc_state);
            all_op = all_op && sc_state.operational;
        }
        ecrt_master_state(master, &ms);
        if (all_op && ms.al_states == 0x08) {
            break;
        }
    }
    TEST_CHECK(cycles < MAX_CYCLES);
    if (cycles == MAX_CYCLES) {
        goto out_release;
    }

    /* The dictionaries are read EC_WAIT_SDO_DICT after PREOP: every cycle
     * from OP until they have all arrived counts. */
    for (cycles = 0; cycles < MAX_CYCLES && !all_fetched(master); cycles++) {
        bytes = cycle(bus, master, domain);
        if (bytes > most) {
            most = bytes;
        }
    }
    TEST_CHECK(all_fetched(master));
    if (all_fetched(master)) {
        result = most;
    }

out_release:
    ecrt_release_master(master);
out_cleanup:
    ecrt_lib_cleanup();
    sim_bus_destroy(bus);
    return result;
}

int main(void)
{
    unsigned long most;

    TEST_CHECK_EQ(-EINVAL, ecrt_master_set_send_interval(NULL, 0));

    /* A servo period of 125 us: no cycle more than its wire time. */
    most = run(125);
    fprintf(stderr, "test_sim_send_interval: 125 us: at most %lu bytes in a"
            " cycle (wire time %u bytes)\n", most, WIRE_BYTES(125));
    TEST_CHECK(most > MBOX_LEN);
    TEST_CHECK(most <= WIRE_BYTES(125));

    /* 20 us: a mailbox (512 bytes) is more than the interval leaves room
     * for; it goes anyway, one a cycle, and the dictionaries arrive. */
    most = run(20);
    fprintf(stderr, "test_sim_send_interval: 20 us: at most %lu bytes in a"
            " cycle\n", most);
    TEST_CHECK(most > MBOX_LEN);
    TEST_CHECK(most < 2 * MBOX_LEN);

    return test_done("test_sim_send_interval");
}
