/*****************************************************************************
 *
 *  Copyright (C) 2026  Sascha Ittner <sascha.ittner@modusoft.de>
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
 * Tests for the /proc/interrupts scanner behind the platform-device IRQ
 * discovery fallback (SoC NICs like the Raspberry Pi's bcmgenet have no
 * PCI msi_irqs/irq sysfs attributes), ec_irq_set_affinity argument
 * validation, and saving and putting back the affinities and the
 * interrupt threads' priorities (against a fake /proc in a temporary
 * directory and fake scheduling calls).
 */

#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sched.h>

#include "irq_pin.h"
#include "test.h"

#define FIXTURE "test_irq_pin_fixture.txt"

/* A Raspberry-Pi-4-shaped /proc/interrupts: GIC rows named by OF node,
 * a second NIC named by interface, a shared row with comma-separated
 * actions, and the header/summary rows the parser must skip. Row 32 is
 * listed before row 31 so ascending insertion is exercised, and the
 * "eth1-rx-0" row guards full-token matching (an MSI-style name must
 * not be hit by "eth1"). */
static const char *fixture_content =
    "           CPU0       CPU1       CPU2       CPU3\n"
    "  9:       1234          0          0          0     GICv2  25 Level     vgic\n"
    " 32:        543          0          0          0     GICv2 190 Level     fd580000.ethernet\n"
    " 31:      99999          0          0          0     GICv2 189 Level     fd580000.ethernet\n"
    " 38:         77          0          0          0     GICv2  66 Level     eth1\n"
    " 40:         12          0          0          0     GICv2  70 Level     eth1-rx-0\n"
    " 45:          5          0          0          0     GICv2  90 Level     mmc0, mmc1\n"
    "IPI0:        12         13         14         15     Rescheduling interrupts\n"
    "Err:          0\n";

static char proc_dir[64];

static void put_mask(int irq, const char *text)
{
    char path[160];
    FILE *f;

    snprintf(path, sizeof(path), "%s/irq/%d", proc_dir, irq);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/irq/%d/smp_affinity", proc_dir, irq);
    f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

/* The first line of the fake smp_affinity file. A regular file is not
 * truncated by a write as /proc's is, so put_mask() clears it first in
 * the checks that need it. */
static const char *get_mask(int irq)
{
    static char buf[EC_IRQ_MASK_LEN];
    char path[160];
    FILE *f;

    buf[0] = '\0';
    snprintf(path, sizeof(path), "%s/irq/%d/smp_affinity", proc_dir, irq);
    f = fopen(path, "r");
    if (f) {
        if (!fgets(buf, sizeof(buf), f)) {
            buf[0] = '\0';
        }
        fclose(f);
    }
    buf[strcspn(buf, "\n")] = '\0';
    return buf;
}

/* Fake scheduling: a table of pid -> policy/priority. */
#define FAKE_PIDS 16
static int fake_pid[FAKE_PIDS], fake_policy[FAKE_PIDS], fake_prio[FAKE_PIDS];
static int fake_n, fake_fail_set, fake_fail_get, fake_sets;

static int fake_find(int pid)
{
    for (int i = 0; i < fake_n; i++) {
        if (fake_pid[i] == pid) {
            return i;
        }
    }
    return -1;
}

static int fake_get(int pid, int *policy, int *priority)
{
    int i = fake_find(pid);
    if (i < 0 || pid == fake_fail_get) {
        return -ESRCH;
    }
    *policy = fake_policy[i];
    *priority = fake_prio[i];
    return 0;
}

static int fake_set(int pid, int policy, int priority)
{
    int i = fake_find(pid);
    if (i < 0 || pid == fake_fail_set) {
        return -EPERM;
    }
    fake_policy[i] = policy;
    fake_prio[i] = priority;
    fake_sets++;
    return 0;
}

static void fake_thread(int pid, const char *comm, int policy, int prio)
{
    char path[160];
    FILE *f;

    snprintf(path, sizeof(path), "%s/%d", proc_dir, pid);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%d/comm", proc_dir, pid);
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "%s\n", comm);
        fclose(f);
    }
    if (fake_find(pid) < 0 && fake_n < FAKE_PIDS) {
        fake_pid[fake_n++] = pid;
    }
    fake_policy[fake_find(pid)] = policy;
    fake_prio[fake_find(pid)] = prio;
}

