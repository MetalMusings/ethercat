/*****************************************************************************
 *
 *  This file is part of the IgH EtherCAT Master.
 *
 *  The IgH EtherCAT Master is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License version 2, as
 *  published by the Free Software Foundation.
 *
 ****************************************************************************/

#include <iostream>
#include <iomanip>
#include <sstream>
#include <memory>
#include <string.h>
using namespace std;

#include "CommandRoundtrip.h"
#include "../MasterDevice.h"

/****************************************************************************/

CommandRoundtrip::CommandRoundtrip():
    Command("roundtrip", "Measure the frames' round trip.")
{
}

/****************************************************************************/

string CommandRoundtrip::helpString(const string &binaryBaseName) const
{
    stringstream str;

    str << binaryBaseName << " " << getName()
        << " [start|stop|show|bins]" << endl
        << endl
        << getBriefDescription() << endl
        << endl
        << "Two times per frame, from when the MainDevice sends it until its"
        << endl
        << "answer is back:" << endl
        << "  computer  from the MainDevice's send until the kernel received"
        << endl
        << "            the answer: the bus and the computer's receive path"
        << endl
        << "            (an answer that waits in ksoftirqd shows here);"
        << endl
        << "  wire      from the card sending the frame until the card"
        << endl
        << "            received the answer: the SubDevices and the cables only."
        << endl
        << "            Needs a card that stamps frames (e.g. Intel igc)."
        << endl
        << endl
        << "Nothing on the card or in the kernel is switched when a"
        << endl
        << "measurement starts or stops; it can run beside an application."
        << endl
        << "The raw transport only, so far." << endl
        << endl
        << "Arguments:" << endl
        << "  start  Clear and start (also while one runs)." << endl
        << "  stop   Stop; the result stays to be read." << endl
        << "  show   The result in figures (the default)." << endl
        << "  bins   One line per 1 us bin with frames in it:" << endl
        << "         <from-us> <computer> <wire>, then 'over <c> <w>'." << endl;

    return str.str();
}

/****************************************************************************/

/** The time below which a share \a q of the frames lie, in us. */
static double quantile(const ec_ioctl_rtt_t &r, int w, double q)
{
    uint64_t need, seen = 0;

    if (!r.count[w]) {
        return 0.0;
    }
    need = (uint64_t) (q * (double) r.count[w]);
    if (need < 1) {
        need = 1;
    }
    for (uint32_t i = 0; i < r.bins; i++) {
        seen += r.hist[w][i];
        if (seen >= need) {
            return (double) (i + 1) * r.bin_ns / 1000.0;
        }
    }
    return (double) r.max_ns[w] / 1000.0;
}

static void showOne(const ec_ioctl_rtt_t &r, int w, const char *name,
        unsigned int flag)
{
    cout << name << ": ";
    if (!(r.flags & flag)) {
        cout << "not available" << endl;
        return;
    }
    cout << r.count[w] << " frames";
    if (r.count[w]) {
        cout << fixed << setprecision(1)
            << ", min " << r.min_ns[w] / 1000.0
            << " us, median " << quantile(r, w, 0.5)
            << ", mean " << (double) r.sum_ns[w] / r.count[w] / 1000.0
            << ", 99% " << quantile(r, w, 0.99)
            << ", 99.99% " << quantile(r, w, 0.9999)
            << ", max " << r.max_ns[w] / 1000.0
            << " us, over " << r.bins * (r.bin_ns / 1000) << " us "
            << r.over[w];
    }
    cout << endl;
}

void CommandRoundtrip::execute(const StringVector &args)
{
    string action = args.empty() ? "show" : args[0];
    uint32_t code = EC_RTT_READ;

    if (args.size() > 1) {
        stringstream err;
        err << "'" << getName() << "' takes at most one argument!";
        throwInvalidUsageException(err);
    }
    if (action == "start") {
        code = EC_RTT_START;
    } else if (action == "stop") {
        code = EC_RTT_STOP;
    } else if (action == "show" || action == "bins") {
        code = EC_RTT_READ;
    } else {
        stringstream err;
        err << "Unknown argument '" << action << "'!";
        throwInvalidUsageException(err);
    }

    MasterDevice m(getSingleMasterIndex());
    m.open(code == EC_RTT_READ ? MasterDevice::Read : MasterDevice::ReadWrite);

    unique_ptr<ec_ioctl_rtt_t> io(new ec_ioctl_rtt_t);
    memset(io.get(), 0, sizeof(*io));
    io->action = code;
    m.roundtrip(io.get());
    const ec_ioctl_rtt_t &r = *io;

    if (action == "bins") {
        for (uint32_t i = 0; i < r.bins; i++) {
            if (r.hist[0][i] || r.hist[1][i]) {
                cout << i * (r.bin_ns / 1000) << " " << r.hist[0][i] << " "
                    << r.hist[1][i] << endl;
            }
        }
        cout << "over " << r.over[0] << " " << r.over[1] << endl;
        return;
    }
    if (code != EC_RTT_READ) {
        cout << (code == EC_RTT_START ? "Started." : "Stopped.") << endl;
        if (code == EC_RTT_START) {
            return;
        }
    }
    cout << "Measuring: " << ((r.flags & EC_RTT_MEASURING) ? "yes" : "no")
        << endl
        << "Elapsed: " << fixed << setprecision(3)
        << r.elapsed_ns / 1e9 << " s" << endl
        << "Frames sent: " << r.sent << endl;
    showOne(r, 0, "Computer", EC_RTT_CAN_COMPUTER);
    showOne(r, 1, "Wire", EC_RTT_CAN_WIRE);
}

/****************************************************************************/
