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
 * Tests for the card's interrupt deferral while busy polling (busypoll.c),
 * against a fake /sys/class/net in a temporary directory.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "busypoll.h"
#include "test.h"

static char root[64], dir[128];

static void put(const char *name, const char *text)
{
    char path[256];
    FILE *f;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    f = fopen(path, "w");
    fputs(text, f);
    fclose(f);
}

static unsigned long get(const char *name)
{
    char path[256];
    unsigned long v = 999;
    FILE *f;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%lu", &v) != 1) {
            v = 998;
        }
        fclose(f);
    }
    return v;
}

static void unput(const char *name)
{
    char path[256];

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    unlink(path);
}

int main(void)
{
    ec_napi_defer_t d;
    int ret;

    snprintf(root, sizeof(root), "/tmp/test_busypoll.XXXXXX");
    if (!mkdtemp(root)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(dir, sizeof(dir), "%s/eth9", root);
    mkdir(dir, 0700);
    ec_napi_defer_set_root(root);

    /* the library's setting */
    TEST_CHECK(ec_busy_poll_get() == 0);
    ec_busy_poll_set(5);
    TEST_CHECK(ec_busy_poll_get() == 1);
    ec_busy_poll_set(0);
    TEST_CHECK(ec_busy_poll_get() == 0);

    /* the kernel's defaults: set, then put back */
    put("napi_defer_hard_irqs", "0\n");
    put("gro_flush_timeout", "0\n");
    ret = ec_napi_defer_on(&d, "eth9");
    TEST_CHECK(ret == 1);
    TEST_CHECK(get("napi_defer_hard_irqs") == EC_BUSY_POLL_DEFER_IRQS);
    TEST_CHECK(get("gro_flush_timeout") == EC_BUSY_POLL_FLUSH_NS);
    TEST_CHECK(ec_napi_defer_restore(&d, "eth9") == 1);
    TEST_CHECK(get("napi_defer_hard_irqs") == 0);
    TEST_CHECK(get("gro_flush_timeout") == 0);
    /* once only */
    TEST_CHECK(ec_napi_defer_restore(&d, "eth9") == 0);

    /* someone's own values come back as they were */
    put("napi_defer_hard_irqs", "7\n");
    put("gro_flush_timeout", "50000\n");
    TEST_CHECK(ec_napi_defer_on(&d, "eth9") == 1);
    TEST_CHECK(d.defer_irqs == 7 && d.flush_ns == 50000 && !d.ours);
    TEST_CHECK(ec_napi_defer_restore(&d, "eth9") == 1);
    TEST_CHECK(get("napi_defer_hard_irqs") == 7);
    TEST_CHECK(get("gro_flush_timeout") == 50000);

    /* left by a master that did not close: 0, 0 at the restore */
    put("napi_defer_hard_irqs", "2\n");
    put("gro_flush_timeout", "2000000\n");
    TEST_CHECK(ec_napi_defer_on(&d, "eth9") == 0);
    TEST_CHECK(d.ours);
    TEST_CHECK(get("napi_defer_hard_irqs") == EC_BUSY_POLL_DEFER_IRQS);
    TEST_CHECK(ec_napi_defer_restore(&d, "eth9") == 1);
    TEST_CHECK(get("napi_defer_hard_irqs") == 0);
    TEST_CHECK(get("gro_flush_timeout") == 0);

    /* only one of the two the same: changed and put back */
    put("napi_defer_hard_irqs", "2\n");
    put("gro_flush_timeout", "0\n");
    TEST_CHECK(ec_napi_defer_on(&d, "eth9") == 1);
    TEST_CHECK(ec_napi_defer_restore(&d, "eth9") == 1);
    TEST_CHECK(get("napi_defer_hard_irqs") == 2);
    TEST_CHECK(get("gro_flush_timeout") == 0);

    /* an older kernel without the files: an error, nothing written */
    unput("napi_defer_hard_irqs");
    put("gro_flush_timeout", "0\n");
    ret = ec_napi_defer_on(&d, "eth9");
    TEST_CHECK(ret == -ENOENT);
    TEST_CHECK(get("gro_flush_timeout") == 0);
    TEST_CHECK(ec_napi_defer_restore(&d, "eth9") == 0);

    /* the second write refused: the first is put back */
    put("napi_defer_hard_irqs", "0\n");
    put("gro_flush_timeout", "0\n");
    if (geteuid() != 0) {
        char path[256];
        snprintf(path, sizeof(path), "%s/napi_defer_hard_irqs", dir);
        chmod(path, 0400);
        ret = ec_napi_defer_on(&d, "eth9");
        TEST_CHECK(ret == -EACCES);
        TEST_CHECK(get("gro_flush_timeout") == 0);
        TEST_CHECK(ec_napi_defer_restore(&d, "eth9") == 0);
        chmod(path, 0600);
    }

    /* not a value: an error */
    put("napi_defer_hard_irqs", "x\n");
    TEST_CHECK(ec_napi_defer_on(&d, "eth9") == -EIO);

    /* names that would leave the directory */
    TEST_CHECK(ec_napi_defer_on(&d, "../eth9") == -EINVAL);
    TEST_CHECK(ec_napi_defer_on(&d, "..") == -EINVAL);
    TEST_CHECK(ec_napi_defer_on(&d, "") == -EINVAL);
    TEST_CHECK(ec_napi_defer_on(NULL, "eth9") == -EINVAL);

    unput("napi_defer_hard_irqs");
    unput("gro_flush_timeout");
    rmdir(dir);
    rmdir(root);
    return test_done("test_busypoll");
}
