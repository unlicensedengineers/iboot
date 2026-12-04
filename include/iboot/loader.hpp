#pragma once

#include <UEFI/Uefi.h>
#include <UEFI/Protocol/SimpleFileSystem.h>
#include <iboot/memory.hpp>

using KernelEntry = void (*)(BootInfo*);

class KernelLoader {
public:
    static EFI_STATUS LoadAndBoot(EFI_HANDLE ImageHandle,
                                  EFI_SYSTEM_TABLE* SystemTable);
    // LoadAndBoot failed: the boot screen says so (or the text does), then
    // waits for Enter (restart) or Esc (the details); restarts after 30 s.
    static void ShowFailure(EFI_SYSTEM_TABLE* st, EFI_STATUS status);
    static void Print(EFI_SYSTEM_TABLE* st, const wchar_t* msg);

    KernelLoader()                               = delete;
    KernelLoader(const KernelLoader&)            = delete;
    KernelLoader& operator=(const KernelLoader&) = delete;

private:
    static EFI_STATUS OpenBootFile(EFI_HANDLE ImageHandle,
                                     EFI_SYSTEM_TABLE* st,
                                     const wchar_t* path,
                                     EFI_FILE_PROTOCOL** outFile,
                                     UINT64* outSize);

    // `fromPermille`..`toPermille`: the boot screen's bar while it reads
    // (-1: no progress).
    static EFI_STATUS ReadFile(EFI_SYSTEM_TABLE* st,
                                EFI_FILE_PROTOCOL* file,
                                UINT64 size,
                                void** outBuffer,
                                int fromPermille = -1,
                                int toPermille = -1);
};