static int prio_of(int pid)
{
    int i = fake_find(pid);
    return i < 0 ? -1 : fake_prio[i];
}

static void test_threads(void)
{
    static ec_irq_set_t set;
    char path[160];
    int found;

    snprintf(proc_dir, sizeof(proc_dir), "/tmp/test_irq_pin.XXXXXX");
    if (!mkdtemp(proc_dir)) {
        TEST_CHECK(0);
        return;
    }
    ec_irq_set_proc_root(proc_dir);
    ec_irq_set_sched_ops(fake_get, fake_set);
    fake_n = fake_fail_set = fake_fail_get = fake_sets = 0;

    /* igc's five vectors; threads as PREEMPT_RT names them (comm is cut
     * at 15 characters), and others beside them. */
    memset(&set, 0, sizeof(set));
    set.count = 5;
    for (int i = 0; i < 5; i++) {
        set.irq[i] = 133 + i;
    }
    fake_thread(3447, "irq/133-enp2s0", SCHED_FIFO, 50);
    fake_thread(3448, "irq/134-enp2s0-", SCHED_FIFO, 50);
    fake_thread(3449, "irq/135-enp2s0-", SCHED_FIFO, 50);
    fake_thread(3450, "irq/136-s-enp2s", SCHED_FIFO, 51); /* a second thread */
    fake_thread(3451, "irq/13-acpi", SCHED_FIFO, 50);     /* prefix of 133 */
    fake_thread(3452, "irq/1340-other", SCHED_FIFO, 50);
    fake_thread(900, "irq/18-eno1", SCHED_FIFO, 50);
    fake_thread(901, "napi/enp2s0-8", SCHED_OTHER, 0);
    snprintf(path, sizeof(path), "%s/self", proc_dir);
    mkdir(path, 0755);

    TEST_CHECK_EQ(-EINVAL, ec_irq_raise_threads(&set, 0, &found));
    TEST_CHECK_EQ(-EINVAL, ec_irq_raise_threads(&set, 100, &found));
    TEST_CHECK_EQ(0, ec_irq_restore_threads(&set));   /* nothing raised */

    /* The card's four threads, and only those. */
    TEST_CHECK_EQ(4, ec_irq_raise_threads(&set, 99, &found));
    TEST_CHECK_EQ(4, found);
    TEST_CHECK_EQ(99, prio_of(3447));
    TEST_CHECK_EQ(99, prio_of(3448));
    TEST_CHECK_EQ(99, prio_of(3449));
    TEST_CHECK_EQ(99, prio_of(3450));
    TEST_CHECK_EQ(50, prio_of(3451));
    TEST_CHECK_EQ(50, prio_of(3452));
    TEST_CHECK_EQ(50, prio_of(900));
    TEST_CHECK_EQ(0, prio_of(901));

    /* A second raise keeps the first record. */
    TEST_CHECK_EQ(4, ec_irq_raise_threads(&set, 98, &found));
    TEST_CHECK_EQ(98, prio_of(3447));

    /* A thread gone and its pid reused by another: left alone. */
    fake_thread(3449, "kworker/3:1", SCHED_OTHER, 0);

    /* Back as they were before the first raise. */
    TEST_CHECK_EQ(3, ec_irq_restore_threads(&set));
    TEST_CHECK_EQ(50, prio_of(3447));
    TEST_CHECK_EQ(50, prio_of(3448));
    TEST_CHECK_EQ(51, prio_of(3450));
    TEST_CHECK_EQ(0, prio_of(3449));
    TEST_CHECK_EQ(SCHED_OTHER, fake_policy[fake_find(3449)]);

    /* The record is dropped: a second restore does nothing. */
    fake_sets = 0;
    TEST_CHECK_EQ(0, ec_irq_restore_threads(&set));
    TEST_CHECK_EQ(0, fake_sets);

    /* One refused: the others still raised; its old value not needed. */
    fake_fail_set = 3448;
    TEST_CHECK_EQ(2, ec_irq_raise_threads(&set, 99, &found));
    TEST_CHECK_EQ(3, found);   /* 3449 is a kworker now */
    TEST_CHECK_EQ(50, prio_of(3448));
    fake_fail_set = 0;
    TEST_CHECK_EQ(2, ec_irq_restore_threads(&set));
    TEST_CHECK_EQ(50, prio_of(3447));

    /* Its old value unreadable: not changed (nothing to go back to). */
    fake_fail_get = 3447;
    TEST_CHECK_EQ(2, ec_irq_raise_threads(&set, 99, &found));
    TEST_CHECK_EQ(50, prio_of(3447));
    fake_fail_get = 0;
    TEST_CHECK_EQ(2, ec_irq_restore_threads(&set));

    /* All refused: the error, and nothing recorded. */
    memset(&set, 0, sizeof(set));
    set.count = 1;
    set.irq[0] = 18;
    fake_fail_set = 900;
    TEST_CHECK_EQ(-EPERM, ec_irq_raise_threads(&set, 99, &found));
    TEST_CHECK_EQ(1, found);
    TEST_CHECK_EQ(0, ec_irq_restore_threads(&set));
    fake_fail_set = 0;

    /* No threads (not PREEMPT_RT): nothing found, nothing set. */
    set.irq[0] = 140;
    TEST_CHECK_EQ(0, ec_irq_raise_threads(&set, 99, &found));
    TEST_CHECK_EQ(0, found);

    /* The restore cannot write: the error. */
    set.irq[0] = 18;
    TEST_CHECK_EQ(1, ec_irq_raise_threads(&set, 99, &found));
    fake_fail_set = 900;
    TEST_CHECK_EQ(-EPERM, ec_irq_restore_threads(&set));
    fake_fail_set = 0;

    ec_irq_set_sched_ops(NULL, NULL);
    ec_irq_set_proc_root(NULL);
    snprintf(path, sizeof(path), "rm -rf '%s'", proc_dir);
    TEST_CHECK_EQ(0, system(path));
}

