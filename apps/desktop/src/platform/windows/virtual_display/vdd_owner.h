#ifndef CROSSDESK_PLATFORM_WINDOWS_VDD_OWNER_H_
#define CROSSDESK_PLATFORM_WINDOWS_VDD_OWNER_H_

#include <windows.h>

#include <filesystem>
#include <string>

namespace crossdesk {

// Parse the bounded command line accepted by the elevated rundll32 entrypoint.
// The owner PID is the unelevated MAO process that will connect to the pipe.
bool ParseVddOwnerCommand(const char* command, DWORD* owner,
                          bool* privacy);

// Resolve the system rundll32 executable without consulting the current
// process image path.
std::filesystem::path SystemRundll32Path();

// Build the rundll32 command line for MaoComputerUseRuntimeVddOwner.
std::wstring BuildVddOwnerRundll32Parameters(
    const std::filesystem::path& module, DWORD owner, bool privacy);

// Confirm that a process loaded the expected MAO DLL. The elevated owner uses
// this in addition to the PID and interactive-session fence because the MAO
// caller is a host process rather than CrossDesk.exe.
bool ProcessLoadsModule(DWORD process_id, const std::filesystem::path& module);

}  // namespace crossdesk

#endif  // CROSSDESK_PLATFORM_WINDOWS_VDD_OWNER_H_
