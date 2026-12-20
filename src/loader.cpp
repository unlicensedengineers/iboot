#include "ProcessorBind.h"
#include <iboot/loader.hpp>
#include <iboot/COFF.hpp>
#include <iboot/memory.hpp>
#include <iboot/lz4.hpp>
#include <iboot/splash.hpp>
#include <iboot/troubleshoot.hpp>

#include <UEFI/Uefi.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/EdidActive.h>
#include <Protocol/EdidDiscovered.h>
#include <Guid/FileInfo.h>

static EFI_GUID gEfiLoadedImageProtocolGuid      = EFI_LOADED_IMAGE_PROTOCOL_GUID;
static EFI_GUID gEfiSimpleFileSystemProtocolGuid  = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
static EFI_GUID gEfiFileInfoGuid                  = EFI_FILE_INFO_ID;
static EFI_GUID gEfiGraphicsOutputProtocolGuid    = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
static EFI_GUID gEfiEdidActiveProtocolGuid        = EFI_EDID_ACTIVE_PROTOCOL_GUID;
static EFI_GUID gEfiEdidDiscoveredProtocolGuid    = EFI_EDID_DISCOVERED_PROTOCOL_GUID;

namespace {

// ---- the boot screen ---------------------------------------------------------
//
// Nothing is printed while it shows: the messages go to a backlog, which Esc
// (polled while files are read) puts on the screen, as do a failure and
// splash=off in the configuration.

struct Splash {
    bool on;          // drawn
    bool details;     // the text is on the screen
    bool quiet;       // messages held back
    int permille;
    iboot::splash::Target target;
};
Splash gSplash = { false, false, true, 0, {} };
CHAR16 gBacklog[6144];
UINTN gBacklogLength = 0;
CHAR16 gLastLine[160];

void ConOut(EFI_SYSTEM_TABLE* st, const CHAR16* text) {
    if (st && st->ConOut) st->ConOut->OutputString(st->ConOut, (CHAR16*)text);
}

void ConOut(EFI_SYSTEM_TABLE* st, const wchar_t* text) {
    ConOut(st, (const CHAR16*)text);
}

void ShowDetails(EFI_SYSTEM_TABLE* st) {
    if (gSplash.details) return;
    gSplash.details = true;
    gSplash.quiet = false;
    if (gSplash.on) {
        // (the firmware's ClearScreen clears its text area only)
        iboot::splash::fill(gSplash.target, 0, 0, gSplash.target.width, gSplash.target.height, 0, 0, 0);
    }
    if (st && st->ConOut) {
        st->ConOut->ClearScreen(st->ConOut);
        gBacklog[gBacklogLength] = 0;
        ConOut(st, gBacklog);
    }
}

void SplashProgress(int permille) {
    if (!gSplash.on || gSplash.details || permille <= gSplash.permille) return;
    gSplash.permille = permille;
    iboot::splash::spinner(gSplash.target, permille);
}

// ZandexBootLook: "light" or "dark", set by the settings service when someone
// changes the mode (the same GUID there). Missing, or unreadable: dark.
EFI_GUID gZandexVendorGuid = { 0x5a1d3e9c, 0x7b42, 0x4c8e, { 0x9f, 0x16, 0x2a, 0x0d, 0x6e, 0x8b, 0x3c, 0x71 } };

bool BootLookIsLight(EFI_SYSTEM_TABLE* st) {
    if (!st || !st->RuntimeServices) return false;
    char value[16] = {};
    UINTN size = sizeof(value) - 1;
    UINT32 attributes = 0;
    const EFI_STATUS status = st->RuntimeServices->GetVariable((CHAR16*)L"ZandexBootLook", &gZandexVendorGuid, &attributes,
                                                               &size, value);
    return !EFI_ERROR(status) && size >= 5 && value[0] == 'l' && value[1] == 'i' && value[2] == 'g' && value[3] == 'h' &&
           value[4] == 't';
}

// ---- Troubleshoot (F9) ------------------------------------------------------
//
// ZandexBootTries counts the starts since an update was installed that did
// not reach the desktop (update-manager sets it back to 0 once the system
// has been up a while). It is counted only while \EFI\InstantOS\previous
// exists (update-manager writes it with an update's boot files): then a
// previous version is kept and Go back can bring it back. After two such
// starts the menu opens by itself with Go back chosen and 30 s to go.

UINT8 BootTries(EFI_SYSTEM_TABLE* st) {
    UINT8 value = 0;
    UINTN size = 1;
    UINT32 attributes = 0;
    if (EFI_ERROR(st->RuntimeServices->GetVariable((CHAR16*)L"ZandexBootTries", &gZandexVendorGuid, &attributes, &size,
                                                   &value)))
        return 0;
    return value;
}

void SetBootTries(EFI_SYSTEM_TABLE* st, UINT8 value) {
    st->RuntimeServices->SetVariable((CHAR16*)L"ZandexBootTries", &gZandexVendorGuid,
                                     EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
                                         EFI_VARIABLE_RUNTIME_ACCESS,
                                     1, &value);
}

EFI_GUID gGlobalVariableGuid = { 0x8be4df61, 0x93ca, 0x11d2, { 0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c } };

// Whether the firmware can be asked to open its own settings at the next start.
bool FirmwareUiSupported(EFI_SYSTEM_TABLE* st) {
    UINT64 value = 0;
    UINTN size = sizeof(value);
    UINT32 attributes = 0;
    if (EFI_ERROR(st->RuntimeServices->GetVariable((CHAR16*)L"OsIndicationsSupported", &gGlobalVariableGuid,
                                                   &attributes, &size, &value)))
        return false;
    return (value & EFI_OS_INDICATIONS_BOOT_TO_FW_UI) != 0;
}

void RestartToFirmware(EFI_SYSTEM_TABLE* st) {
    UINT64 value = 0;
    UINTN size = sizeof(value);
    UINT32 attributes = 0;
    if (EFI_ERROR(st->RuntimeServices->GetVariable((CHAR16*)L"OsIndications", &gGlobalVariableGuid, &attributes, &size,
                                                   &value)))
        value = 0;
    value |= EFI_OS_INDICATIONS_BOOT_TO_FW_UI;
    st->RuntimeServices->SetVariable((CHAR16*)L"OsIndications", &gGlobalVariableGuid,
                                     EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
                                         EFI_VARIABLE_RUNTIME_ACCESS,
                                     sizeof(value), &value);
    st->RuntimeServices->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, nullptr);
}

