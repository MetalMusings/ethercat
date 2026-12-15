/*****************************************************************************
 *
 *  Integration test: SDO transfers before activation are not paced by the
 *  idle send interval.
 *
 *  Before an application activates, the idle thread runs the state
 *  machines.  It paused the idle send interval (4 ms) after every round in
 *  which the master FSM was idle, even while a slave FSM was in the middle
 *  of a mailbox transfer that takes one step per round: an SDO download
 *  took four rounds, 16 ms.  ecat writes its settings with
 *  ecrt_master_sdo_download() at load, 21 of them on a four-slave bus:
 *  0.34 s of LinuxCNC's start, which has to fit within task's
 *  COMM_TIMEOUT (2026-12-15).
 *
 *  This test writes 20 SDOs to a simulated CoE slave before activation and
 *  checks that they take less than 4 ms each on average.
 *
 *  This file is part of the IgH EtherCAT Master.
 *
 *  The IgH EtherCAT Master is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License version 2, as
 *  published by the Free Software Foundation.
 *
 ****************************************************************************/

#include <string.h>
#include <time.h>
#include <unistd.h>

#include "transport_sim.h"

#include "test.h"

#define VENDOR_ID 0x00000E17
#define PRODUCT_CODE 0x51340002

#define N_SDOS 20
#define MAX_MEAN_MS 4.0

static const sim_slave_identity_t identities[1] = {
    { .vendor_id = VENDOR_ID, .product_code = PRODUCT_CODE,
      .revision_number = 1, .serial_number = 2, .alias = 0,
      .mbox_out_phys = 0x1000, .mbox_out_len = 128,
      .mbox_in_phys = 0x1080, .mbox_in_len = 128 },
};

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

int main(void)
{
    sim_bus_t *bus;
    ec_master_t *master;
    ec_master_info_t info;
    uint8_t buf[4];
    uint32_t abort_code;
    double t0, mean;
    int i, ok = 1;

    bus = sim_bus_create(1, identities);
    TEST_CHECK(bus != NULL);
    if (!bus) {
        return test_done("test_sim_sdo_pace");
    }
    EC_WRITE_U32(buf, 0);
    TEST_CHECK_EQ(0, sim_bus_od_set(bus, 0, 0x2000, 0, buf, 4));

    TEST_CHECK_EQ(0, ecrt_lib_init(NULL, NULL));
    master = ecrt_startup_master(0, sim_bus_transport(bus), NULL, 0, -1, -1);
    TEST_CHECK(master != NULL);
    if (!master) {
        goto out_cleanup;
    }

    /* the scan done, as an application waits for it */
    for (i = 0; i < 5000; i++) {
        if (ecrt_master(master, &info) == 0 && info.link_up
                && !info.scan_busy && info.slave_count == 1) {
            break;
        }
        usleep(1000);
    }
    TEST_CHECK_EQ(1, info.slave_count);
    /* one transfer first: the slave in PREOP, its mailbox ready */
    TEST_CHECK_EQ(0, ecrt_master_sdo_download(master, 0, 0x2000, 0, buf, 4,
                &abort_code));

    t0 = now_ms();
    for (i = 0; i < N_SDOS; i++) {
        EC_WRITE_U32(buf, i + 1);
        if (ecrt_master_sdo_download(master, 0, 0x2000, 0, buf, 4,
                    &abort_code) != 0) {
            ok = 0;
        }
    }
    mean = (now_ms() - t0) / N_SDOS;
    TEST_CHECK(ok);
    printf("test_sim_sdo_pace: %.2f ms a download (at most %.1f)\n",
            mean, MAX_MEAN_MS);
    TEST_CHECK(mean < MAX_MEAN_MS);

    ecrt_release_master(master);
out_cleanup:
    ecrt_lib_cleanup();
    sim_bus_destroy(bus);

    return test_done("test_sim_sdo_pace");
}