static void test_restore(void)
{
    static ec_irq_set_t set;
    char path[160];

    snprintf(proc_dir, sizeof(proc_dir), "/tmp/test_irq_pin.XXXXXX");
    if (!mkdtemp(proc_dir)) {
        TEST_CHECK(0);
        return;
    }
    snprintf(path, sizeof(path), "%s/irq", proc_dir);
    mkdir(path, 0755);
    ec_irq_set_proc_root(proc_dir);

    /* igc-like: five vectors on CPUs 0-2 (irqaffinity=0-2), one of them
     * (137) with no affinity file at all. */
    memset(&set, 0, sizeof(set));
    set.count = 5;
    for (int i = 0; i < 5; i++) {
        set.irq[i] = 133 + i;
        if (133 + i != 137) {
            put_mask(133 + i, "7\n");
        }
    }

    /* Nothing pinned yet: nothing to put back. */
    TEST_CHECK_EQ(0, ec_irq_restore_affinity(&set));
    TEST_CHECK_EQ(0, strcmp(get_mask(133), "7"));

    /* Pinned to CPU 3: four of five written, the old masks kept. */
    TEST_CHECK_EQ(4, ec_irq_set_affinity(&set, 3));
    TEST_CHECK_EQ(0, strcmp(get_mask(133), "8"));
    TEST_CHECK_EQ(0, strcmp(get_mask(136), "8"));

    /* A second pinning keeps the first record, not our own mask. */
    TEST_CHECK_EQ(4, ec_irq_set_affinity(&set, 2));
    TEST_CHECK_EQ(0, strcmp(get_mask(134), "4"));

    /* Put back: the masks from before the first pinning. */
    TEST_CHECK_EQ(4, ec_irq_restore_affinity(&set));
    for (int i = 133; i <= 136; i++) {
        TEST_CHECK_EQ(0, strcmp(get_mask(i), "7"));
    }

    /* The record is dropped: a second restore writes nothing. */
    put_mask(133, "8\n");
    TEST_CHECK_EQ(0, ec_irq_restore_affinity(&set));
    TEST_CHECK_EQ(0, strcmp(get_mask(133), "8"));

    /* Saved but none writable any more: the error. */
    TEST_CHECK_EQ(4, ec_irq_set_affinity(&set, 3));
    snprintf(path, sizeof(path), "rm -rf '%s'/irq/13[3-6]", proc_dir);
    TEST_CHECK_EQ(0, system(path));
    TEST_CHECK_EQ(-ENOENT, ec_irq_restore_affinity(&set));

    ec_irq_set_proc_root(NULL);
    snprintf(path, sizeof(path), "rm -rf '%s'", proc_dir);
    TEST_CHECK_EQ(0, system(path));
}

