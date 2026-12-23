#-----------------------------------------------------------------------------
#
#  Copyright (C) 2006-2026  Florian Pose, Ingenieurgemeinschaft IgH
#
#  This file is part of the IgH EtherCAT Master.
#
#  The IgH EtherCAT Master is free software; you can redistribute it and/or
#  modify it under the terms of the GNU General Public License version 2, as
#  published by the Free Software Foundation.
#
#  The IgH EtherCAT Master is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General
#  Public License for more details.
#
#  You should have received a copy of the GNU General Public License along
#  with the IgH EtherCAT Master; if not, write to the Free Software
#  Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
#
#-----------------------------------------------------------------------------

# Unit tests for the master core, built in userspace-master mode only
# (the shared core is identical in kernel mode, so these tests cover the
# kernel-mode logic as well). Run with `make check`.

AM_CPPFLAGS = \
	-DEC_USPACE_MASTER \
	-D_GNU_SOURCE \
	-I$(top_srcdir)/master/uspace \
	-I$(top_srcdir)/master \
	-I$(top_srcdir)/transport \
	-I$(top_srcdir) \
	-I$(top_builddir)/include \
	-I$(top_srcdir)/include

check_PROGRAMS = \
	test_datagram \
	test_mbox_share \
	test_dict_gate \
	test_emerg_ring \
	test_ipc_socket \
	test_irq_pin \
	test_coalesce \
	test_busypoll \
	test_pdo_print \
	test_rt_pagefault \
	test_shared \
	test_sim_coe \
	test_sim_sdo_timeout \
	test_sim_sdo_pace \
	test_sim_frame_stats \
	test_sim_roundtrip \
	test_rtt \
	test_sim_complete_sdo \
	test_sim_dc \
	test_sim_dc_sync_failed \
	test_sim_dc_ref_clock \
	test_sim_dc_ref_select \
	test_sim_dc_ref_unused \
	test_sim_dict_bg \
	test_sim_send_interval \
	test_sim_domain \
	test_sim_eoe \
	test_sim_eoe_cyclic \
	test_sim_eoe_host \
	test_sim_mbox_share \
	test_sim_irq_pin \
	test_sim_link \
	test_sim_multi \
	test_sim_pdo_assign \
	test_sim_master_pdos \
	test_sim_scan \
	test_sim_scan_retry \
	test_sim_scan_slow_replies \
	test_sim_scan_stale_mbox \
	test_sim_sdo_info \
	test_sim_transport_file \
	test_tool_ipc

# Needs root (BPF programs): skips (77) without it.
if HAVE_XDP
check_PROGRAMS += test_xdp_keep
endif

TESTS = $(check_PROGRAMS)

# Link the libtool library statically so tests can reach internal
# ec_* symbols that the shared library's version script hides.
LDADD = $(top_builddir)/master/uspace/libethercat.la
AM_LDFLAGS = -static

test_datagram_SOURCES = test_datagram.c test.h
test_mbox_share_SOURCES = test_mbox_share.c test.h
test_ipc_socket_SOURCES = test_ipc_socket.c test.h
test_dict_gate_SOURCES = test_dict_gate.c test.h
test_emerg_ring_SOURCES = test_emerg_ring.c test.h
test_irq_pin_SOURCES = test_irq_pin.c test.h
test_coalesce_SOURCES = test_coalesce.c test.h
test_busypoll_SOURCES = test_busypoll.c test.h
test_pdo_print_SOURCES = test_pdo_print.c test.h
# transport_sim.{c,h} now lives in $(top_srcdir)/transport and is compiled
# into libethercat (a selectable transport, EC_TRANSPORT_SIM); the tests
# reach its sim_bus_* API via the static LDADD and include its header from
# the -I$(top_srcdir)/transport search path above.
test_rt_pagefault_SOURCES = test_rt_pagefault.c test.h
test_shared_SOURCES = test_shared.c test.h
test_sim_coe_SOURCES = test_sim_coe.c test.h
test_sim_sdo_pace_SOURCES = test_sim_sdo_pace.c test.h
test_sim_sdo_timeout_SOURCES = test_sim_sdo_timeout.c test.h
test_sim_frame_stats_SOURCES = test_sim_frame_stats.c test.h
test_sim_roundtrip_SOURCES = test_sim_roundtrip.c test.h
test_rtt_SOURCES = test_rtt.c test.h
test_sim_complete_sdo_SOURCES = test_sim_complete_sdo.c test.h
test_sim_dc_SOURCES = test_sim_dc.c test.h
test_sim_dc_sync_failed_SOURCES = test_sim_dc_sync_failed.c test.h
test_sim_dc_ref_clock_SOURCES = test_sim_dc_ref_clock.c test.h
test_sim_dc_ref_select_SOURCES = test_sim_dc_ref_select.c test.h
test_sim_dc_ref_unused_SOURCES = test_sim_dc_ref_unused.c test.h
test_sim_dict_bg_SOURCES = test_sim_dict_bg.c test.h
test_sim_send_interval_SOURCES = test_sim_send_interval.c test.h
test_sim_domain_SOURCES = test_sim_domain.c test.h
test_sim_eoe_SOURCES = test_sim_eoe.c test.h
test_sim_eoe_cyclic_SOURCES = test_sim_eoe_cyclic.c test.h
test_sim_eoe_host_SOURCES = test_sim_eoe_host.c test.h
test_sim_mbox_share_SOURCES = test_sim_mbox_share.c test.h
test_sim_irq_pin_SOURCES = test_sim_irq_pin.c test.h
test_sim_link_SOURCES = test_sim_link.c test.h
test_sim_multi_SOURCES = test_sim_multi.c test.h
test_sim_pdo_assign_SOURCES = test_sim_pdo_assign.c test.h
test_sim_master_pdos_SOURCES = test_sim_master_pdos.c test.h
test_sim_scan_SOURCES = test_sim_scan.c test.h
test_sim_scan_retry_SOURCES = test_sim_scan_retry.c test.h
test_sim_scan_slow_replies_SOURCES = test_sim_scan_slow_replies.c test.h
test_sim_scan_stale_mbox_SOURCES = test_sim_scan_stale_mbox.c test.h
test_sim_sdo_info_SOURCES = test_sim_sdo_info.c test.h
test_sim_transport_file_SOURCES = test_sim_transport_file.c test.h
test_tool_ipc_SOURCES = test_tool_ipc.c test.h
test_xdp_keep_SOURCES = test_xdp_keep.c test.h

# test_tool_ipc runs the real ethercat binary against the IPC socket
# (skips itself if the tool was not built).
AM_TESTS_ENVIRONMENT = EC_TOOL_BIN='$(abs_top_builddir)/tool/ethercat'; \
	export EC_TOOL_BIN;

# Self-test TUs for script/rt-effects-check.sh (syntax-only, driven by
# the script with a pinned clang — not part of make check).
EXTRA_DIST = \
	rt-effects/rt_bad.c \
	rt-effects/rt_ok.c \
	rt-effects/rt_override.c

#-----------------------------------------------------------------------------
