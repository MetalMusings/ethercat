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
 * Busy polling in the XDP receive: the library's setting and the card's
 * interrupt deferral, see busypoll.h.
 */

#include "busypoll.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int busy_poll_on = 0;

void ec_busy_poll_set(int on)
{
    busy_poll_on = on ? 1 : 0;
}

int ec_busy_poll_get(void)
{
    return busy_poll_on;
}

static const char *sys_root = NULL;

void ec_napi_defer_set_root(const char *dir)
{
    sys_root = dir;
}

static int file_path(char *buf, size_t size, const char *iface,
        const char *name)
{
    int n;

    if (!iface[0] || strchr(iface, '/') || !strcmp(iface, ".")
            || !strcmp(iface, "..")) {
        return -EINVAL;
    }
    n = snprintf(buf, size, "%s/%s/%s", sys_root ? sys_root : "/sys/class/net",
            iface, name);
    return n < 0 || (size_t) n >= size ? -ENAMETOOLONG : 0;
}

static int read_value(const char *iface, const char *name,
        unsigned long *value)
{
    char path[256], text[32], *end;
    ssize_t len;
    int fd, ret = file_path(path, sizeof(path), iface, name);

    if (ret < 0) {
        return ret;
    }
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -errno;
    }
    len = read(fd, text, sizeof(text) - 1);
    ret = len < 0 ? -errno : 0;
    close(fd);
    if (ret < 0) {
        return ret;
    }
    text[len] = '\0';
    errno = 0;
    *value = strtoul(text, &end, 10);
    if (errno || end == text || (*end && *end != '\n')) {
        return -EIO;
    }
    return 0;
}

static int write_value(const char *iface, const char *name,
        unsigned long value)
{
    char path[256], text[32];
    int fd, len, ret = file_path(path, sizeof(path), iface, name);

    if (ret < 0) {
        return ret;
    }
    fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return -errno;
    }
    len = snprintf(text, sizeof(text), "%lu\n", value);
    ret = write(fd, text, len) == len ? 0 : (errno ? -errno : -EIO);
    close(fd);
    return ret;
}

#define DEFER_FILE "napi_defer_hard_irqs"
#define FLUSH_FILE "gro_flush_timeout"

int ec_napi_defer_on(ec_napi_defer_t *d, const char *iface)
{
    unsigned long defer, flush;
    int ret;

    if (!d || !iface) {
        return -EINVAL;
    }
    memset(d, 0, sizeof(*d));
    if ((ret = read_value(iface, DEFER_FILE, &defer)) < 0
            || (ret = read_value(iface, FLUSH_FILE, &flush)) < 0) {
        return ret;
    }
    if (defer == EC_BUSY_POLL_DEFER_IRQS && flush == EC_BUSY_POLL_FLUSH_NS) {
        d->saved = 1;
        d->ours = 1;
        return 0;
    }
    /* the timeout first: deferral without it does nothing */
    if ((ret = write_value(iface, FLUSH_FILE, EC_BUSY_POLL_FLUSH_NS)) < 0) {
        return ret;
    }
    if ((ret = write_value(iface, DEFER_FILE, EC_BUSY_POLL_DEFER_IRQS)) < 0) {
        (void) write_value(iface, FLUSH_FILE, flush);
        return ret;
    }
    d->saved = 1;
    d->defer_irqs = defer;
    d->flush_ns = flush;
    return 1;
}

int ec_napi_defer_restore(ec_napi_defer_t *d, const char *iface)
{
    int ret, ret2;

    if (!d || !d->saved || !iface) {
        return 0;
    }
    d->saved = 0;
    /* d->ours: the fields are 0, 0 (ec_napi_defer_on() cleared them) */
    /* deferral first, so that no moment has it without its timeout */
    ret = write_value(iface, DEFER_FILE, d->defer_irqs);
    ret2 = write_value(iface, FLUSH_FILE, d->flush_ns);
    if (ret < 0) {
        return ret;
    }
    return ret2 < 0 ? ret2 : 1;
}
