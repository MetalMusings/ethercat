/******************************************************************************
 *
 *  Copyright (C) 2026  Sascha Ittner <sascha.ittner@modusoft.de>
 *
 *  This file is part of the IgH EtherCAT Master.
 *
 *  The IgH EtherCAT Master is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License version 2, as
 *  published by the Free Software Foundation.
 *
 *  The IgH EtherCAT Master is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General
 *  Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with the IgH EtherCAT Master; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 *
 *****************************************************************************/

/**
 * \file
 * NIC IRQ affinity pinning helpers for transport implementations.
 *
 * In EtherCAT's request-response cycle, the RT thread sends a frame and then
 * waits for the slaves' response (which arrives as a NIC IRQ -> NAPI softirq
 * -> socket/AF_XDP RX ring).  If the IRQ is handled on a different CPU than
 * the RT thread, the received frame data must be transferred across cores via
 * the cache-coherence protocol, adding 40-80 ns of latency and jitter per
 * cycle.
 *
 * By pinning the NIC IRQs to the same CPU that calls ecrt_master_receive(),
 * the NAPI poll fills the RX ring in the local L1/L2 cache, and the RT thread
 * consumes it immediately -- achieving phase-locked, cache-local I/O with
 * minimal and deterministic wakeup latency.
 *
 * ALL of the interface's MSI-X vectors are pinned, not just one: the mapping
 * from vector to queue is driver-specific (on igb the lowest-numbered vector
 * is the link/misc interrupt and carries no traffic; e1000e splits rx/tx;
 * others differ), so picking a single "queue 0" vector reliably would need
 * per-driver knowledge.  On a dedicated EtherCAT NIC the non-traffic vectors
 * are near-silent, so pinning all of them is harmless and driver-agnostic.
 *
 * This is only beneficial for dedicated, isolated NICs used exclusively for
 * EtherCAT fieldbus traffic (not for general-purpose networking).
 */

#ifndef __EC_TRANSPORT_IRQ_PIN_H__
#define __EC_TRANSPORT_IRQ_PIN_H__

/** Maximum number of MSI-X vectors tracked per interface. */
#define EC_IRQ_MAX_VECTORS 64

/** Room for one /proc/irq/$irq/smp_affinity mask (1024 CPUs: 32 words). */
#define EC_IRQ_MASK_LEN 296

/** Most interrupt threads recorded per interface (some IRQs have two). */
#define EC_IRQ_MAX_THREADS (2 * EC_IRQ_MAX_VECTORS)

/**
 * One interrupt thread (PREEMPT_RT: irq/<n>-<name>) as it was before
 * ec_irq_raise_threads().
 */
typedef struct {
    int pid;
    int policy;
    int priority;
    char comm[32];                 /**< Its name then: a pid reused since is
                                        left alone. */
} ec_irq_thread_t;

/**
 * Set of IRQ numbers belonging to one network interface.
 */
typedef struct {
    int count;                     /**< Number of valid entries in irq[]. */
    int irq[EC_IRQ_MAX_VECTORS];   /**< IRQ numbers, ascending. */
    int saved;                     /**< mask[] holds the affinities read
                                        before the first pinning. */
    char mask[EC_IRQ_MAX_VECTORS][EC_IRQ_MASK_LEN]; /**< Saved masks;
                                        "" = could not be read. */
    int threads_saved;             /**< thread[] holds the threads as they
                                        were before the first raise. */
    int thread_count;              /**< Valid entries in thread[]. */
    ec_irq_thread_t thread[EC_IRQ_MAX_THREADS];
} ec_irq_set_t;

/**
 * Discover all IRQ numbers for a network interface.
 *
 * Collects every MSI-X/MSI vector from
 * /sys/class/net/$iface/device/msi_irqs/, falling back to the legacy
 * IRQ from /sys/class/net/$iface/device/irq, falling back to a
 * /proc/interrupts scan for non-PCI platform devices (SoC NICs like
 * bcmgenet on the Raspberry Pi, whose sysfs device node has neither
 * attribute) -- matching the action name against the device's OF node
 * name and the interface name.  Interfaces with more than
 * EC_IRQ_MAX_VECTORS vectors are truncated (irrelevant for the dedicated
 * NICs this is meant for).
 *
 * \param iface  Network interface name (e.g. "eth0").
 * \param set    Filled with the discovered IRQ numbers.
 * \return Number of IRQs discovered (> 0) on success, -1 on failure.
 */
int ec_irq_discover(const char *iface, ec_irq_set_t *set);