// The menu; returns the item chosen (Continue for Esc).
int RunTroubleshoot(EFI_SYSTEM_TABLE* st, iboot::troubleshoot::State s) {
    using namespace iboot::troubleshoot;
    if (!gSplash.on) {
        // no picture to draw on (splash=off, no GOP): continue as asked
        return Continue;
    }
    iboot::troubleshoot::draw(gSplash.target, s);
    int tenths = 0;
    for (;;) {
        EFI_INPUT_KEY key;
        bool changed = false;
        while (st->ConIn && !EFI_ERROR(st->ConIn->ReadKeyStroke(st->ConIn, &key))) {
            if (s.countdown >= 0) {
                s.countdown = -1;   // someone is here: no more counting
                changed = true;
            }
            if (key.ScanCode == SCAN_ESC) return Continue;
            if (key.UnicodeChar == L'\r') return s.selected;
            const int step = key.ScanCode == SCAN_UP ? -1 : key.ScanCode == SCAN_DOWN ? 1 : 0;
            if (step) {
                int next = s.selected;
                for (int n = 0; n < kItemCount; ++n) {
                    next = (next + step + kItemCount) % kItemCount;
                    if (enabled(s, next)) break;
                }
                s.selected = next;
                changed = true;
            }
        }
        if (s.countdown >= 0 && ++tenths % 10 == 0) {
            if (--s.countdown < 0) return GoBack;
            changed = true;
        }
        if (changed) iboot::troubleshoot::draw(gSplash.target, s);
        st->BootServices->Stall(100000);
    }
}

void PollEscape(EFI_SYSTEM_TABLE* st) {
    if (!gSplash.on || gSplash.details || !st->ConIn) return;
    EFI_INPUT_KEY key;
    while (!EFI_ERROR(st->ConIn->ReadKeyStroke(st->ConIn, &key))) {
        if (key.ScanCode == SCAN_ESC) {
            ShowDetails(st);
            return;
        }
    }
}

// ---- the framebuffer's mode -------------------------------------------------
//
// On a real PC the screen should run at the monitor's own resolution: the
// firmware often leaves GOP at 1024x768 (or 800x600), which the monitor then
// stretches and blurs. So, in this order:
//   video=firmware      keep the firmware's mode
//   video=max           the largest mode GOP offers
//   video=WxH           that mode, when GOP offers it
//   (no video=) on real hardware: the monitor's native mode from its EDID (the
//       first detailed timing), else the largest offered mode within it, else
//       the largest offered mode; under a hypervisor (QEMU, the tests):
//       1280x720, else the largest 16:9 mode, else the firmware's.
// What GOP offered and chose, and the EDID's size, are added to the boot
// configuration (gop=..., edid=...), so the kernel log shows them.

bool Is16By9(UINT32 width, UINT32 height) {
    return height != 0 && width * 9 == height * 16;
}

// A virtual machine: CPUID's hypervisor bit, or (WHPX sets no such bit) a
// virtual machine's firmware: OVMF says "EDK II", VMware, VirtualBox, bhyve
// and Parallels name themselves.
bool StartsWith(const CHAR16* text, const char* prefix) {
    if (!text) {
        return false;
    }
    for (UINTN i = 0; prefix[i]; ++i) {
        if (text[i] != static_cast<CHAR16>(prefix[i])) {
            return false;
        }
    }
    return true;
}

bool UnderHypervisor(EFI_SYSTEM_TABLE* st) {
    UINT32 eax = 1;
    UINT32 ebx = 0;
    UINT32 ecx = 0;
    UINT32 edx = 0;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    if ((ecx >> 31) & 1u) {
        return true;
    }
    const CHAR16* vendor = st->FirmwareVendor;
    return StartsWith(vendor, "EDK II") || StartsWith(vendor, "VMware") || StartsWith(vendor, "innotek") ||
           StartsWith(vendor, "BHYVE") || StartsWith(vendor, "Parallels");
}

// The value of `key` in the boot configuration ("video=max"); the last wins.
bool ConfigValue(const char* config, const char* key, char* out, UINTN cap) {
    UINTN keyLength = 0;
    while (key[keyLength]) {
        ++keyLength;
    }
    bool found = false;
    for (UINTN i = 0; config[i];) {
        while (config[i] == ' ') {
            ++i;
        }
        const UINTN word = i;
        while (config[i] && config[i] != ' ') {
            ++i;
        }
        bool match = i - word > keyLength && config[word + keyLength] == '=';
        for (UINTN k = 0; match && k < keyLength; ++k) {
            match = config[word + k] == key[k];
        }
        if (match) {
            UINTN n = 0;
            for (UINTN v = word + keyLength + 1; v < i && n + 1 < cap; ++v) {
                out[n++] = config[v];
            }
            out[n] = 0;
            found = true;
        }
    }
    return found;
}

// "1920x1080" -> 1920, 1080.
bool ParseSize(const char* text, UINT32* width, UINT32* height) {
    UINT32 w = 0;
    UINT32 h = 0;
    UINTN i = 0;
    while (text[i] >= '0' && text[i] <= '9') {
        w = w * 10 + static_cast<UINT32>(text[i++] - '0');
    }
    if (text[i] != 'x' && text[i] != 'X') {
        return false;
    }
    ++i;
    while (text[i] >= '0' && text[i] <= '9') {
        h = h * 10 + static_cast<UINT32>(text[i++] - '0');
    }
    if (text[i] != 0 || w == 0 || h == 0) {
        return false;
    }
    *width = w;
    *height = h;
    return true;
}

// The monitor's native size: the first detailed timing descriptor of its EDID.
bool EdidNativeSize(EFI_BOOT_SERVICES* bs, UINT32* width, UINT32* height) {
    EFI_GUID* guids[2] = { &gEfiEdidActiveProtocolGuid, &gEfiEdidDiscoveredProtocolGuid };
    for (EFI_GUID* guid : guids) {
        EFI_EDID_ACTIVE_PROTOCOL* edid = nullptr;   // the same layout for both
        if (EFI_ERROR(bs->LocateProtocol(guid, nullptr, (void**)&edid)) || !edid || !edid->Edid ||
            edid->SizeOfEdid < 128) {
            continue;
        }
        const UINT8* e = edid->Edid;
        const UINT8* dtd = e + 54;
        if (dtd[0] == 0 && dtd[1] == 0) {
            continue;   // not a timing (a display descriptor)
        }
        const UINT32 w = dtd[2] | ((dtd[4] & 0xF0u) << 4);
        const UINT32 h = dtd[5] | ((dtd[7] & 0xF0u) << 4);
        if (w >= 320 && h >= 200) {
            *width = w;
            *height = h;
            return true;
        }
    }
    return false;
}

