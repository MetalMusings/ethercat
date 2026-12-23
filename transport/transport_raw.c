/******************************************************************************
 *
 *  Copyright (C) 2006-2024  Florian Pose, Ingenieurgemeinschaft IgH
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
 * Raw socket transport implementation using AF_PACKET.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <net/ethernet.h>
#include <linux/if_packet.h>
#include <linux/net_tstamp.h>
#include <linux/errqueue.h>
#include <linux/sockios.h>
#include <arpa/inet.h>
#include <time.h>

#include "ectp.h"
/* after the network headers: pal.h pulls linux/if.h */
#include "pal.h"
#include "irq_pin.h"
#include "coalesce.h"
#include "rtt.h"
#include "../master/ec_ioctl_data.h"

#ifndef SCM_TIMESTAMPING
#define SCM_TIMESTAMPING SO_TIMESTAMPING
#endif

/****************************************************************************/

/** Private data for raw socket transport */
typedef struct {
    int socket_fd;                     /**< AF_PACKET socket */
    int if_index;                      /**< Interface index */
    struct sockaddr_ll socket_addr;    /**< Socket address for sending */
    uint8_t mac_addr[6];               /**< Interface MAC address */
    ec_irq_set_t irqs;                 /**< Cached NIC IRQs (count 0 = not discovered) */
    ec_coalesce_t coalesce;            /**< The card's coalescing before open */
    int card_stamps;                   /**< The card stamps frames (wire time). */
} ec_transport_raw_t;

/****************************************************************************/

/**
 * Prepare the frame round trip (rtt.h).
 *
 * Everything that changes the card or the kernel is done here, once, before
 * the bus runs: switching the card's own time stamping loses a frame on igc
 * (measured), and switching the kernel's receive stamps turns a global
 * static key, which patches code on every CPU. A measurement then only
 * asks for a card stamp per sent frame (a control message of sendmsg()) and
 * reads the stamps: nothing is switched when it starts or stops.
 *
 * Best effort: without card stamps there is only the computer time; without
 * SO_TIMESTAMPING (very old kernel) no round trip at all.
 */
static void raw_rtt_open(ec_transport_t *transport, ec_transport_raw_t *raw,
        const char *interface)
{
    struct hwtstamp_config hw;
    struct ifreq ifr;
    unsigned int caps = EC_RTT_CAN_COMPUTER;
    int flags;

    memset(&hw, 0, sizeof(hw));
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, interface, IFNAMSIZ - 1);
    ifr.ifr_data = (void *) &hw;
    /* Leave a card that stamps already as it is (another program may
     * have set it): switching would lose a frame. */
    if (ioctl(raw->socket_fd, SIOCGHWTSTAMP, &ifr) == 0
            && hw.tx_type == HWTSTAMP_TX_ON
            && hw.rx_filter == HWTSTAMP_FILTER_ALL) {
        raw->card_stamps = 1;
    } else {
        memset(&hw, 0, sizeof(hw));
        hw.tx_type = HWTSTAMP_TX_ON;
        hw.rx_filter = HWTSTAMP_FILTER_ALL;
        ifr.ifr_data = (void *) &hw;
        raw->card_stamps = ioctl(raw->socket_fd, SIOCSHWTSTAMP, &ifr) == 0
            && hw.tx_type == HWTSTAMP_TX_ON
            && hw.rx_filter == HWTSTAMP_FILTER_ALL;
    }

    flags = SOF_TIMESTAMPING_RX_SOFTWARE | SOF_TIMESTAMPING_SOFTWARE;
    if (raw->card_stamps) {
        flags |= SOF_TIMESTAMPING_RX_HARDWARE | SOF_TIMESTAMPING_RAW_HARDWARE;
        caps |= EC_RTT_CAN_WIRE;
    }
    if (setsockopt(raw->socket_fd, SOL_SOCKET, SO_TIMESTAMPING,
                &flags, sizeof(flags)) < 0) {
        EC_WARN("raw: no frame time stamps on %s: %s\n",
                interface, strerror(errno));
        return;
    }
    transport->rtt = ec_rtt_create(caps);
    EC_INFO("raw: frame round trip on %s: computer time%s\n", interface,
            raw->card_stamps ? " and the card's wire time" : "");
}

