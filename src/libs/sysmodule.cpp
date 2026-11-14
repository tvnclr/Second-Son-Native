// SPDX-License-Identifier: GPL-3.0-or-later
//
// libSceSysmodule: loading of optional system libraries by number.
//
// A PS4 game asks for system libraries that are not loaded with the process (dialogs, video
// decoding, trophies, ...) with sceSysmoduleLoadModule(id) before it calls into them. In this
// program a system library is not a file: its functions are either registered with Hle or bound to
// logging stubs when the game was linked. Loading therefore only checks the number, keeps a use
// count and says in the log what the game asked for.
//
// The game's files pass these ids (read from their code): 0x83 PlayGo, 0x8E Videodec,
// 0xA0 SaveDataDialog, 0xA4 MsgDialog, 0xAC ErrorDialog, 0xAD NpTrophy, 0xB4 AppContent from the
// executable, 0xD7 DiscMap from libSceFios2.

#include <mutex>

#include "base/log.h"
#include "base/types.h"
#include "hle/hle.h"

namespace {

constexpr s32 kErrorInvalidId = static_cast<s32>(0x805A1000); // no module has this number
constexpr s32 kErrorNotLoaded = static_cast<s32>(0x805A1001); // unloading something not loaded

struct SystemModule {
    u32 id;
    const char* library; // name of the library, as import tables spell it
    // NID of one function of the library that the game imports; tells whether this program
    // implements the library. Null for libraries the game's files never import from.
    const char* probe_nid;
};

// The numbers a game may pass to sceSysmoduleLoadModule and the library each one stands for.
// (Numbers with the top bit set belong to the internal variant of the call, which this game does
// not import.)
constexpr SystemModule kModules[] = {
    {0x0006, "libSceFiber", nullptr},
    {0x0007, "libSceUlt", nullptr},
    {0x000B, "libSceNgs2", nullptr},
    {0x0017, "libSceXml", nullptr},
    {0x0019, "libSceNpUtility", nullptr},
    {0x001A, "libSceVoice", nullptr},
    {0x001B, "libSceVoiceQos", nullptr},
    {0x001C, "libSceNpMatching2", nullptr},
    {0x001E, "libSceNpScoreRanking", nullptr},
    {0x0021, "libSceRudp", nullptr},
    {0x002C, "libSceNpTus", nullptr},
    {0x0038, "libSceFace", nullptr},
    {0x0039, "libSceSmart", nullptr},
    {0x0080, "libSceJson", nullptr},
    {0x0081, "libSceGameLiveStreaming", nullptr},
    {0x0082, "libSceCompanionUtil", nullptr},
    {0x0083, "libScePlayGo", "ts6GlZOKRrE"},         // scePlayGoInitialize
    {0x0084, "libSceFont", nullptr},
    {0x0085, "libSceVideoRecording", nullptr},
    {0x0086, "libSceS3DConversion", nullptr},
    {0x0088, "libSceAudiodec", nullptr},
    {0x008A, "libSceJpegDec", nullptr},
    {0x008B, "libSceJpegEnc", nullptr},
    {0x008C, "libScePngDec", nullptr},
    {0x008D, "libScePngEnc", nullptr},
    {0x008E, "libSceVideodec", "qkgRiwHyheU"},       // sceVideodecCreateDecoder
    {0x008F, "libSceMove", nullptr},
    {0x0091, "libScePadTracker", nullptr},
    {0x0092, "libSceDepth", nullptr},
    {0x0093, "libSceHand", nullptr},
    {0x0095, "libSceIme", nullptr},
    {0x0096, "libSceImeDialog", nullptr},
    {0x0097, "libSceNpParty", nullptr},
    {0x0098, "libSceFontFt", nullptr},
    {0x0099, "libSceFreeTypeOt", nullptr},
    {0x009A, "libSceFreeTypeOl", nullptr},
    {0x009B, "libSceFreeTypeOptOl", nullptr},
    {0x009C, "libSceScreenShot", nullptr},
    {0x009D, "libSceNpAuth", nullptr},
    {0x009F, "libSceSulpha", nullptr},
    {0x00A0, "libSceSaveDataDialog", "s9e3+YpRnzw"}, // sceSaveDataDialogInitialize
    {0x00A2, "libSceInvitationDialog", nullptr},
    {0x00A3, "libSceKeyboard", nullptr},
    {0x00A4, "libSceMsgDialog", "lDqxaY1UbEo"},      // sceMsgDialogInitialize
    {0x00A5, "libSceAvPlayer", nullptr},
    {0x00A6, "libSceContentExport", nullptr},
    {0x00A7, "libSceAudio3d", nullptr},
    {0x00A8, "libSceNpCommerce", nullptr},
    {0x00A9, "libSceMouse", nullptr},
    {0x00AA, "libSceCompanionHttpd", nullptr},
    {0x00AB, "libSceWebBrowserDialog", nullptr},
    {0x00AC, "libSceErrorDialog", "I88KChlynSs"},    // sceErrorDialogInitialize
    {0x00AD, "libSceNpTrophy", "XbkjbobZlCY"},       // sceNpTrophyCreateContext
    {0x00AE, "libSceVideoCoreInterface", nullptr},
    {0x00AF, "libSceVideoCoreServerInterface", nullptr},
    {0x00B0, "libSceNpSnsFacebookDialog", nullptr},
    {0x00B1, "libSceMoveTracker", nullptr},
    {0x00B2, "libSceNpProfileDialog", nullptr},
    {0x00B3, "libSceNpFriendListDialog", nullptr},
    {0x00B4, "libSceAppContent", "R9lA82OraNs"},     // sceAppContentInitialize
    {0x00B5, "libSceNpSignaling", nullptr},
    {0x00B6, "libSceRemoteplay", nullptr},
    {0x00B7, "libSceUsbd", nullptr},
    {0x00B8, "libSceGameCustomDataDialog", nullptr},
    {0x00B9, "libSceNpEulaDialog", nullptr},
    {0x00BA, "libSceRandom", nullptr},
    {0x00BC, "libSceM4aacEnc", nullptr},
    {0x00BD, "libSceAudiodecCpu", nullptr},
    {0x00BE, "libSceAudiodecCpuDdp", nullptr},
    {0x00C0, "libSceAudiodecCpuM4aac", nullptr},
    {0x00C1, "libSceBemp2sys", nullptr},
    {0x00C2, "libSceBeisobmf", nullptr},
    {0x00C3, "libScePlayReady", nullptr},
    {0x00C4, "libSceVideoNativeExtEssential", nullptr},
    {0x00C5, "libSceZlib", nullptr},
    {0x00C6, "libSceDtcpIp", nullptr},
    {0x00C7, "libSceContentSearch", nullptr},
    {0x00C8, "libSceShareUtility", nullptr},
    {0x00C9, "libSceAudiodecCpuDtsHdLbr", nullptr},
    {0x00CA, "libSceDeci4h", nullptr},
    {0x00CB, "libSceHeadTracker", nullptr},
    {0x00CC, "libSceGameUpdate", nullptr},
    {0x00CD, "libSceAutoMounterClient", nullptr},
    {0x00CE, "libSceSystemGesture", nullptr},
    {0x00CF, "libSceVideodec2", nullptr},
    {0x00D0, "libSceVdecwrap", nullptr},
    {0x00D1, "libSceAt9Enc", nullptr},
    {0x00D2, "libSceConvertKeycode", nullptr},
    {0x00D3, "libSceSharePlay", nullptr},
    {0x00D4, "libSceHmd", nullptr},
    {0x00D5, "libSceUsbStorage", nullptr},
    {0x00D6, "libSceUsbStorageDialog", nullptr},
    {0x00D7, "libSceDiscMap", "lbQKqsERhtE"},        // sceDiscMapIsRequestOnHDD
    {0x00D8, "libSceFaceTracker", nullptr},
    {0x00D9, "libSceHandTracker", nullptr},
    {0x00DA, "libSceNpSnsYouTubeDialog", nullptr},
    {0x00DC, "libSceProfileCacheExternal", nullptr},
    {0x00DD, "libSceMusicPlayerService", nullptr},
    {0x00DE, "libSceSpSysCallWrapper", nullptr},
    {0x00DF, "libScePs2EmuMenuDialog", nullptr},
    {0x00E0, "libSceNpSnsDailyMotionDialog", nullptr},
    {0x00E1, "libSceAudiodecCpuHevag", nullptr},
    {0x00E2, "libSceLoginDialog", nullptr},
    {0x00E3, "libSceLoginService", nullptr},
    {0x00E4, "libSceSigninDialog", nullptr},
    {0x00E5, "libSceVdecsw", nullptr},
    {0x00E6, "libSceCustomMusicCore", nullptr},
    {0x00E7, "libSceJson2", nullptr},
    {0x00E8, "libSceAudioLatencyEstimation", nullptr},
    {0x00E9, "libSceWkFontConfig", nullptr},
    {0x00EA, "libSceVorbisDec", nullptr},
    {0x00EB, "libSceHmdSetupDialog", nullptr},
    {0x00ED, "libSceVrTracker", nullptr},
    {0x00EE, "libSceContentDelete", nullptr},
    {0x00EF, "libSceImeBackend", nullptr},
    {0x00F0, "libSceNetCtlApDialog", nullptr},
    {0x00F1, "libScePlayGoDialog", nullptr},
    {0x00F2, "libSceSocialScreen", nullptr},
    {0x00F3, "libSceEditMp4", nullptr},
    {0x00F5, "libScePsmKitSystem", nullptr},
    {0x00F6, "libSceTextToSpeech", nullptr},
    {0x00F7, "libSceNpToolkit", nullptr},
    {0x00F8, "libSceCustomMusicService", nullptr},
    {0x00F9, "libSceClSysCallWrapper", nullptr},
    {0x00FA, "libSceSystemLogger", nullptr},
    {0x00FB, "libSceBluetoothHid", nullptr},
    {0x00FC, "libSceVideoDecoderArbitration", nullptr},
    {0x00FD, "libSceVrServiceDialog", nullptr},
    {0x00FE, "libSceJobManager", nullptr},
    {0x00FF, "libSceShareFactoryUtil", nullptr},
    {0x0100, "libSceSocialScreenDialog", nullptr},
    {0x0101, "libSceNpSnsDialog", nullptr},
    {0x0102, "libSceNpToolkit2", nullptr},
    {0x0103, "libSceSrcUtl", nullptr},
    {0x0104, "libSceDiscId", nullptr},
    {0x0105, "libSceNpUniversalDataSystem", nullptr},
    {0x0106, "libSceKeyboard", nullptr},
    {0x0107, "libSceGic", nullptr},
    {0x0108, "libScePlayReady2", nullptr},
    {0x0109, "libSceHdrScopes", nullptr},
    {0x010C, "libSceCesCs", nullptr},
    {0x010D, "libScePlayerInvitationDialog", nullptr},
    {0x0112, "libSceNpSessionSignaling", nullptr},
    {0x0113, "libSceNpEntitlementAccess", nullptr},
    {0x0115, "libSceNpCppWebApi", nullptr},
    {0x0116, "libSceHubAppUtil", nullptr},
    {0x011A, "libSceNpPartner001", nullptr},
    {0x012F, "libSceFontGs", nullptr},
    {0x0135, "libSceFontGsm", nullptr},
    {0x0138, "libSceNpPartnerSubscription", nullptr},
    {0x0139, "libSceNpAuthAuthorizedAppDialog", nullptr},
};
constexpr u32 kModuleCount = sizeof(kModules) / sizeof(kModules[0]);

std::mutex g_mutex;
u32 g_use_count[kModuleCount] = {}; // loads minus unloads, per entry of kModules

int IndexOf(u32 id) {
    for (u32 i = 0; i < kModuleCount; ++i) {
        if (kModules[i].id == id)
            return static_cast<int>(i);
    }
    return -1;
}

// Does this program implement the library (at least the function the game is known to import)?
bool ProvidedByHle(const SystemModule& module) {
    return module.probe_nid != nullptr && Hle::Find(module.library, module.probe_nid) != nullptr;
}

// int sceSysmoduleLoadModule(uint16_t id)
// Makes a system library available to the game. Returns 0, or 0x805A1000 for a number that names
// no library. Loading a library again only counts.
// Not covered: nothing is actually loaded or started; a library this program does not implement
// still loads successfully (as it would on a console), and the game's calls into it reach the
// logging stubs. That case is reported at Warn.
PS4_ABI s32 sceSysmoduleLoadModule(u32 id) {
    const int index = (id & 0x7FFFFFFFu) != 0 ? IndexOf(id) : -1;
    if (index < 0) {
        LOG_WARN("sysmodule", "sceSysmoduleLoadModule(%#x): no system library has this number", id);
        return kErrorInvalidId;
    }
    const SystemModule& module = kModules[index];
    u32 count;
    {
        std::lock_guard lock(g_mutex);
        count = ++g_use_count[index];
    }
    if (count > 1) {
        LOG_DEBUG("sysmodule", "sceSysmoduleLoadModule(%#x %s): already loaded, use count %u", id, module.library, count);
    } else if (ProvidedByHle(module)) {
        LOG_INFO("sysmodule", "sceSysmoduleLoadModule(%#x %s): provided by this program", id, module.library);
    } else {
        LOG_WARN("sysmodule", "sceSysmoduleLoadModule(%#x %s): not implemented by this program; reporting success, "
                 "calls into it will reach import stubs", id, module.library);
    }
    return 0;
}
HLE_FUNCTION("libSceSysmodule", "sceSysmoduleLoadModule", sceSysmoduleLoadModule);

// int sceSysmoduleUnloadModule(uint16_t id)
// Gives up one use of a library. Returns 0, 0x805A1000 for an unknown number, 0x805A1001 when the
// library is not loaded.
PS4_ABI s32 sceSysmoduleUnloadModule(u32 id) {
    const int index = (id & 0x7FFFFFFFu) != 0 ? IndexOf(id) : -1;
    if (index < 0) {
        LOG_WARN("sysmodule", "sceSysmoduleUnloadModule(%#x): no system library has this number", id);
        return kErrorInvalidId;
    }
    const SystemModule& module = kModules[index];
    u32 count;
    {
        std::lock_guard lock(g_mutex);
        if (g_use_count[index] == 0) {
            LOG_WARN("sysmodule", "sceSysmoduleUnloadModule(%#x %s): not loaded", id, module.library);
            return kErrorNotLoaded;
        }
        count = --g_use_count[index];
    }
    LOG_INFO("sysmodule", "sceSysmoduleUnloadModule(%#x %s): use count now %u", id, module.library, count);
    return 0;
}
HLE_FUNCTION("libSceSysmodule", "sceSysmoduleUnloadModule", sceSysmoduleUnloadModule);

} // namespace
