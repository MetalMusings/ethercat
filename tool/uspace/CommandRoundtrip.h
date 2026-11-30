/*****************************************************************************
 *
 *  This file is part of the IgH EtherCAT Master.
 *
 *  The IgH EtherCAT Master is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License version 2, as
 *  published by the Free Software Foundation.
 *
 ****************************************************************************/

#ifndef __COMMANDROUNDTRIP_H__
#define __COMMANDROUNDTRIP_H__

#include "../Command.h"

/****************************************************************************/

class CommandRoundtrip:
    public Command
{
    public:
        CommandRoundtrip();

        string helpString(const string &) const;
        void execute(const StringVector &);
};

/****************************************************************************/

#endif