static uint64_t ts_ns(const struct timespec *ts) ECRT_RT_ATTR;
static uint64_t ts_ns(const struct timespec *ts)
{
    return (uint64_t) ts->tv_sec * 1000000000ULL + (uint64_t) ts->tv_nsec;
}

/** The stamps of a received message: [0] kernel, [2] card (0 if none). */
/* TRUSTED: CMSG_NXTHDR() is glibc's __cmsg_nxthdr(), pointer arithmetic
 * within the message's control buffer (no allocation, no lock, no system
 * call); the function-effects analysis cannot see that. */
static void raw_stamps(struct msghdr *msg, uint64_t *sw, uint64_t *hw)
        ECRT_RT_ATTR;
ECRT_RT_TRUSTED_BEGIN
static void raw_stamps(struct msghdr *msg, uint64_t *sw, uint64_t *hw)
{
    struct cmsghdr *c;

    *sw = 0;
    *hw = 0;
    for (c = CMSG_FIRSTHDR(msg); c; c = CMSG_NXTHDR(msg, c)) {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_TIMESTAMPING) {
            const struct scm_timestamping *t =
                (const struct scm_timestamping *) CMSG_DATA(c);
            *sw = ts_ns(&t->ts[0]);
            *hw = ts_ns(&t->ts[2]);
        }
    }
}
ECRT_RT_TRUSTED_END

/****************************************************************************/

/**
 * Open raw socket transport on interface.
 */
static int raw_open(ec_transport_t *transport, const char *interface)
{
    ec_transport_raw_t *raw;
    struct ifreq ifr;
    int ret;
    int flags;

    /* Allocate private data */
    raw = calloc(1, sizeof(ec_transport_raw_t));
    if (!raw) {
        return -ENOMEM;
    }

    raw->socket_fd = -1;
    transport->priv = raw;

    /* Create AF_PACKET socket */
    raw->socket_fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC,
            htons(EC_TRANSPORT_ETHERTYPE));
    if (raw->socket_fd < 0) {
        ret = -errno;
        EC_ERR("raw: Failed to create raw socket: %s\n", strerror(errno));
        goto err_free;
    }

    /* Get interface index */
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, interface, IFNAMSIZ - 1);
    ifr.ifr_name[IFNAMSIZ - 1] = '\0';
    if (ioctl(raw->socket_fd, SIOCGIFINDEX, &ifr) < 0) {
        ret = -errno;
        EC_ERR("raw: Failed to get interface index for %s: %s\n",
                interface, strerror(errno));
        goto err_close;
    }
    raw->if_index = ifr.ifr_ifindex;

    /* Get MAC address */
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, interface, IFNAMSIZ - 1);
    ifr.ifr_name[IFNAMSIZ - 1] = '\0';
    if (ioctl(raw->socket_fd, SIOCGIFHWADDR, &ifr) < 0) {
        ret = -errno;
        EC_ERR("raw: Failed to get MAC address for %s: %s\n",
                interface, strerror(errno));
        goto err_close;
    }
    memcpy(raw->mac_addr, ifr.ifr_hwaddr.sa_data, 6);

    /* Bind socket to interface */
    memset(&raw->socket_addr, 0, sizeof(raw->socket_addr));
    raw->socket_addr.sll_family = AF_PACKET;
    raw->socket_addr.sll_protocol = htons(EC_TRANSPORT_ETHERTYPE);
    raw->socket_addr.sll_ifindex = raw->if_index;
    raw->socket_addr.sll_halen = ETH_ALEN;
    /* Broadcast destination for EtherCAT */
    memset(raw->socket_addr.sll_addr, 0xff, ETH_ALEN);

    if (bind(raw->socket_fd, (struct sockaddr *)&raw->socket_addr,
             sizeof(raw->socket_addr)) < 0) {
        ret = -errno;
        EC_ERR("raw: Failed to bind socket to %s: %s\n",
                interface, strerror(errno));
        goto err_close;
    }

    /* Set socket to non-blocking mode */
    flags = fcntl(raw->socket_fd, F_GETFL, 0);
    if (flags < 0) {
        ret = -errno;
        goto err_close;
    }
    if (fcntl(raw->socket_fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        ret = -errno;
        goto err_close;
    }

    /* Discover NIC IRQs for affinity pinning (best-effort, non-fatal) */
    ec_irq_discover(interface, &raw->irqs);

    /* Every frame is waited for: no receive coalescing (coalesce.h);
     * best-effort, non-fatal. */
    {
        int c = ec_coalesce_rx_off(&raw->coalesce, interface);
        if (c > 0) {
            EC_INFO("raw: receive coalescing of %s off (rx-usecs %u%s;"
                    " put back at close)\n", interface,
                    raw->coalesce.orig.rx_coalesce_usecs,
                    raw->coalesce.orig.use_adaptive_rx_coalesce
                    ? ", adaptive" : "");
        } else if (c < 0 && c != -EOPNOTSUPP) {
            EC_WARN("raw: could not switch off the receive coalescing of"
                    " %s (%s): frames may come back later (ethtool -C %s"
                    " rx-usecs 0)\n", interface, strerror(-c), interface);
        }
    }

    raw_rtt_open(transport, raw, interface);

    return 0;

err_close:
    close(raw->socket_fd);
    raw->socket_fd = -1;
err_free:
    free(raw);
    transport->priv = NULL;
    return ret;
}

