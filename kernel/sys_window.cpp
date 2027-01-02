// The window system (win32k): the system calls numbered from 0x1000. Only what the boot has asked
// for so far. Call names come from the exports of the image's own gdi32.dll and minuser.dll
// (docs/syscalls.tsv), or from what the caller does.
#include "kernel.h"

namespace rj {
namespace {

// The one display: the screen of the phone the image was made for (Lumia 640 XL).
constexpr uint32_t kWidth = 720, kHeight = 1280, kBitsPerPixel = 32, kRefresh = 60;

}  // namespace

void RegisterWindowCalls(HandlerTable& handlers) {
    // Connects a process to the window system. gdi32 then reads the table of drawing object
    // handles that the kernel shares with every process, at PEB+0x94. Ours starts empty: 65536
    // entries of 16 bytes.
    handlers["NtGdiInit"] = [](const Call& c) -> uint32_t {
        const uint32_t table = c.process.Allocate(0x101000);
        if (!table) return 0;
        c.Memory().Put<uint32_t>(c.process.peb + 0x94, table);
        return 1;
    };
    // The same for minuser: (out 0x120 bytes, out BOOL per-monitor DPI). The second word of the
    // block points at information shared with the window system; ours is a page of zeros.
    handlers["NtUserProcessConnect"] = [](const Call& c) -> uint32_t {
        const uint32_t shared = c.process.Allocate(kPage);
        uint32_t info[0x120 / 4] = {0, shared};
        if (!shared || !c.Memory().Write(c.Arg(0), info, sizeof info)) return kAccessViolation;
        c.Memory().Put<uint32_t>(c.Arg(1), 0);
        return kSuccess;
    };
    // There is one display at one scale, so the awareness a process asks for changes nothing.
    handlers["NtUserSetProcessDpiAwareness"] = [](const Call&) -> uint32_t { return 1; };
    // The compositor announces its helper processes. Nothing here depends on knowing them.
    handlers["NtUserRegisterSessionProcess"] = [](const Call&) -> uint32_t { return 1; };
    handlers["NtUserRegisterSessionWorkerThread"] = [](const Call&) -> uint32_t { return 1; };
    handlers["NtUserSetNavigationServiceSid"] = [](const Call&) -> uint32_t { return kSuccess; };
    // The compositor hands over its new port. Nothing is ever sent to it yet.
    handlers["NtUserRegisterSessionPort"] = [](const Call&) -> uint32_t { return 1; };
    // (device name, mode number or -1 for the current one, DEVMODEW*, flags). There is one mode.
    handlers["NtUserEnumDisplaySettings"] = [](const Call& c) -> uint32_t {
        const uint32_t mode = c.Arg(1), at = c.Arg(2);
        if (mode != 0 && mode != 0xFFFFFFFF && mode != 0xFFFFFFFE) return kInvalidParameter;
        auto& memory = c.Memory();
        const std::pair<uint32_t, uint32_t> fields[] = {
            {0x48, 0x005C0000},  // dmFields: bits per pixel, width, height, frequency
            {0xA8, kBitsPerPixel}, {0xAC, kWidth}, {0xB0, kHeight}, {0xB8, kRefresh}};
        for (const auto& [offset, value] : fields)
            if (!memory.Write(at + offset, &value, 4)) return kAccessViolation;
        return kSuccess;
    };
    // Composition calls have no exported names; these are ours, from what dwmcore.dll does with
    // them. This one takes the compositor's event and hands back a connection handle.
    handlers["NtDCompositionCreateConnection"] = [](const Call& c) -> uint32_t {
        c.Memory().Put<uint32_t>(c.Arg(1), 0x00C00004);
        return kSuccess;
    };
    handlers["NtDCompositionCreateChannel"] = [](const Call& c) -> uint32_t {
        c.Memory().Put<uint32_t>(c.Arg(0), 0x00C00008);
        return kSuccess;
    };
    // Made once for the new channel; what it configures is not known.
    handlers["NtDCompositionSetChannelState"] = [](const Call& c) -> uint32_t {
        return kSuccess;
    };
    // Threads are scheduled in turn whatever they ask for.
    handlers["NtGdiDdDDISetProcessSchedulingPriorityClass"] = [](const Call&) -> uint32_t { return kSuccess; };
    // Opens a device context for the display. Nothing can be drawn into it yet: the value only
    // tells one context from another.
    handlers["NtGdiOpenDCW"] = [](const Call&) -> uint32_t { return 0x01010050; };
}

}  // namespace rj