void AppendText(char* out, UINTN cap, const char* text) {
    UINTN at = 0;
    while (at < cap && out[at]) {
        ++at;
    }
    for (UINTN i = 0; text[i] && at + 1 < cap; ++i) {
        out[at++] = text[i];
    }
    if (at < cap) {
        out[at] = 0;
    }
}

void AppendNumber(char* out, UINTN cap, UINT32 value) {
    char digits[12];
    int n = 0;
    do {
        digits[n++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value && n < 11);
    char text[12];
    for (int k = 0; k < n; ++k) {
        text[k] = digits[n - 1 - k];
    }
    text[n] = 0;
    AppendText(out, cap, text);
}

void ChooseFramebufferMode(EFI_SYSTEM_TABLE* st, EFI_GRAPHICS_OUTPUT_PROTOCOL* gop, const char* config,
                           char* report, UINTN reportCap) {
    if (!gop || !gop->Mode) {
        return;
    }
    EFI_BOOT_SERVICES* bs = st->BootServices;
    char video[24] = {};
    ConfigValue(config, "video", video, sizeof(video));
    UINT32 wantW = 0;
    UINT32 wantH = 0;
    const bool firmware = video[0] == 'f';
    const bool largest = video[0] == 'm';
    const bool exact = ParseSize(video, &wantW, &wantH);
    const bool virtualMachine = UnderHypervisor(st);
    UINT32 nativeW = 0;
    UINT32 nativeH = 0;
    const bool haveNative = EdidNativeSize(bs, &nativeW, &nativeH);

    const UINT32 current = gop->Mode->Mode;
    UINT32 best = current;
    UINT64 bestScore = 0;
    report[0] = 0;
    AppendText(report, reportCap, "gop=");
    for (UINT32 modeIndex = 0; modeIndex < gop->Mode->MaxMode; ++modeIndex) {
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION* info = nullptr;
        UINTN infoSize = 0;
        if (EFI_ERROR(gop->QueryMode(gop, modeIndex, &infoSize, &info)) || !info) {
            continue;
        }
        const UINT32 w = info->HorizontalResolution;
        const UINT32 h = info->VerticalResolution;
        const bool usable = info->PixelFormat != PixelBltOnly;
        bs->FreePool(info);
        if (modeIndex != 0) {
            AppendText(report, reportCap, ",");
        }
        AppendNumber(report, reportCap, w);
        AppendText(report, reportCap, "x");
        AppendNumber(report, reportCap, h);
        if (!usable || firmware) {
            continue;
        }
        // A score per rule; the highest wins (0: not a candidate).
        const UINT64 pixels = static_cast<UINT64>(w) * h;
        UINT64 score = 0;
        if (exact) {
            score = w == wantW && h == wantH ? 1 : 0;
        } else if (largest) {
            score = pixels;
        } else if (virtualMachine) {
            score = (w == 1280 && h == 720) ? (1ull << 62) : Is16By9(w, h) ? pixels : 0;
        } else if (haveNative) {
            score = (w == nativeW && h == nativeH) ? (1ull << 62)
                  : (w <= nativeW && h <= nativeH) ? (1ull << 40) + pixels : pixels;
        } else {
            score = pixels;
        }
        if (score > bestScore) {
            bestScore = score;
            best = modeIndex;
        }
    }
    if (haveNative) {
        AppendText(report, reportCap, " edid=");
        AppendNumber(report, reportCap, nativeW);
        AppendText(report, reportCap, "x");
        AppendNumber(report, reportCap, nativeH);
    }
    if (bestScore != 0 && best != current && EFI_ERROR(gop->SetMode(gop, best))) {
        if (st->ConOut) {
            st->ConOut->OutputString(st->ConOut, (CHAR16*)L"[iBoot] Warning: failed to switch GOP framebuffer mode\r\n");
        }
    }
    AppendText(report, reportCap, " gopmode=");
    AppendNumber(report, reportCap, gop->Mode->Info ? gop->Mode->Info->HorizontalResolution : 0);
    AppendText(report, reportCap, "x");
    AppendNumber(report, reportCap, gop->Mode->Info ? gop->Mode->Info->VerticalResolution : 0);
}
}

namespace {
void AppendConfig(char* config, UINTN cap, const char* text, UINTN length) {
    UINTN at = 0;
    while (at < cap && config[at] != 0) {
        ++at;
    }
    if (at != 0 && at + 1 < cap) {
        config[at++] = ' ';
    }
    bool comment = false;
    for (UINTN i = 0; i < length && at + 1 < cap; ++i) {
        char c = text[i];
        if (c == '\n' || c == '\r') {
            comment = false;
            c = ' ';
        } else if (c == '#') {
            comment = true;
        }
        if (comment || c == 0) {
            continue;
        }
        if (c == '\t') {
            c = ' ';
        }
        config[at++] = c;
    }
    config[at] = 0;
}

bool LoadOptionsText(EFI_LOADED_IMAGE_PROTOCOL* image, char* out, UINTN cap) {
    out[0] = 0;
    if (!image || !image->LoadOptions || image->LoadOptionsSize < 4) {
        return false;
    }
    const CHAR16* wide = (const CHAR16*)image->LoadOptions;
    const UINTN count = image->LoadOptionsSize / sizeof(CHAR16);
    UINTN n = 0;
    bool hasEquals = false;
    for (UINTN i = 0; i < count; ++i) {
        const CHAR16 c = wide[i];
        if (c == 0) {
            break;
        }
        if ((c < 0x20 && c != '\t') || c > 0x7E) {
            return false;   // not text
        }
        hasEquals = hasEquals || c == '=';
        if (n + 1 < cap) {
            out[n++] = (char)c;
        }
    }
    out[n] = 0;
    return hasEquals;
}

// A path from the configuration (`key=\EFI\InstantOS\kernel.efi`, the last
// one wins) as the volume-relative UEFI path OpenBootFile takes; false
// without one. The installer's boot entry names its kernel and INITRD so.
bool ConfigPath(const char* config, const char* key, CHAR16* out, UINTN cap) {
    UINTN keyLength = 0;
    while (key[keyLength] != 0) {
        ++keyLength;
    }
    bool found = false;
    for (UINTN i = 0; config[i] != 0;) {
        while (config[i] == ' ') {
            ++i;
        }
        const UINTN word = i;
        while (config[i] != 0 && config[i] != ' ') {
            ++i;
        }
        bool match = i - word > keyLength + 1 && config[word + keyLength] == '=';
        for (UINTN k = 0; match && k < keyLength; ++k) {
            match = config[word + k] == key[k];
        }
        if (!match) {
            continue;
        }
        UINTN from = word + keyLength + 1;
        while (from < i && (config[from] == '\\' || config[from] == '/')) {
            ++from;
        }
        UINTN n = 0;
        for (UINTN v = from; v < i && n + 1 < cap; ++v) {
            out[n++] = (CHAR16)(config[v] == '/' ? '\\' : config[v]);
        }
        out[n] = 0;
        found = n > 0;
    }
    return found;
}
}  // namespace