/****************************************************************************/

/**
 * Close raw socket transport.
 */
static void raw_close(ec_transport_t *transport)
{
    ec_transport_raw_t *raw = transport->priv;

    if (transport->rtt) {
        ec_rtt_destroy(transport->rtt);
        transport->rtt = NULL;
    }
    if (raw) {
        /* The IRQs go back to the CPUs they were on before the master
         * pinned them (irq_cpu), and their threads to their priority;
         * that needs the same privileges as the pinning did. */
        int ret = ec_irq_restore_affinity(&raw->irqs);
        if (ret < 0) {
            EC_WARN("raw: could not put the IRQs of %s back on their"
                    " CPUs: %s\n", transport->interface, strerror(-ret));
        }
        ret = ec_irq_restore_threads(&raw->irqs);
        if (ret < 0) {
            EC_WARN("raw: could not put the IRQ threads of %s back at"
                    " their priority: %s\n", transport->interface,
                    strerror(-ret));
        }
        ret = ec_coalesce_restore(&raw->coalesce, transport->interface);
        if (ret < 0) {
            EC_WARN("raw: could not put back the receive coalescing of"
                    " %s: %s\n", transport->interface, strerror(-ret));
        }
    }
    if (raw) {
        if (raw->socket_fd >= 0) {
            close(raw->socket_fd);
            raw->socket_fd = -1;
        }
        free(raw);
        transport->priv = NULL;
    }
}

/****************************************************************************/

/**
 * Get TX buffer pointer.
 */
static uint8_t *raw_get_tx_buffer(ec_transport_t *transport)
        ECRT_RT_ATTR;
static uint8_t *raw_get_tx_buffer(ec_transport_t *transport)
{
    return transport->tx_buffer;
}

/****************************************************************************/

/**
 * Send frame.
 */
/* TRUSTED: sendto() on a socket opened with O_NONBLOCK is a
 * nonblocking syscall; the function-effects analysis cannot see
 * that. */
static int raw_send(ec_transport_t *transport, size_t size)
        ECRT_RT_ATTR;
