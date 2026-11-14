// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/types.h"

// Error numbers as the PS4 (a FreeBSD descendant) defines them. POSIX-style functions return -1
// and store the number in the thread's errno cell (GuestThread::Errno); "sceKernel..." functions
// return the number combined with 0x80020000.
namespace Kernel {

enum Errno : s32 {
    kEPERM = 1,
    kENOENT = 2,
    kESRCH = 3,
    kEINTR = 4,
    kEIO = 5,
    kENXIO = 6,
    kE2BIG = 7,
    kENOEXEC = 8,
    kEBADF = 9,
    kECHILD = 10,
    kEDEADLK = 11,
    kENOMEM = 12,
    kEACCES = 13,
    kEFAULT = 14,
    kEBUSY = 16,
    kEEXIST = 17,
    kEXDEV = 18,
    kENODEV = 19,
    kENOTDIR = 20,
    kEISDIR = 21,
    kEINVAL = 22,
    kENFILE = 23,
    kEMFILE = 24,
    kENOTTY = 25,
    kEFBIG = 27,
    kENOSPC = 28,
    kESPIPE = 29,
    kEROFS = 30,
    kEPIPE = 32,
    kEDOM = 33,
    kERANGE = 34,
    kEAGAIN = 35,
    kEINPROGRESS = 36,
    kENOTSOCK = 38,
    kEOPNOTSUPP = 45,
    kETIMEDOUT = 60,
    kENAMETOOLONG = 63,
    kENOTEMPTY = 66,
    kENOSYS = 78,
    kEOVERFLOW = 84,
    kECANCELED = 85,
};

inline constexpr s32 kOk = 0;

// The "sceKernel" form of an errno value.
constexpr s32 SceError(s32 errno_value) {
    return static_cast<s32>(0x80020000u | static_cast<u32>(errno_value));
}

} // namespace Kernel
