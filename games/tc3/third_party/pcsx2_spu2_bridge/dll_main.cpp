// SPDX-License-Identifier: GPL-3.0-or-later
// The DLL is the rrv_pcsx2_spu2 static library and nothing else; exports.def names its C functions.
// This file only gives the linker an object of our own.
#include "rrv_pcsx2_spu2.h"

extern "C" unsigned tc3_pcsx2_spu2_interface_version()
{
    return 1u;
}