ECRT_RT_TRUSTED_BEGIN
static int raw_send(ec_transport_t *transport, size_t size)
{
    ec_transport_raw_t *raw = transport->priv;
    ssize_t ret;

    if (!raw || raw->socket_fd < 0) {
        return -ENODEV;
    }

    if (size > EC_TRANSPORT_MAX_FRAME_SIZE) {
        return -EINVAL;
    }

    if (ec_rtt_on(transport->rtt)) {
        /* Measuring: note the send time and, with a stamping card, ask
         * for the card's stamp of this frame (it comes back on the error
         * queue, read in raw_receive()). clock_gettime() is a vDSO call. */
        struct timespec now;
        struct iovec iov = { transport->tx_buffer, size };
        union {
            char buf[CMSG_SPACE(sizeof(uint32_t))];
            struct cmsghdr align;
        } ctl;
        struct msghdr msg;

        memset(&msg, 0, sizeof(msg));
        msg.msg_name = &raw->socket_addr;
        msg.msg_namelen = sizeof(raw->socket_addr);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        if (raw->card_stamps) {
            struct cmsghdr *c;
            uint32_t want = SOF_TIMESTAMPING_TX_HARDWARE;

            memset(&ctl, 0, sizeof(ctl));
            msg.msg_control = ctl.buf;
            msg.msg_controllen = sizeof(ctl.buf);
            c = CMSG_FIRSTHDR(&msg);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SO_TIMESTAMPING;
            c->cmsg_len = CMSG_LEN(sizeof(want));
            memcpy(CMSG_DATA(c), &want, sizeof(want));
        }
        clock_gettime(CLOCK_REALTIME, &now);
        do {
            ret = sendmsg(raw->socket_fd, &msg, 0);
        } while (ret < 0 && errno == EINTR);
        if (ret >= 0) {
            ec_rtt_sent(transport->rtt, transport->tx_buffer, size,
                    ts_ns(&now));
        }
    } else {
        do {
            ret = sendto(raw->socket_fd, transport->tx_buffer, size, 0,
                         (struct sockaddr *)&raw->socket_addr,
                         sizeof(raw->socket_addr));
        } while (ret < 0 && errno == EINTR);
    }

    if (ret < 0) {
        return -errno;
    }

    if ((size_t)ret != size) {
        return -EIO;
    }

    return 0;
}
ECRT_RT_TRUSTED_END

/****************************************************************************/

/**
 * Receive while measuring the round trip: the same as below, with the
 * frames' stamps; when nothing more has come, the card's stamps of sent
 * frames are taken from the error queue.
 */
/* TRUSTED: recvmsg(MSG_DONTWAIT) is a nonblocking syscall; the
 * function-effects analysis cannot see that. */
static int raw_receive_stamped(ec_transport_t *transport,
        ec_transport_raw_t *raw, uint8_t *buffer, size_t max_size)
        ECRT_RT_ATTR;
ECRT_RT_TRUSTED_BEGIN
static int raw_receive_stamped(ec_transport_t *transport,
        ec_transport_raw_t *raw, uint8_t *buffer, size_t max_size)
{
    struct sockaddr_ll addr;
    struct iovec iov;
    union {
        char buf[256];
        struct cmsghdr align;
    } ctl;
    struct msghdr msg;
    uint64_t sw, hw;
    ssize_t ret;

    while (1) {
        iov.iov_base = buffer;
        iov.iov_len = max_size;
        memset(&msg, 0, sizeof(msg));
        msg.msg_name = &addr;
        msg.msg_namelen = sizeof(addr);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctl.buf;
        msg.msg_controllen = sizeof(ctl.buf);
        ret = recvmsg(raw->socket_fd, &msg, MSG_DONTWAIT);
        if (ret < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                return -errno;
            }
            break;
        }
        if (addr.sll_pkttype == PACKET_OUTGOING) {
            continue;
        }
        raw_stamps(&msg, &sw, &hw);
        ec_rtt_received(transport->rtt, buffer, (size_t) ret, sw, hw);
        return (int) ret;
    }

    /* Nothing more: the card's stamps of the frames sent. The error queue
     * gives each frame back with its stamp; the frame goes into the
     * caller's buffer, which is free now. */
    while (raw->card_stamps) {
        iov.iov_base = buffer;
        iov.iov_len = max_size;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctl.buf;
        msg.msg_controllen = sizeof(ctl.buf);
        ret = recvmsg(raw->socket_fd, &msg, MSG_ERRQUEUE | MSG_DONTWAIT);
        if (ret < 0) {
            break;
        }
        raw_stamps(&msg, &sw, &hw);
        ec_rtt_tx_hw(transport->rtt, buffer, (size_t) ret, hw);
    }
    return 0;
}
ECRT_RT_TRUSTED_END

/****************************************************************************/

/**
 * Receive frame (non-blocking).
 */
/* TRUSTED: recvfrom(MSG_DONTWAIT) is a nonblocking syscall; the
 * function-effects analysis cannot see that. */
static int raw_receive(ec_transport_t *transport, uint8_t *buffer,
        size_t max_size) ECRT_RT_ATTR;