void KernelLoader::Print(EFI_SYSTEM_TABLE* st, const wchar_t* msg) {
    // Kept for the details and a failure: the backlog, and the last line
    // without its "[iBoot] " (a failure's reason).
    const CHAR16* text = (const CHAR16*)msg;
    for (UINTN i = 0; text[i] && gBacklogLength + 1 < sizeof(gBacklog) / sizeof(gBacklog[0]); ++i) {
        gBacklog[gBacklogLength++] = text[i];
    }
    // Whole lines (a message may come in pieces): each one ended becomes
    // the last line, without its "[iBoot] ", unless it is boot.cpp's own
    // after a failure (not the reason).
    static CHAR16 line[160];
    static UINTN lineLength = 0;
    for (UINTN i = 0; text[i]; ++i) {
        if (text[i] == L'\r') continue;
        if (text[i] != L'\n') {
            if (lineLength + 1 < 160) line[lineLength++] = text[i];
            continue;
        }
        line[lineLength] = 0;
        UINTN from = 0;
        if (line[0] == L'[') {
            while (line[from] && line[from] != L']') ++from;
            if (line[from] == L']') ++from;
            while (line[from] == L' ') ++from;
        }
        const bool generic = (line[from] == L'E' && line[from + 1] == L'r' && line[from + 2] == L'r') ||
                             (line[from] == L'K' && line[from + 1] == L'e' && line[from + 2] == L'r');
        if (!generic && line[from]) {
            UINTN n = 0;
            for (UINTN k = from; line[k] && n + 1 < 160; ++k) gLastLine[n++] = line[k];
            gLastLine[n] = 0;
        }
        lineLength = 0;
    }
    if (!gSplash.quiet) ConOut(st, text);
}

void KernelLoader::ShowFailure(EFI_SYSTEM_TABLE* st, EFI_STATUS status) {
    (void)status;
    EFI_BOOT_SERVICES* bs = st->BootServices;
    if (!gSplash.on) {
        ShowDetails(st);   // (the messages, if any were held back)
        gSplash.quiet = false;
        ConOut(st, L"\r\nZandex couldn't start. Press Enter to restart.\r\n");
    } else if (!gSplash.details) {
        // 09c: the mark dimmed, what happened in a line, what to do.
        // Always the dark look: the firmware's text under it is white on black.
        using namespace iboot::splash;
        Target t = gSplash.target;
        t.light = false;
        fill(t, 0, 0, t.width, t.height, kDark.background);
        const Layout l = layout(t.width, t.height);
        picture(t, kMarkPixels, kMarkWidth, kMarkHeight, l.markX, l.markY - t.height / 10, mix(kDark.background, kDark.mark, 128));
        UINTN cols = 80, rows = 25;
        if (st->ConOut->Mode) st->ConOut->QueryMode(st->ConOut, st->ConOut->Mode->Mode, &cols, &rows);
        st->ConOut->EnableCursor(st->ConOut, FALSE);
        const CHAR16* lines[3] = { (const CHAR16*)L"Zandex couldn't start",
                                   gLastLine[0] ? (const CHAR16*)gLastLine : (const CHAR16*)L"A boot file is missing.",
                                   (const CHAR16*)L"Enter restarts  -  Esc shows the details  -  restarting in 30 s" };
        const UINTN row0 = rows * 52 / 100;
        for (UINTN i = 0; i < 3; ++i) {
            UINTN length = 0;
            while (lines[i][length]) ++length;
            st->ConOut->SetCursorPosition(st->ConOut, length < cols ? (cols - length) / 2 : 0, row0 + i * 2);
            ConOut(st, lines[i]);
        }
        gSplash.quiet = false;
    }
    // Enter restarts, Esc shows the details; 30 s without a key restarts
    // (but not once the details are up: someone is reading them).
    for (UINTN tenths = 0;; ++tenths) {
        EFI_INPUT_KEY key;
        while (st->ConIn && !EFI_ERROR(st->ConIn->ReadKeyStroke(st->ConIn, &key))) {
            if (key.UnicodeChar == L'\r') st->RuntimeServices->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, nullptr);
            if (key.ScanCode == SCAN_ESC && gSplash.on && !gSplash.details) {
                ShowDetails(st);
                ConOut(st, L"\r\nZandex couldn't start. Press Enter to restart.\r\n");
            }
        }
        if (tenths >= 300 && !gSplash.details) st->RuntimeServices->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, nullptr);
        bs->Stall(100000);
    }
}

// The path of iboot.cfg in the directory this iboot was loaded from (the file
// path nodes of its device path, "\EFI\X\iboot.efi" -> "EFI\X\iboot.cfg").
static bool OwnConfigPath(EFI_LOADED_IMAGE_PROTOCOL* image, CHAR16* out, UINTN cap) {
    const UINT8* p = (const UINT8*)image->FilePath;
    if (p == nullptr) return false;
    UINTN n = 0;
    for (int node = 0; node < 64; ++node) {
        const UINT8 type = p[0], subType = p[1];
        const UINTN length = (UINTN)p[2] | ((UINTN)p[3] << 8);
        if (type == 0x7f || length < 4) break;          // end of the path
        if (type == 0x04 && subType == 0x04) {           // MEDIA_FILEPATH_DP
            if (n > 0 && out[n - 1] != L'\\') {
                if (n + 1 >= cap) return false;
                out[n++] = L'\\';
            }
            for (UINTN i = 0; 4 + 2 * i + 1 < length; ++i) {
                CHAR16 c = (CHAR16)(p[4 + 2 * i] | (p[4 + 2 * i + 1] << 8));   // nodes need not be aligned
                if (c == 0) break;
                if (c == L'/') c = L'\\';
                if (n == 0 && c == L'\\') continue;
                if (n + 1 >= cap) return false;
                out[n++] = c;
            }
        }
        p += length;
    }
    while (n > 0 && out[n - 1] != L'\\') --n;            // drop the file's own name
    if (n == 0) return false;
    const wchar_t* name = L"iboot.cfg";
    for (UINTN i = 0; name[i] != 0; ++i) {
        if (n + 1 >= cap) return false;
        out[n++] = name[i];
    }
    out[n] = 0;
    return true;
}

