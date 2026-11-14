// SPDX-License-Identifier: GPL-3.0-or-later
// libSceCommonDialog: the system part shared by the PS4's dialog libraries (message, error, save
// data dialogs). The game only initialises it; the dialog libraries of this folder check that it
// was (state in libs/syslib_util.h).
#include "base/log.h"
#include "base/types.h"
#include "hle/hle.h"
#include "libs/syslib_util.h"

namespace {

constexpr char kChannel[] = "lib.dialog";

// sceCommonDialogInitialize: starts the common dialog system; a second call reports that it is
// already running.
PS4_ABI s32 sceCommonDialogInitialize() {
    if (SysLib::g_common_dialog_initialized.exchange(true)) {
        LOG_WARN(kChannel, "sceCommonDialogInitialize: already initialised");
        return SysLib::kDialogErrAlreadySystemInitialized;
    }
    LOG_INFO(kChannel, "sceCommonDialogInitialize()");
    return 0;
}
HLE_FUNCTION("libSceCommonDialog", "sceCommonDialogInitialize", sceCommonDialogInitialize);

} // namespace
