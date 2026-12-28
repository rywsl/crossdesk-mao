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

// Build the rundll32 command line for CrossDeskVddOwner.
std::wstring BuildVddOwnerRundll32Parameters(
    const std::filesystem::path& module, DWORD owner, bool privacy);

}  // namespace crossdesk

#endif  // CROSSDESK_PLATFORM_WINDOWS_VDD_OWNER_H_