EFI_STATUS KernelLoader::OpenBootFile(EFI_HANDLE ImageHandle,
                                         EFI_SYSTEM_TABLE* st,
                                         const wchar_t* path,
                                         EFI_FILE_PROTOCOL** outFile,
                                         UINT64* outSize) {
    EFI_BOOT_SERVICES* bs = st->BootServices;

    EFI_LOADED_IMAGE_PROTOCOL* loadedImage = nullptr;
    EFI_STATUS status = bs->HandleProtocol(ImageHandle,
                                           &gEfiLoadedImageProtocolGuid,
                                           (void**)&loadedImage);
    if (EFI_ERROR(status)) {
        Print(st, L"[iBoot] HandleProtocol(LoadedImage) failed\r\n");
        return status;
    }

    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL* fs = nullptr;
    status = bs->HandleProtocol(loadedImage->DeviceHandle,
                                &gEfiSimpleFileSystemProtocolGuid,
                                (void**)&fs);
    if (EFI_ERROR(status)) {
        Print(st, L"[iBoot] HandleProtocol(SimpleFileSystem) failed\r\n");
        return status;
    }

    EFI_FILE_PROTOCOL* root = nullptr;
    status = fs->OpenVolume(fs, &root);
    if (EFI_ERROR(status)) {
        Print(st, L"[iBoot] OpenVolume failed\r\n");
        return status;
    }

    EFI_FILE_PROTOCOL* kernelFile = nullptr;
    status = root->Open(root, &kernelFile,
                        (CHAR16*)path,
                        EFI_FILE_MODE_READ,
                        0);
    if (EFI_ERROR(status)) {
        root->Close(root);
        return status;
    }

    UINTN infoSize = sizeof(EFI_FILE_INFO) + 256;
    EFI_FILE_INFO* info = nullptr;
    status = bs->AllocatePool(EfiLoaderData, infoSize, (void**)&info);
    if (EFI_ERROR(status)) {
        kernelFile->Close(kernelFile);
        root->Close(root);
        return status;
    }

    status = kernelFile->GetInfo(kernelFile, &gEfiFileInfoGuid, &infoSize, info);
    if (EFI_ERROR(status)) {
        Print(st, L"[iBoot] GetInfo on kernel file failed\r\n");
        bs->FreePool(info);
        kernelFile->Close(kernelFile);
        root->Close(root);
        return status;
    }

    *outSize = info->FileSize;
    bs->FreePool(info);
    root->Close(root);

    *outFile = kernelFile;
    return EFI_SUCCESS;
}

EFI_STATUS KernelLoader::ReadFile(EFI_SYSTEM_TABLE* st,
                                   EFI_FILE_PROTOCOL* file,
                                   UINT64 size,
                                   void** outBuffer,
                                   int fromPermille,
                                   int toPermille) {
    EFI_BOOT_SERVICES* bs = st->BootServices;

    void* buf = nullptr;
    EFI_STATUS status = bs->AllocatePool(EfiLoaderData, (UINTN)size, &buf);
    if (EFI_ERROR(status)) return status;

    // In 4 MiB pieces, so the boot screen's bar moves and Esc is seen.
    constexpr UINT64 kPiece = 4 * 1024 * 1024;
    UINT64 done = 0;
    while (done < size) {
        UINTN readSize = (UINTN)(size - done < kPiece ? size - done : kPiece);
        status = file->Read(file, &readSize, (UINT8*)buf + done);
        if (EFI_ERROR(status) || readSize == 0) {
            bs->FreePool(buf);
            return EFI_ERROR(status) ? status : EFI_END_OF_FILE;
        }
        done += readSize;
        if (fromPermille >= 0) {
            SplashProgress(fromPermille + (int)((toPermille - fromPermille) * done / size));
        }
        PollEscape(st);
    }

    *outBuffer = buf;
    return EFI_SUCCESS;
}