ECRT_RT_TRUSTED_BEGIN
static int raw_receive(ec_transport_t *transport, uint8_t *buffer, size_t max_size)
{
    ec_transport_raw_t *raw = transport->priv;
    struct sockaddr_ll addr;
    socklen_t addr_len = sizeof(addr);
    ssize_t ret;

    if (!raw || raw->socket_fd < 0) {
        return -ENODEV;
    }

    if (ec_rtt_on(transport->rtt)) {
        return raw_receive_stamped(transport, raw, buffer, max_size);
    }

    /* Keep trying until we get a real packet or no more data */
    while (1) {
        addr_len = sizeof(addr);  /* Reset for each call */
        ret = recvfrom(raw->socket_fd, buffer, max_size, MSG_DONTWAIT,
                       (struct sockaddr *)&addr, &addr_len);

        if (ret < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;  /* No data available */
            }
            return -errno;
        }

        /* Filter out our own transmitted packets - try again */
        if (addr.sll_pkttype == PACKET_OUTGOING) {
            continue;  /* Skip this packet, try next */
        }

        return (int)ret;
    }
}
ECRT_RT_TRUSTED_END

/****************************************************************************/

/**
 * Get link state.
 */
static int raw_get_link_state(ec_transport_t *transport)
{
    ec_transport_raw_t *raw = transport->priv;
    struct ifreq ifr;

    if (!raw || raw->socket_fd < 0) {
        return -ENODEV;
    }

    memset(&ifr, 0, sizeof(ifr));
    snprintf(ifr.ifr_name, IFNAMSIZ, "%.*s", IFNAMSIZ - 1, transport->interface);

    if (ioctl(raw->socket_fd, SIOCGIFFLAGS, &ifr) < 0) {
        return -errno;
    }

    /* Check if interface is up and running */
    if ((ifr.ifr_flags & IFF_UP) && (ifr.ifr_flags & IFF_RUNNING)) {
        return 1;  /* Link up */
    }

    return 0;  /* Link down */
}

/****************************************************************************/

/**
 * Get MAC address.
 */
static int raw_get_mac(ec_transport_t *transport, uint8_t mac[6])
{
    ec_transport_raw_t *raw = transport->priv;

    if (!raw) {
        return -ENODEV;
    }

    memcpy(mac, raw->mac_addr, 6);
    return 0;
}

/****************************************************************************/

/**
 * Get file descriptor for polling.
 */
static int raw_get_fd(ec_transport_t *transport)
{
    ec_transport_raw_t *raw = transport->priv;

    if (!raw) {
        return -1;
    }

    return raw->socket_fd;
}

/****************************************************************************/

/**
 * Set CPU affinity for all NIC IRQs.
 */
static int raw_set_cpu_affinity(ec_transport_t *transport, int cpu)
{
    ec_transport_raw_t *raw = transport->priv;

    int pinned, prio;

    if (!raw || raw->irqs.count <= 0) {
        return -ENODEV;
    }

    pinned = ec_irq_set_affinity(&raw->irqs, cpu);

    /* The interrupt threads above the cyclic thread on that CPU
     * (ecrt_lib_set_irq_thread_priority()). */
    prio = ec_irq_get_thread_priority();
    if (pinned > 0 && prio > 0) {
        int found = 0;
        int ret = ec_irq_raise_threads(&raw->irqs, prio, &found);
        if (found == 0) {
            EC_INFO("raw: the IRQs of %s have no threads (not PREEMPT_RT,"
                    " or the driver asks for none); priority left\n",
                    transport->interface);
        } else if (ret < 0) {
            EC_WARN("raw: could not raise the %d IRQ threads of %s to"
                    " FIFO %d: %s\n", found, transport->interface, prio,
                    strerror(-ret));
        } else {
            EC_INFO("raw: %d of the %d IRQ threads of %s raised to FIFO"
                    " %d\n", ret, found, transport->interface, prio);
        }
    }

    return pinned;
}

/****************************************************************************/

/** Raw socket transport operations */
const ec_transport_ops_t ec_transport_raw_ops = {
    .name = "raw",
    .open = raw_open,
    .close = raw_close,
    .get_tx_buffer = raw_get_tx_buffer,
    .send = raw_send,
    .receive = raw_receive,
    .get_link_state = raw_get_link_state,
    .get_mac = raw_get_mac,
    .get_fd = raw_get_fd,
    .set_cpu_affinity = raw_set_cpu_affinity,
};

/****************************************************************************/
