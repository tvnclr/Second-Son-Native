// SPDX-License-Identifier: GPL-3.0-or-later
// libSceSaveDataDialog: the system's save dialogs (a list of saves, a message with buttons, an
// error code, a progress bar), drawn by the PS4 over the game. Facts (layouts, values) from the
// PS4's interface as other projects document it; written here.
//
// The port asks the player in a window of its own (host/choice_dialog): the list of saves to load,
// save over or delete, and the game's questions. While it is open the dialog runs, as on the PS4;
// the answer (the save chosen, the button) goes back to the game. Messages without buttons, the
// progress bar and "finished" end at once. With save_dialog_window off (test runs without hands)
// every dialog ends at once with the answer a player most often gives: the save the list puts
// the focus on, OK, YES.
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "base/log.h"
#include "base/types.h"
#include "core/runtime.h"
#include "hle/hle.h"
#include "host/choice_dialog.h"
#include "host/gamepad.h"
#include "libs/savedata.h"
#include "libs/syslib_util.h"

namespace {

constexpr const char* kChannel = "lib.savedialog";

// CommonDialog: status and errors shared by the system's dialogs.
enum Status : u32 { kNone = 0, kInitialized = 1, kRunning = 2, kFinished = 3 };
constexpr s32 kErrNotInitialized = static_cast<s32>(0x80B80003);
constexpr s32 kErrAlreadyInitialized = static_cast<s32>(0x80B80004);
constexpr s32 kErrNotFinished = static_cast<s32>(0x80B80005);
constexpr s32 kErrInvalidState = static_cast<s32>(0x80B80006);
constexpr u32 kResultOk = 0, kResultCanceled = 1;
constexpr u32 kButtonNone = 0, kButtonYes = 1, kButtonNo = 2;

// SceSaveDataDialogParam: a 48-byte common header, then the size, the mode (1 list, 2 a
// message of the game, 3 a system message, 4 an error code, 5 a progress bar), the kind
// (1 save, 2 load, 3 delete), and pointers to what each mode shows, then the game's own value.
constexpr size_t kParamMode = 0x34, kParamDispType = 0x38, kParamItems = 0x48, kParamUserMessage = 0x50,
                 kParamSystemMessage = 0x58, kParamErrorCode = 0x60, kParamUserData = 0x70;
constexpr u32 kModeList = 1, kModeUserMessage = 2, kModeSystemMessage = 3, kModeErrorCode = 4;
constexpr u32 kKindSave = 1, kKindLoad = 2, kKindDelete = 3;
// SceSaveDataDialogItems: the saves to list (directory names), an optional "new save" entry, and
// where the focus starts (0 list head, 1 list tail, 2 first save, 3 last save, 4 newest save, 5
// oldest save, 6 the save named by focusPosDirName).
constexpr size_t kItemsDirNames = 0x10, kItemsDirCount = 0x18, kItemsNewItem = 0x20, kItemsFocus = 0x28,
                 kItemsFocusName = 0x30;
constexpr u32 kFocusListTail = 1, kFocusDataHead = 2, kFocusDataTail = 3, kFocusLatest = 4, kFocusOldest = 5,
              kFocusName = 6;
// SceSaveDataDialogNewItem: its title first.
constexpr size_t kNewItemTitle = 0x00;
// SceSaveDataDialogUserMessageParam: the buttons (0 OK, 1 YES/NO, 2 none, 3 OK/CANCEL), the kind
// of message, the text.
constexpr size_t kMessageButtons = 0x00, kMessageText = 0x08;
constexpr u32 kButtonsOk = 0, kButtonsYesNo = 1, kButtonsNone = 2, kButtonsOkCancel = 3;
// SceSaveDataDialogSystemMessageParam: what to say (1 no saves, 2 confirm, 3 overwrite, 4 no
// space, 5 progress, 6 corrupted, 7 finished, 8 no space but can go on, 10/11/13 corrupted and
// handled, 14 too large), and a value.
constexpr size_t kSystemType = 0x00;
constexpr size_t kDirNameSize = 32;

// SceSaveDataDialogResult.
struct Result {
    u32 mode;
    u32 result;    // 0 OK, 1 canceled by the user
    u32 button_id; // 1 OK or YES, 2 NO
    u32 padding;
    void* dir_name; // SceSaveDataDirName (32 bytes), filled with the save chosen in a list
    void* param;    // SceSaveDataParam (0x530 bytes), filled with that save's texts
    void* user_data;
    u8 reserved[32];
};
static_assert(sizeof(Result) == 72);

// SceSaveDataParam, as libs/savedata.cpp has it.
constexpr size_t kParamTitle = 0x000, kParamSubTitle = 0x080, kParamDetail = 0x100, kParamUserParam = 0x500,
                 kParamMtime = 0x508, kParamSize = 0x530;

std::mutex g_mutex;
bool g_initialized = false;
Status g_status = kNone;
u32 g_mode = 0;
void* g_user_data = nullptr;
u32 g_result = kResultOk, g_button = kButtonYes;
std::string g_dir_name; // the save chosen in a list ("" for a new one)
u64 g_opened = 0;       // dialogs opened so far: an answer for an older one is dropped

template <typename T>
T Read(const void* base, size_t offset) {
    T value{};
    std::memcpy(&value, static_cast<const u8*>(base) + offset, sizeof(T));
    return value;
}

std::wstring Widen(const std::string& text) {
    std::wstring wide;
    if (text.empty()) {
        return wide;
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    wide.resize(static_cast<size_t>(length > 0 ? length : 0));
    if (length > 0) {
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    }
    return wide;
}

// What a dialog asks and how each answer is read back.
struct Asked {
    Host::ChoiceDialog::Question question;
    bool ask = true;                 // false: it ends at once with the first answer
    std::vector<std::string> saves;  // a list: the save of each line ("" for a new save)
    u32 buttons = kButtonsOk;        // a message: its buttons
};

// The port's own words in these windows follow the game's text language: Portuguese when the game
// shows Portuguese (PS4 language numbers 16 and 17), English otherwise.
const wchar_t* Tr(const wchar_t* english, const wchar_t* portuguese) {
    const u32 language = Config::Get().game_language;
    return language == 16 || language == 17 ? portuguese : english;
}

std::wstring KindVerb(u32 kind) {
    return kind == kKindSave     ? Tr(L"Save", L"Salvar")
           : kind == kKindLoad   ? Tr(L"Load", L"Carregar")
           : kind == kKindDelete ? Tr(L"Delete", L"Apagar")
                                 : L"OK";
}

// The list of saves the game hands over: one line per save that exists (title, subtitle, date),
// a "new save" line first when it asks for one, and the focus where it asks.
Asked AskList(const void* param, u32 kind) {
    Asked asked;
    asked.question.title = L"Second Son - " + KindVerb(kind);
    asked.question.text = kind == kKindSave   ? Tr(L"Choose where to save the game.", L"Escolha onde salvar o jogo.")
                          : kind == kKindLoad ? Tr(L"Choose the save to load.", L"Escolha o save para carregar.")
                                              : Tr(L"Choose the save to delete.", L"Escolha o save para apagar.");
    asked.question.yes = KindVerb(kind);
    asked.question.no = Tr(L"Back", L"Voltar");
    const void* items = Read<const void*>(param, kParamItems);
    if (items == nullptr) {
        asked.ask = false;
        return asked;
    }
    const u8* names = Read<const u8*>(items, kItemsDirNames);
    const u32 count = names != nullptr ? Read<u32>(items, kItemsDirCount) : 0;
    const void* new_item = Read<const void*>(items, kItemsNewItem);
    if (kind == kKindSave && new_item != nullptr) {
        const char* title = Read<const char*>(new_item, kNewItemTitle);
        asked.saves.emplace_back();
        asked.question.items.push_back(std::wstring(Tr(L"(new save)  ", L"(novo save)  ")) + Widen(title != nullptr ? title : ""));
    }
    const size_t first_save = asked.saves.size();
    std::vector<s64> times;
    for (u32 i = 0; i < count && i < 4096; ++i) {
        const char* field = reinterpret_cast<const char*>(names + kDirNameSize * i);
        const std::string name(field, strnlen(field, kDirNameSize));
        const Libs::SaveData::Shown shown = Libs::SaveData::Describe(name);
        if (name.empty() || !shown.exists) {
            continue;
        }
        wchar_t when[64] = L"";
        const time_t seconds = static_cast<time_t>(shown.mtime);
        tm local{};
        if (localtime_s(&local, &seconds) == 0) {
            wcsftime(when, std::size(when), L"%d/%m/%Y %H:%M", &local);
        }
        // The date first, then what the game says of the save (its subtitle: where the story is);
        // the title is the game's name in every save.
        std::wstring line = std::wstring(when) + L"   " +
                            Widen(!shown.sub_title.empty() ? shown.sub_title : !shown.title.empty() ? shown.title : name);
        asked.saves.push_back(name);
        asked.question.items.push_back(line);
        times.push_back(shown.mtime);
    }
    if (asked.saves.empty()) {
        asked.question.text = Tr(L"There are no saves.", L"N\u00E3o h\u00E1 saves.");
        asked.question.no.clear();
        asked.question.yes = L"OK";
        return asked;
    }
    const u32 focus = Read<u32>(items, kItemsFocus);
    size_t at = 0;
    const size_t last_save = asked.saves.size() - 1;
    if (focus == kFocusListTail) {
        at = last_save;
    } else if (focus == kFocusDataHead) {
        at = first_save <= last_save ? first_save : 0;
    } else if (focus == kFocusDataTail) {
        at = last_save;
    } else if ((focus == kFocusLatest || focus == kFocusOldest) && !times.empty()) {
        size_t best = 0;
        for (size_t i = 1; i < times.size(); ++i) {
            best = (focus == kFocusLatest ? times[i] > times[best] : times[i] < times[best]) ? i : best;
        }
        at = first_save + best;
    } else if (focus == kFocusName) {
        const char* field = Read<const char*>(items, kItemsFocusName);
        const std::string wanted = field != nullptr ? std::string(field, strnlen(field, kDirNameSize)) : "";
        for (size_t i = 0; i < asked.saves.size(); ++i) {
            at = asked.saves[i] == wanted ? i : at;
        }
    }
    asked.question.focus = at;
    return asked;
}

Asked AskMessage(const void* param, u32 mode, u32 kind) {
    Asked asked;
    asked.question.title = L"Second Son";
    if (mode == kModeUserMessage) {
        const void* message = Read<const void*>(param, kParamUserMessage);
        const char* text = message != nullptr ? Read<const char*>(message, kMessageText) : nullptr;
        asked.buttons = message != nullptr ? Read<u32>(message, kMessageButtons) : kButtonsOk;
        asked.question.text = Widen(text != nullptr ? text : "");
        LOG_INFO(kChannel, "sceSaveDataDialogOpen: the game asks (kind %u, buttons %u): \"%.200s\"", kind,
                 asked.buttons, text != nullptr ? text : "");
    } else if (mode == kModeSystemMessage) {
        const void* message = Read<const void*>(param, kParamSystemMessage);
        const u32 type = message != nullptr ? Read<u32>(message, kSystemType) : 0;
        LOG_INFO(kChannel, "sceSaveDataDialogOpen: system message %u (kind %u)", type, kind);
        switch (type) {
        case 1: asked.question.text = Tr(L"There are no saves.", L"N\u00E3o h\u00E1 saves."); break;
        case 2:
            asked.question.text = kind == kKindSave   ? Tr(L"Save the game?", L"Salvar o jogo?")
                                  : kind == kKindLoad ? Tr(L"Load this save?", L"Carregar este save?")
                                                      : Tr(L"Delete this save?", L"Apagar este save?");
            asked.buttons = kButtonsYesNo;
            break;
        case 3:
            asked.question.text = Tr(L"Save over this save?", L"Salvar por cima deste save?");
            asked.buttons = kButtonsYesNo;
            break;
        case 4:
            asked.question.text = Tr(L"There is not enough space to save.", L"N\u00E3o h\u00E1 espa\u00E7o para salvar.");
            break;
        case 6: asked.question.text = Tr(L"This save is corrupted.", L"Este save est\u00E1 corrompido."); break;
        case 8:
            asked.question.text = Tr(L"There is not enough space to save. Continue anyway?",
                                     L"N\u00E3o h\u00E1 espa\u00E7o para salvar. Continuar mesmo assim?");
            asked.buttons = kButtonsYesNo;
            break;
        case 10:
        case 11:
        case 13:
            asked.question.text = Tr(L"The system dealt with a corrupted save.", L"O sistema tratou um save corrompido.");
            break;
        case 14: asked.question.text = Tr(L"The save is too big.", L"O save \u00E9 grande demais."); break;
        default: asked.ask = false; break; // 5 progress, 7 finished: they go by
        }
    } else { // an error code
        const void* error = Read<const void*>(param, kParamErrorCode);
        const u32 code = error != nullptr ? Read<u32>(error, 0) : 0;
        wchar_t text[96];
        std::swprintf(text, std::size(text), Tr(L"Save system error: 0x%08X.", L"Erro do sistema de saves: 0x%08X."), code);
        asked.question.text = text;
        LOG_INFO(kChannel, "sceSaveDataDialogOpen: error code %#x (kind %u)", code, kind);
    }
    if (asked.buttons == kButtonsNone) {
        asked.ask = false; // a message the game closes itself
    } else if (asked.buttons == kButtonsYesNo) {
        asked.question.yes = Tr(L"Yes", L"Sim");
        asked.question.no = Tr(L"No", L"N\u00E3o");
    } else if (asked.buttons == kButtonsOkCancel) {
        asked.question.no = Tr(L"Cancel", L"Cancelar");
    }
    return asked;
}

// The answer of a dialog, as the game reads it back.
void Answer(const Asked& asked, u32 mode, bool yes, size_t item) {
    if (mode == kModeList) {
        const bool chose = yes && !asked.saves.empty();
        g_result = chose ? kResultOk : kResultCanceled;
        g_button = chose ? kButtonYes : kButtonNone;
        g_dir_name = chose && item < asked.saves.size() ? asked.saves[item] : std::string();
    } else if (asked.buttons == kButtonsYesNo) {
        g_result = kResultOk;
        g_button = yes ? kButtonYes : kButtonNo;
        g_dir_name.clear();
    } else {
        g_result = yes ? kResultOk : kResultCanceled;
        g_button = yes ? kButtonYes : kButtonNone;
        g_dir_name.clear();
    }
}

} // namespace

PS4_ABI s32 sceSaveDataDialogInitialize() {
    std::lock_guard lock(g_mutex);
    if (g_initialized) {
        return kErrAlreadyInitialized;
    }
    g_initialized = true;
    g_status = kInitialized;
    SYSLIB_CALL(kChannel, "sceSaveDataDialogInitialize()");
    return 0;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogInitialize", sceSaveDataDialogInitialize);

// Opens a dialog: asked in a window while it runs, or answered at once (see the top of the file).
PS4_ABI s32 sceSaveDataDialogOpen(const void* param) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        return kErrNotInitialized;
    }
    if (param == nullptr || g_status == kRunning) {
        return kErrInvalidState;
    }
    g_mode = Read<u32>(param, kParamMode);
    const u32 kind = Read<u32>(param, kParamDispType);
    g_user_data = Read<void*>(param, kParamUserData);
    Asked asked;
    if (g_mode == kModeList) {
        asked = AskList(param, kind);
        LOG_INFO(kChannel, "sceSaveDataDialogOpen: a list of %zu save(s) (kind %u: %s), the focus on line %zu",
                 asked.saves.size(), kind, kind == kKindSave ? "save" : kind == kKindLoad ? "load" : "delete",
                 asked.question.focus);
    } else if (g_mode == kModeUserMessage || g_mode == kModeSystemMessage || g_mode == kModeErrorCode) {
        asked = AskMessage(param, g_mode, kind);
    } else {
        asked.ask = false; // the progress bar
        LOG_INFO(kChannel, "sceSaveDataDialogOpen: mode %u, kind %u; ends at once", g_mode, kind);
    }
    const u64 opened = ++g_opened;
    if (!asked.ask || !Config::Get().save_dialog_window) {
        // Without a window (test runs): nothing is deleted, and a save goes to a new one when the
        // list offers it, so that no save is lost to an answer nobody gave.
        // A delete is refused as a list and as a question ("Delete this save?" with YES/NO or OK/CANCEL).
        const bool keep = kind == kKindDelete && (g_mode == kModeList || asked.buttons == kButtonsYesNo ||
                                                  asked.buttons == kButtonsOkCancel);
        const size_t line = g_mode == kModeList && kind == kKindSave && !asked.saves.empty() && asked.saves[0].empty()
                                ? 0
                                : asked.question.focus;
        Answer(asked, g_mode, !keep, line);
        g_status = kFinished;
        if (g_mode == kModeList || asked.ask) {
            LOG_INFO(kChannel, "sceSaveDataDialogOpen: answered at once (%s%s)", g_dir_name.empty() ? "" : "save ",
                     !g_dir_name.empty() ? g_dir_name.c_str() : keep ? "NO/cancel" : "OK/YES");
        }
        return 0;
    }
    g_status = kRunning;
    Host::Gamepad::HeldBySystem(true);
    const u32 mode = g_mode;
    std::thread([asked = std::move(asked), mode, opened] {
        const Host::ChoiceDialog::Answer answer = Host::ChoiceDialog::Ask(asked.question);
        Host::Gamepad::HeldBySystem(false);
        std::lock_guard lock(g_mutex);
        if (opened != g_opened || g_status != kRunning) {
            return; // the game ended the dialog meanwhile
        }
        Answer(asked, mode, answer.yes, answer.item);
        g_status = kFinished;
        LOG_INFO(kChannel, "the dialog ended: result %u, button %u%s%s", g_result, g_button,
                 g_dir_name.empty() ? "" : ", save ", g_dir_name.c_str());
    }).detach();
    return 0;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogOpen", sceSaveDataDialogOpen);

PS4_ABI u32 sceSaveDataDialogUpdateStatus() {
    std::lock_guard lock(g_mutex);
    return g_status;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogUpdateStatus", sceSaveDataDialogUpdateStatus);

PS4_ABI s32 sceSaveDataDialogGetResult(Result* result) {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        return kErrNotInitialized;
    }
    if (result == nullptr) {
        return kErrInvalidState;
    }
    if (g_status != kFinished) {
        return kErrNotFinished;
    }
    result->mode = g_mode;
    result->result = g_result;
    result->button_id = g_button;
    result->user_data = g_user_data;
    if (g_mode == kModeList && result->dir_name != nullptr) {
        std::memset(result->dir_name, 0, kDirNameSize);
        std::memcpy(result->dir_name, g_dir_name.data(), std::min(g_dir_name.size(), kDirNameSize - 1));
    }
    if (g_mode == kModeList && result->param != nullptr && !g_dir_name.empty()) {
        const Libs::SaveData::Shown shown = Libs::SaveData::Describe(g_dir_name);
        u8* out = static_cast<u8*>(result->param);
        std::memset(out, 0, kParamSize);
        const auto copy = [&](size_t at, size_t room, const std::string& text) {
            std::memcpy(out + at, text.data(), std::min(text.size(), room - 1));
        };
        copy(kParamTitle, 128, shown.title);
        copy(kParamSubTitle, 128, shown.sub_title);
        copy(kParamDetail, 1024, shown.detail);
        std::memcpy(out + kParamUserParam, &shown.user_param, 4);
        std::memcpy(out + kParamMtime, &shown.mtime, 8);
    }
    return 0;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogGetResult", sceSaveDataDialogGetResult);

PS4_ABI s32 sceSaveDataDialogTerminate() {
    std::lock_guard lock(g_mutex);
    if (!g_initialized) {
        return kErrNotInitialized;
    }
    g_initialized = false;
    g_status = kNone;
    SYSLIB_CALL(kChannel, "sceSaveDataDialogTerminate()");
    return 0;
}
HLE_FUNCTION("libSceSaveDataDialog", "sceSaveDataDialogTerminate", sceSaveDataDialogTerminate);