int main(void)
{
    static ec_irq_set_t set;
    FILE *f;

    f = fopen(FIXTURE, "w");
    if (!f) {
        fprintf(stderr, "cannot write fixture\n");
        return 1;
    }
    fputs(fixture_content, f);
    fclose(f);

    /* OF-node name: both GIC rows, ascending despite file order. */
    set.count = 0;
    TEST_CHECK_EQ(2, ec_irq_scan_proc_interrupts(FIXTURE,
        "fd580000.ethernet", "eth0", &set));
    TEST_CHECK_EQ(2, set.count);
    TEST_CHECK_EQ(31, set.irq[0]);
    TEST_CHECK_EQ(32, set.irq[1]);

    /* Interface name alone; the MSI-style "eth1-rx-0" row must NOT
     * match "eth1" (full-token comparison). */
    set.count = 0;
    TEST_CHECK_EQ(1, ec_irq_scan_proc_interrupts(FIXTURE, NULL, "eth1", &set));
    TEST_CHECK_EQ(38, set.irq[0]);

    /* Shared interrupt: the comma-separated second action matches. */
    set.count = 0;
    TEST_CHECK_EQ(1, ec_irq_scan_proc_interrupts(FIXTURE, "mmc1", NULL, &set));
    TEST_CHECK_EQ(45, set.irq[0]);

    /* Both names naming the same rows adds each IRQ once. */
    set.count = 0;
    TEST_CHECK_EQ(2, ec_irq_scan_proc_interrupts(FIXTURE,
        "fd580000.ethernet", "fd580000.ethernet", &set));

    /* No match: -1, set untouched. */
    set.count = 0;
    TEST_CHECK_EQ(-1, ec_irq_scan_proc_interrupts(FIXTURE,
        "enp3s0", "wlan0", &set));
    TEST_CHECK_EQ(0, set.count);

    /* Unreadable file / both names NULL: -1. */
    TEST_CHECK_EQ(-1, ec_irq_scan_proc_interrupts(
        "test_irq_pin_no_such_file", "eth0", NULL, &set));
    TEST_CHECK_EQ(-1, ec_irq_scan_proc_interrupts(FIXTURE, NULL, NULL, &set));

    /* Appends to a pre-populated set (the discover flow starts empty,
     * but the contract is append). */
    set.count = 1;
    set.irq[0] = 7;
    TEST_CHECK_EQ(1, ec_irq_scan_proc_interrupts(FIXTURE, NULL, "eth1", &set));
    TEST_CHECK_EQ(2, set.count);
    TEST_CHECK_EQ(7, set.irq[0]);
    TEST_CHECK_EQ(38, set.irq[1]);

    /* ec_irq_set_affinity argument validation (the pinning itself needs
     * a real /proc/irq and root). */
    set.count = 0;
    TEST_CHECK_EQ(-EINVAL, ec_irq_set_affinity(&set, 3));
    set.count = 1;
    set.irq[0] = 31;
    TEST_CHECK_EQ(-EINVAL, ec_irq_set_affinity(NULL, 3));
    TEST_CHECK_EQ(-EINVAL, ec_irq_set_affinity(&set, -1));
    TEST_CHECK_EQ(-EINVAL, ec_irq_set_affinity(&set, 64));

    unlink(FIXTURE);

    test_restore();
    test_threads();

    return test_done("test_irq_pin");
}
