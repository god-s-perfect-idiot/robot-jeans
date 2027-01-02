// The window system (win32k): the system calls numbered from 0x1000. Only what the boot has asked
// for so far. Call names come from the exports of the image's own gdi32.dll and minuser.dll
// (docs/syscalls.tsv), or from what the caller does.
#include <chrono>
#include <cstring>

#include "kernel.h"

namespace rj {
namespace {

// The one display: the screen of the phone the image was made for (Lumia 640 XL).
constexpr uint32_t kWidth = 720, kHeight = 1280, kBitsPerPixel = 32, kRefresh = 60;

// A monotonic clock in the 100 ns units Windows uses.
int64_t Now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
}

}  // namespace

void Kernel::ShowFrame(const std::function<void()>& show) {
    const int64_t before = Now();
    show();
    last_frame = Now();
    if (!frames++) first_frame = last_frame;
    else showing += last_frame - before;
}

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
    // The DirectX kernel calls, as far as putting a frame on the screen. The structures are the
    // public Windows Driver Kit ones. We are the graphics driver, so what goes in a driver's
    // private data is ours: for a surface, its width and height. A surface lives in memory the
    // program provides.
    handlers["NtGdiDdDDIEnumAdapters"] = [](const Call& c) -> uint32_t {
        const uint32_t out[] = {1, 0x40000004, 0x1000, 0, 1, 0};  // count, then the adapter
        return c.Memory().Write(c.Arg(0), out, sizeof out) ? kSuccess : kAccessViolation;
    };
    handlers["NtGdiDdDDICreateDevice"] = [](const Call& c) -> uint32_t {
        return c.Memory().Put<uint32_t>(c.Arg(0) + 8, 0x40000008) ? kSuccess : kAccessViolation;
    };
    handlers["NtGdiDdDDICreateAllocation"] = [](const Call& c) -> uint32_t {
        auto& memory = c.Memory();
        const uint32_t count = memory.Get<uint32_t>(c.Arg(0) + 28);
        const uint32_t info = memory.Get<uint32_t>(c.Arg(0) + 32);
        if (count != 1) return kInvalidParameter;
        const uint32_t description = memory.Get<uint32_t>(info + 8);
        Kernel::Surface surface{c.process.id, memory.Get<uint32_t>(info + 4),
                                memory.Get<uint32_t>(description), memory.Get<uint32_t>(description + 4)};
        if (!surface.memory || !surface.width || !surface.height || surface.width > kWidth ||
            surface.height > kHeight)
            return kInvalidParameter;
        const uint32_t handle = 0x80000000 + 4 * (c.kernel.surfaces.size() + 1);
        c.kernel.surfaces[handle] = surface;
        memory.Put<uint32_t>(info, handle);
        return kSuccess;
    };
    handlers["NtGdiDdDDIPresent"] = [](const Call& c) -> uint32_t {
        const auto found = c.kernel.surfaces.find(c.Memory().Get<uint32_t>(c.Arg(0) + 12));
        if (found == c.kernel.surfaces.end() || found->second.process != c.process.id)
            return kInvalidParameter;
        const Kernel::Surface& s = found->second;
        c.kernel.frame.resize(size_t{s.width} * s.height);
        if (!c.Memory().Read(s.memory, c.kernel.frame.data(), s.width * s.height * 4))
            return kAccessViolation;
        c.kernel.ShowFrame([&] {
            if (c.kernel.options.present) c.kernel.options.present(c.kernel.frame.data(), s.width, s.height);
        });
        return kSuccess;
    };
    handlers["NtUserDisplayConfigGetDeviceInfo"] = [](const Call& c) -> uint32_t {
        // The header is {type, size, adapter LUID, id}. Type 1 asks for the GDI name of the display.
        if (c.Memory().Get<uint32_t>(c.Arg(0)) != 1) {
            if (c.kernel.options.trace) c.kernel.log(Format("display info type %d asked", int(c.Memory().Get<uint32_t>(c.Arg(0)))));
            uint32_t h[5];
            c.Memory().Read(c.Arg(0), h, sizeof h);
            if (c.kernel.options.trace) c.kernel.log(Format("display info header %x %u %x %x %x", h[0], h[1], h[2], h[3], h[4]));
            return kSuccess;
        }
        const char16_t name[32] = u"\\\\.\\DISPLAY1";
        return c.Memory().Write(c.Arg(0) + 20, name, sizeof name) ? kSuccess : kAccessViolation;
    };
    handlers["NtGdiDdDDICloseAdapter"] = [](const Call& c) -> uint32_t {
        return kSuccess;
    };
    handlers["NtGdiDdDDIOpenAdapterFromLuid"] = [](const Call& c) -> uint32_t {
        // {LUID, handle out}
        return c.Memory().Put<uint32_t>(c.Arg(0) + 8, 0x40000004) ? kSuccess : kAccessViolation;
    };
    handlers["NtGdiDdDDIQueryAdapterInfo"] = [](const Call& c) -> uint32_t {
        // {adapter, type, data*, size}. Logged and answered with zeros until we know each type.
        auto& memory = c.Memory();
        const uint32_t type = memory.Get<uint32_t>(c.Arg(0) + 4), data = memory.Get<uint32_t>(c.Arg(0) + 8);
        const uint32_t size = memory.Get<uint32_t>(c.Arg(0) + 12);
        if (c.kernel.options.trace) c.kernel.log(Format("adapter info type %u, %u bytes", type, size));
        std::vector<uint8_t> out(std::min(size, 0x2000u));
        if (type == 1 && out.size() >= 524) {  // driver file name: {Direct3D version, path[260]}
            const char16_t driver[] = u"C:\\Windows\\System32\\rjumd.dll";
            const uint32_t version = memory.Get<uint32_t>(data);
            if (c.kernel.options.trace) c.kernel.log(Format("driver asked for Direct3D version %u", version));
            std::memcpy(out.data(), &version, 4);
            std::memcpy(out.data() + 4, driver, sizeof driver);
        }
        return memory.Write(data, out.data(), out.size()) ? kSuccess : kAccessViolation;
    };
    // Not a Windows call: our graphics driver's (testing/programs/rjumd.c) way to the host GPU.
    // (operation, target, ...): 1 creates a target of a width and height, 2 clears it to the four
    // floats pointed at, 3 shows it.
    handlers["RjGraphics"] = [](const Call& c) -> uint32_t {
        Graphics* gpu = c.kernel.options.graphics.get();
        if (!gpu) return kNotSupported;
        const uint32_t operation = c.Arg(0), target = c.Arg(1);
        if (operation == 1) {
            const uint32_t width = c.Arg(2), height = c.Arg(3);
            if (!width || !height || width > 4096 || height > 4096) return kInvalidParameter;
            return gpu->Create(target, width, height) ? kSuccess : kNotSupported;
        }
        if (operation == 2) {
            float rgba[4];
            if (!c.Memory().Read(c.Arg(2), rgba, sizeof rgba)) return kAccessViolation;
            gpu->Clear(target, rgba);
        } else if (operation == 3) {
            c.kernel.ShowFrame([&] { gpu->Show(target); });
        } else {
            return kInvalidParameter;
        }
        return kSuccess;
    };
    // Threads are scheduled in turn whatever they ask for.
    handlers["NtGdiDdDDISetProcessSchedulingPriorityClass"] = [](const Call&) -> uint32_t { return kSuccess; };
    // Opens a device context for the display. Nothing can be drawn into it yet: the value only
    // tells one context from another.
    handlers["NtGdiOpenDCW"] = [](const Call&) -> uint32_t { return 0x01010050; };
}

}  // namespace rj