/**
 * Scan a /proc/interrupts-format file for IRQs whose action name matches.
 *
 * Considers only rows introduced by an IRQ number ("31: ..."), and
 * compares every whitespace/comma-separated token of the row against the
 * two names -- full-token equality, so "eth0" does not match an MSI
 * vector's "eth0-rx-0" (those are found via sysfs by the PCI paths).
 * Matches are inserted into *set ascending, without duplicates, appending
 * to whatever the set already holds.
 *
 * Split out of ec_irq_discover() (which passes "/proc/interrupts") so the
 * format parsing is testable against fixture files.
 *
 * \param path    File to scan, normally "/proc/interrupts".
 * \param name_a  First action name to match (e.g. the device's OF node
 *                name, "fd580000.ethernet"); may be NULL.
 * \param name_b  Second action name to match (e.g. the interface name);
 *                may be NULL.
 * \param set     Matching IRQs are added here.
 * \return Number of IRQs added (> 0) on success, -1 when the file cannot
 *         be read, no row matched, or both names are NULL.
 */
int ec_irq_scan_proc_interrupts(const char *path, const char *name_a,
                                const char *name_b, ec_irq_set_t *set);

/**
 * Set the CPU affinity for all IRQs in a set.
 *
 * The first call saves each IRQ's affinity as it was (see
 * ec_irq_restore_affinity()); later calls keep that first record.
 * Writes the CPU mask to /proc/irq/$irq/smp_affinity for each entry.
 * Failures on individual vectors are skipped (some vectors may not be
 * retargetable); success means at least one vector was pinned.
 *
 * \param set  IRQ set from ec_irq_discover().
 * \param cpu  Target CPU number (0-based, max 63).
 * \return Number of IRQs successfully pinned (> 0) on success,
 *         negative errno if the arguments are invalid or no IRQ could
 *         be pinned.
 */
int ec_irq_set_affinity(ec_irq_set_t *set, int cpu);

/**
 * Put back the affinities saved by the first ec_irq_set_affinity().
 *
 * Does nothing when nothing was pinned. The record is dropped either way,
 * so a second call does nothing.
 *
 * \param set  IRQ set given to ec_irq_set_affinity().
 * \return Number of IRQs put back (0 when nothing was saved), or the
 *         first negative errno when none could be written.
 */
int ec_irq_restore_affinity(ec_irq_set_t *set);

/**
 * The SCHED_FIFO priority for the interrupt threads of pinned NICs
 * (ecrt_lib_set_irq_thread_priority()); 0 = leave them.
 */
void ec_irq_set_thread_priority(int priority);
int ec_irq_get_thread_priority(void);

/**
 * Give the interrupt threads of a set's IRQs the SCHED_FIFO priority.
 *
 * On PREEMPT_RT every interrupt runs in a kernel thread irq/<n>-<name> at
 * SCHED_FIFO 50. With the IRQs pinned to the cyclic thread's CPU, a
 * higher-priority cyclic thread delays the frame's reception until it is
 * done; above it, the interrupt is handled at once.
 *
 * The first call records each thread as it was (ec_irq_restore_threads());
 * later calls keep that record.
 *
 * \param set       IRQ set from ec_irq_discover().
 * \param priority  SCHED_FIFO priority, 1..99.
 * \param found     Set to the number of threads found (may be NULL).
 * \return Number of threads set; 0 when none were found (no PREEMPT_RT,
 *         or the driver asks for none); the first negative errno when
 *         none could be set.
 */
int ec_irq_raise_threads(ec_irq_set_t *set, int priority, int *found);

/**
 * Put the threads recorded by the first ec_irq_raise_threads() back at
 * their policy and priority, those that still have the name they had.
 * The record is dropped either way.
 *
 * \return Number put back (0 when nothing was recorded), or the first
 *         negative errno when none could be.
 */
int ec_irq_restore_threads(ec_irq_set_t *set);

/** Reads / sets a thread's scheduling (tests replace them). */
typedef int (*ec_irq_getsched_fn)(int pid, int *policy, int *priority);
typedef int (*ec_irq_setsched_fn)(int pid, int policy, int priority);

/**
 * Use other scheduling functions in place of sched_getscheduler() /
 * sched_setscheduler() (tests). NULL = the real ones.
 */
void ec_irq_set_sched_ops(ec_irq_getsched_fn get, ec_irq_setsched_fn set);

/**
 * Use another directory in place of /proc for the affinity files (tests).
 *
 * \param root  Directory holding irq/$irq/smp_affinity and the threads'
 *              <pid>/comm; NULL = /proc.
 */
void ec_irq_set_proc_root(const char *root);

#endif /* __EC_TRANSPORT_IRQ_PIN_H__ */