EFI_STATUS KernelLoader::LoadAndBoot(EFI_HANDLE ImageHandle,
                                      EFI_SYSTEM_TABLE* st) {

    EFI_LOADED_IMAGE_PROTOCOL* loadedImage;

    EFI_GUID loadedImageProtocol = EFI_LOADED_IMAGE_PROTOCOL_GUID;

    st->BootServices->HandleProtocol(
        ImageHandle,
        &loadedImageProtocol,
        (void**)&loadedImage
    );
    UINT64 runtime_base = (UINT64)loadedImage->ImageBase;

    EFI_BOOT_SERVICES* bs = st->BootServices;

    // The boot configuration: iboot.cfg, then the load options (Limine's cmdline).
    static char bootConfig[1024];
    bootConfig[0] = 0;
    {
        EFI_FILE_PROTOCOL* cfgFile = nullptr;
        UINT64 cfgSize = 0;
        // iboot.cfg beside this iboot, so a second copy (a live boot such as
        // \EFI\ZandexLive\, whose iboot.cfg says root=none and names its own
        // kernel and INITRD) has settings of its own; else \EFI\InstantOS's.
        static wchar_t ownCfg[260];
        const bool haveOwn = OwnConfigPath(loadedImage, (CHAR16*)ownCfg, 260);
        const bool ownRead = haveOwn && !EFI_ERROR(OpenBootFile(ImageHandle, st, ownCfg, &cfgFile, &cfgSize));
        if (ownRead ||
            !EFI_ERROR(OpenBootFile(ImageHandle, st, L"EFI\\InstantOS\\iboot.cfg", &cfgFile, &cfgSize))) {
            void* cfgBuf = nullptr;
            if (cfgSize > 0 && cfgSize < 64 * 1024 && !EFI_ERROR(ReadFile(st, cfgFile, cfgSize, &cfgBuf))) {
                AppendConfig(bootConfig, sizeof(bootConfig), (const char*)cfgBuf, (UINTN)cfgSize);
                bs->FreePool(cfgBuf);
                // tools/install-live-esp.ps1 looks for this text to know an
                // iboot reads the iboot.cfg beside itself.
                Print(st, ownRead ? L"[iBoot] iboot.cfg beside iboot read.\r\n" : L"[iBoot] iboot.cfg read.\r\n");
            }
            cfgFile->Close(cfgFile);
        }
        char options[sizeof(bootConfig)];
        if (LoadOptionsText(loadedImage, options, sizeof(options))) {
            UINTN length = 0;
            while (options[length] != 0) {
                ++length;
            }
            AppendConfig(bootConfig, sizeof(bootConfig), options, length);
            Print(st, L"[iBoot] load options read.\r\n");
        }
    }

    // The kernel and the INITRD: \EFI\BOOT's unless the configuration names
    // others (kernel=, initrd=; an installed system's boot entry does).
    static wchar_t kernelPath[260];
    static wchar_t initrdPath[260];
    if (!ConfigPath(bootConfig, "kernel", (CHAR16*)kernelPath, 260)) {
        const wchar_t* d = L"EFI\\BOOT\\INSTANTOS.EFI";
        UINTN n = 0;
        while (d[n] != 0) { kernelPath[n] = d[n]; ++n; }
        kernelPath[n] = 0;
    }
    if (!ConfigPath(bootConfig, "initrd", (CHAR16*)initrdPath, 260)) {
        const wchar_t* d = L"EFI\\BOOT\\INITRD";
        UINTN n = 0;
        while (d[n] != 0) { initrdPath[n] = d[n]; ++n; }
        initrdPath[n] = 0;
    }

    // The screen's mode now, then the boot screen over it (splash=off keeps
    // the text).
    Framebuffer fb = {};
    EFI_GRAPHICS_OUTPUT_PROTOCOL* gop = nullptr;
    static char videoReport[320];
    videoReport[0] = 0;
    if (!EFI_ERROR(bs->LocateProtocol(&gEfiGraphicsOutputProtocolGuid, nullptr, (void**)&gop))) {
        ChooseFramebufferMode(st, gop, bootConfig, videoReport, sizeof(videoReport));
        EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE* mode = gop->Mode;
        fb.base              = (UINT64)mode->FrameBufferBase;
        fb.size              = (UINT64)mode->FrameBufferSize;
        fb.width             = mode->Info->HorizontalResolution;
        fb.height            = mode->Info->VerticalResolution;
        fb.pixelsPerScanLine = mode->Info->PixelsPerScanLine;
        switch (mode->Info->PixelFormat) {
        case PixelRedGreenBlueReserved8BitPerColor: fb.format = PixelFormat::RGBReserved; break;
        case PixelBlueGreenRedReserved8BitPerColor: fb.format = PixelFormat::BGRReserved; break;
        case PixelBitMask:
            fb.format    = PixelFormat::BitMask;
            fb.redMask   = mode->Info->PixelInformation.RedMask;
            fb.greenMask = mode->Info->PixelInformation.GreenMask;
            fb.blueMask  = mode->Info->PixelInformation.BlueMask;
            break;
        default: fb.format = PixelFormat::BltOnly; break;
        }
        Print(st, L"[iBoot] Framebuffer acquired.\r\n");
    } else {
        Print(st, L"[iBoot] Warning: GOP not found, no framebuffer.\r\n");
    }
    {
        char splash[8] = {};
        ConfigValue(bootConfig, "splash", splash, sizeof(splash));
        const bool off = splash[0] == 'o' && splash[1] == 'f';
        if (!off && fb.base && (fb.format == PixelFormat::BGRReserved || fb.format == PixelFormat::RGBReserved)) {
            gSplash.on = true;
            gSplash.target.pixels = (unsigned int*)(UINTN)fb.base;
            gSplash.target.width = (int)fb.width;
            gSplash.target.height = (int)fb.height;
            gSplash.target.pitch = (int)fb.pixelsPerScanLine;
            gSplash.target.rgb = fb.format == PixelFormat::RGBReserved;
            gSplash.target.light = BootLookIsLight(st);
            if (st->ConOut) st->ConOut->EnableCursor(st->ConOut, FALSE);
            iboot::splash::draw(gSplash.target, 0);
            PollEscape(st);
        } else {
            ShowDetails(st);   // the text, as before
        }
    }

    // Troubleshoot: F9 now (keys typed while the firmware started are
    // waiting), or by itself after two failed starts of a new version.
    {
        static wchar_t marker[280], oldKernel[280], oldInitrd[280];
        UINTN slash = 0, n = 0;
        for (; kernelPath[n]; ++n) {
            if (kernelPath[n] == L'\\') slash = n + 1;
        }
        for (UINTN i = 0; i < slash; ++i) marker[i] = kernelPath[i];
        const wchar_t* name = L"previous";
        UINTN m = slash;
        for (UINTN i = 0; name[i]; ++i) marker[m++] = name[i];
        marker[m] = 0;
        for (UINTN i = 0; i <= n; ++i) oldKernel[i] = kernelPath[i];
        UINTN in = 0;
        while (initrdPath[in]) { oldInitrd[in] = initrdPath[in]; ++in; }
        const wchar_t* dotOld = L".old";
        for (UINTN i = 0; i < 5; ++i) { oldKernel[n + i] = dotOld[i]; oldInitrd[in + i] = dotOld[i]; }

        EFI_FILE_PROTOCOL* f = nullptr;
        UINT64 size = 0;
        const bool previous = !EFI_ERROR(OpenBootFile(ImageHandle, st, marker, &f, &size));
        if (f) f->Close(f);
        const UINT8 tries = previous ? BootTries(st) : 0;
        if (previous) SetBootTries(st, tries < 250 ? tries + 1 : tries);

        bool f9 = false;
        for (int i = 0; i < 4 && !f9; ++i) {
            EFI_INPUT_KEY key;
            while (st->ConIn && !EFI_ERROR(st->ConIn->ReadKeyStroke(st->ConIn, &key))) {
                if (key.ScanCode == SCAN_F9) f9 = true;
                if (key.ScanCode == SCAN_ESC) ShowDetails(st);
            }
            if (!f9) bs->Stall(100000);
        }
        if (f9 || tries >= 2) {
            iboot::troubleshoot::State s;
            s.previous = previous;
            s.firmware = FirmwareUiSupported(st);
            if (!f9 && previous) {
                s.selected = iboot::troubleshoot::GoBack;
                s.countdown = 30;
            }
            Print(st, f9 ? L"[iBoot] Troubleshoot (F9)\r\n" : L"[iBoot] Troubleshoot: the new version did not start twice\r\n");
            switch (RunTroubleshoot(st, s)) {
            case iboot::troubleshoot::GoBack: {
                EFI_FILE_PROTOCOL* o = nullptr;
                UINT64 osize = 0;
                if (!EFI_ERROR(OpenBootFile(ImageHandle, st, oldKernel, &o, &osize))) {
                    o->Close(o);
                    for (UINTN i = 0; i < 259 && (kernelPath[i] = oldKernel[i]) != 0; ++i) {}
                    kernelPath[259] = 0;
                }
                o = nullptr;
                if (!EFI_ERROR(OpenBootFile(ImageHandle, st, oldInitrd, &o, &osize))) {
                    o->Close(o);
                    for (UINTN i = 0; i < 259 && (initrdPath[i] = oldInitrd[i]) != 0; ++i) {}
                    initrdPath[259] = 0;
                }
                const char* option = " zandex.update=rollback";
                AppendConfig(bootConfig, sizeof(bootConfig), option, 23);
                SetBootTries(st, 0);
                Print(st, L"[iBoot] Going back to the previous version\r\n");
                break;
            }
            case iboot::troubleshoot::Safe:
                AppendConfig(bootConfig, sizeof(bootConfig), " zandex.safe=1", 14);
                Print(st, L"[iBoot] Safe settings\r\n");
                break;
            case iboot::troubleshoot::Log:
                ShowDetails(st);
                break;
            case iboot::troubleshoot::Firmware:
                RestartToFirmware(st);
                break;
            case iboot::troubleshoot::Restart:
                st->RuntimeServices->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, nullptr);
                break;
            default:
                break;
            }
            if (gSplash.on && !gSplash.details) iboot::splash::draw(gSplash.target, gSplash.permille);
        }
    }

    Print(st, L"[iBoot] Loading INSTANTOS.EFI...\r\n");

    EFI_FILE_PROTOCOL* kernelFile = nullptr;
    UINT64 fileSize = 0;
    EFI_STATUS status = OpenBootFile(ImageHandle, st, kernelPath, &kernelFile, &fileSize);
    if (EFI_ERROR(status)) {
        Print(st, L"[iBoot] Cannot open the kernel: ");
        Print(st, (const wchar_t*)kernelPath);
        Print(st, L"\r\n");
        return status;
    }

    void* fileBuffer = nullptr;
    status = ReadFile(st, kernelFile, fileSize, &fileBuffer, 0, 40);
    kernelFile->Close(kernelFile);
    if (EFI_ERROR(status)) {
        Print(st, L"[iBoot] Failed to read kernel file\r\n");
        return status;
    }

    auto imgResult = CoffImage::From(fileBuffer, (UINTN)fileSize);
    if (!imgResult) {
        Print(st, L"[iBoot] INSTANTOS.EFI is not a valid PE/COFF image\r\n");
        bs->FreePool(fileBuffer);
        return EFI_LOAD_ERROR;
    }
    const CoffImage& img = imgResult.value;

    UINT32 imageSize = img.SizeOfImage();
    UINTN pageCount  = (imageSize + 0xFFF) / 0x1000;

    UINT64 preferredBase = img.ImageBase();
    EFI_PHYSICAL_ADDRESS loadBase = (EFI_PHYSICAL_ADDRESS)preferredBase;
    status = bs->AllocatePages(AllocateAddress, EfiLoaderData,
                               pageCount, &loadBase);
    if (EFI_ERROR(status)) {
        loadBase = 0;
        status = bs->AllocatePages(AllocateAnyPages, EfiLoaderData,
                                   pageCount, &loadBase);
    }
    if (EFI_ERROR(status)) {
        Print(st, L"[iBoot] AllocatePages for kernel failed\r\n");
        bs->FreePool(fileBuffer);
        return status;
    }

    UINT8* dest = (UINT8*)(UINTN)loadBase;
    for (UINTN i = 0; i < (UINTN)imageSize; i++) dest[i] = 0;

    UINT32 hdrSize = img.SizeOfHeaders();
    const UINT8* src = (const UINT8*)fileBuffer;
    for (UINT32 i = 0; i < hdrSize; i++) dest[i] = src[i];

    for (UINT16 s = 0; s < img.SectionCount(); s++) {
        CoffSection sec = img.SectionAt(s);
        UINT32 rawOff  = sec.RawOffset();
        UINT32 rawSize = sec.RawSize();
        UINT32 va      = sec.VirtualAddress();
        if (rawSize == 0) continue;
        const UINT8* secSrc = src + rawOff;
        UINT8*       secDst = dest + va;
        for (UINT32 i = 0; i < rawSize; i++) secDst[i] = secSrc[i];
    }

    bs->FreePool(fileBuffer);

    auto mappedResult = CoffImage::From((void*)(UINTN)loadBase, imageSize);
    if (!mappedResult) {
        Print(st, L"[iBoot] Failed to re-parse mapped kernel image\r\n");
        bs->FreePages(loadBase, pageCount);
        return EFI_LOAD_ERROR;
    }
    const CoffImage& mapped = mappedResult.value;

    CoffError relocErr = mapped.ApplyRelocations(loadBase);
    if (relocErr != CoffError::None && relocErr != CoffError::NoRelocations) {
        Print(st, L"[iBoot] Relocation failed\r\n");
        bs->FreePages(loadBase, pageCount);
        return EFI_LOAD_ERROR;
    }

    KernelEntry kernelEntry = (KernelEntry)mapped.EntryPoint();
    if (!kernelEntry) {
        Print(st, L"[iBoot] Kernel entry point is null\r\n");
        bs->FreePages(loadBase, pageCount);
        return EFI_LOAD_ERROR;
    }

    Print(st, L"[iBoot] Kernel loaded. Preparing initrd and memory map...\r\n");

    UINT64 initrdBase = 0;
    UINT64 initrdSize = 0;
    EFI_FILE_PROTOCOL* initrdFile = nullptr;
    
    if (!EFI_ERROR(OpenBootFile(ImageHandle, st, initrdPath, &initrdFile, &initrdSize))) {
        void* initrdBuf = nullptr;
        if (!EFI_ERROR(ReadFile(st, initrdFile, initrdSize, &initrdBuf, 40, 170))) {
            initrdBase = (UINT64)initrdBuf;
            Print(st, L"[iBoot] INITRD loaded.\r\n");
            // The ISO's boot image holds it LZ4-packed (tools/initrd-pack):
            // unpacked here. An installed system's is plain and skips this.
            uint64_t unpacked = 0;
            if (iboot::lz4::isPacked((const uint8_t*)initrdBuf, (size_t)initrdSize, &unpacked)) {
                void* plain = nullptr;
                if (!EFI_ERROR(bs->AllocatePool(EfiLoaderData, (UINTN)unpacked, &plain)) &&
                    iboot::lz4::unpack((const uint8_t*)initrdBuf, (size_t)initrdSize, (uint8_t*)plain, unpacked)) {
                    bs->FreePool(initrdBuf);
                    initrdBase = (UINT64)plain;
                    initrdSize = unpacked;
                    Print(st, L"[iBoot] INITRD unpacked.\r\n");
                    SplashProgress(195);
                } else {
                    if (plain) {
                        bs->FreePool(plain);
                    }
                    bs->FreePool(initrdBuf);
                    initrdBase = 0;
                    initrdSize = 0;
                    Print(st, L"[iBoot] The packed INITRD is damaged or too big for memory.\r\n");
                }
            }
        } else {
            Print(st, L"[iBoot] Failed to read INITRD.\r\n");
        }
        initrdFile->Close(initrdFile);
    }

    SplashProgress(200);

    UINTN mapSize  = 0;
    UINTN mapKey   = 0;
    UINTN descSize = 0;
    UINT32 descVer = 0;

    bs->GetMemoryMap(&mapSize, nullptr, &mapKey, &descSize, &descVer);
    UINT64 estimatedRegionCount = (mapSize / descSize) + 16;
    mapSize += 16 * descSize;

    EFI_MEMORY_DESCRIPTOR* efiMap = nullptr;
    status = bs->AllocatePool(EfiLoaderData, mapSize, (void**)&efiMap);
    if (EFI_ERROR(status)) return status;

    BootInfo* bootInfo = nullptr;
    status = bs->AllocatePool(EfiLoaderData, sizeof(BootInfo), (void**)&bootInfo);
    if (EFI_ERROR(status)) {
        bs->FreePool(efiMap);
        return status;
    }

    bootInfo->imageBase = runtime_base;

    MemoryRegion* regions = nullptr;
    status = bs->AllocatePool(EfiLoaderData,
                              estimatedRegionCount * sizeof(MemoryRegion),
                              (void**)&regions);
    if (EFI_ERROR(status)) {
        bs->FreePool(bootInfo);
        bs->FreePool(efiMap);
        return status;
    }

    UINTN finalMapSize = mapSize;
    status = bs->GetMemoryMap(&finalMapSize, efiMap, &mapKey, &descSize, &descVer);
    if (EFI_ERROR(status)) {
        bs->FreePool(regions);
        bs->FreePool(bootInfo);
        bs->FreePool(efiMap);
        return status;
    }

    UINT64 count = finalMapSize / descSize;
    UINT64 totalBytes = 0, freeBytes = 0, reservedBytes = 0;
    UINT64 n = 0;

    for (UINT64 i = 0; i < count; i++) {
        auto* d = (EFI_MEMORY_DESCRIPTOR*)((UINT8*)efiMap + i * descSize);
        MemoryRegion& r = regions[n++];
        r.base  = d->PhysicalStart;
        r.pages = d->NumberOfPages;

        switch ((EFI_MEMORY_TYPE)d->Type) {
        case EfiConventionalMemory:
        case EfiBootServicesCode:
        case EfiBootServicesData:   r.type = MemoryType::Free;            break;
        case EfiLoaderCode:
        case EfiLoaderData:
        case EfiRuntimeServicesCode:
        case EfiRuntimeServicesData:
        case EfiACPIReclaimMemory:
        case EfiACPIMemoryNVS:
        case EfiPalCode:            r.type = MemoryType::Reserved;        break;
        case EfiMemoryMappedIO:
        case EfiMemoryMappedIOPortSpace: r.type = MemoryType::MmioRegion; break;
        case EfiUnusableMemory:     r.type = MemoryType::Reserved;        break;
        default:                    r.type = MemoryType::Reserved;        break;
        }

        UINT64 bytes = r.bytes();
        totalBytes += bytes;
        if (r.type == MemoryType::Free)        freeBytes     += bytes;
        if (r.type == MemoryType::Reserved ||
            r.type == MemoryType::MmioRegion)  reservedBytes += bytes;
    }

    bootInfo->memoryMap.regions      = regions;
    bootInfo->memoryMap.count        = n;
    bootInfo->memoryMap.capacity     = count;
    bootInfo->memoryMap.totalBytes   = totalBytes;
    bootInfo->memoryMap.freeBytes    = freeBytes;
    bootInfo->memoryMap.kernelBytes  = 0;
    bootInfo->memoryMap.reservedBytes= reservedBytes;
    bootInfo->framebuffer            = fb;
    bootInfo->kernelBase             = (UINT64)loadBase;
    bootInfo->kernelSize             = (UINT64)imageSize;
    bootInfo->rsdp                   = 0;
    bootInfo->initrdBase             = initrdBase;
    bootInfo->initrdSize             = initrdSize;

    bootInfo->configMagic = kBootConfigMagic;
    bootInfo->efiMagic = kBootEfiMagic;
    bootInfo->efiSystemTable = (UINT64)st;
    bootInfo->splashMagic = kBootSplashMagic;
    // Bits 0-7: off (0), the picture (1), the text (2); bit 8: the light look.
    bootInfo->splashState = (!gSplash.on ? 0 : gSplash.details ? 2 : 1) | (gSplash.target.light ? 0x100u : 0u);
    bootInfo->splashPermille = (UINT32)gSplash.permille;
    bootInfo->config[0] = 0;
    { UINTN n = 0; while (bootConfig[n]) { ++n; } AppendConfig(bootInfo->config, sizeof(bootInfo->config), bootConfig, n); }
    if (videoReport[0]) {
        UINTN length = 0;
        while (videoReport[length]) {
            ++length;
        }
        AppendConfig(bootInfo->config, sizeof(bootInfo->config), videoReport, length);
    }

    for (UINTN i = 0; i < st->NumberOfTableEntries; i++) {
        EFI_GUID* guid = &st->ConfigurationTable[i].VendorGuid;
        // ACPI 2.0 GUID
        if (guid->Data1 == 0x8868e871 && guid->Data2 == 0xe4f1 && guid->Data3 == 0x11d3 &&
            guid->Data4[0] == 0xbc && guid->Data4[1] == 0x22 && guid->Data4[2] == 0x00 && guid->Data4[3] == 0x80 &&
            guid->Data4[4] == 0xc7 && guid->Data4[5] == 0x3c && guid->Data4[6] == 0x88 && guid->Data4[7] == 0x81) {
            bootInfo->rsdp = (UINT64)st->ConfigurationTable[i].VendorTable;
            break;
        }
        // ACPI 1.0 GUID
        if (guid->Data1 == 0xeb9d2d30 && guid->Data2 == 0x2d88 && guid->Data3 == 0x11d3 &&
            guid->Data4[0] == 0x9a && guid->Data4[1] == 0x16 && guid->Data4[2] == 0x00 && guid->Data4[3] == 0x90 &&
            guid->Data4[4] == 0x27 && guid->Data4[5] == 0x3f && guid->Data4[6] == 0xc1 && guid->Data4[7] == 0x4d) {
            bootInfo->rsdp = (UINT64)st->ConfigurationTable[i].VendorTable;
        }
    }

    for (int retry = 0; retry < 3; retry++) {
        finalMapSize = mapSize;
        status = bs->GetMemoryMap(&finalMapSize, efiMap, &mapKey, &descSize, &descVer);
        if (EFI_ERROR(status)) break;
        status = bs->ExitBootServices(ImageHandle, mapKey);
        if (!EFI_ERROR(status)) break;
    }
    if (EFI_ERROR(status)) return status;

    kernelEntry(bootInfo);

    while (true) {}
}
