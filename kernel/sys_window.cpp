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
    // {device}. Surfaces belong to the process; a later create reuses the table.
    handlers["NtGdiDdDDIDestroyDevice"] = [](const Call&) -> uint32_t { return kSuccess; };
    // {shared handle, local handle out}. The rest of the buffer D3D11 clears is unused here.
    handlers["NtGdiDdDDIOpenSynchronizationObject"] = [](const Call& c) -> uint32_t {
        auto& memory = c.Memory();
        const uint32_t shared = memory.Get<uint32_t>(c.Arg(0));
        if (c.kernel.options.trace)
            c.kernel.log(Format("open sync shared %x", shared));
        if (!shared) return kInvalidParameter;
        if (!c.kernel.sync_objects.count(shared)) c.kernel.sync_objects[shared] = shared;
        const uint32_t local = 0xC1000000 + 4 * c.kernel.next_sync++;
        c.kernel.sync_objects[local] = shared;
        return memory.Put<uint32_t>(c.Arg(0) + 4, local) ? kSuccess : kAccessViolation;
    };
    handlers["NtGdiDdDDICreateSynchronizationObject2"] = [](const Call& c) -> uint32_t {
        auto& memory = c.Memory();
        const uint32_t shared = 0xC0000000 + 4 * c.kernel.next_sync++;
        const uint32_t local = 0xC1000000 + 4 * c.kernel.next_sync++;
        c.kernel.sync_objects[shared] = shared;
        c.kernel.sync_objects[local] = shared;
        // Public layout ends with hSyncObject; this image's Info is larger, so write both a
        // nearby slot and keep going if the next call shows the real offset.
        memory.Put<uint32_t>(c.Arg(0) + 4, local);
        if (c.kernel.options.trace) c.kernel.log(Format("create sync %x", local));
        return kSuccess;
    };
    handlers["NtGdiDdDDIDestroySynchronizationObject"] = [](const Call& c) -> uint32_t {
        c.kernel.sync_objects.erase(c.Memory().Get<uint32_t>(c.Arg(0) + 4));
        return kSuccess;
    };
    handlers["NtGdiDdDDIWaitForSynchronizationObject2"] = [](const Call&) -> uint32_t {
        return kSuccess;
    };
    // {device, state type, union}. The device stays active, the desktop has not reset, and a
    // present is never held back by a queue limit.
    handlers["NtGdiDdDDIGetDeviceState"] = [](const Call& c) -> uint32_t {
        auto& memory = c.Memory();
        const uint32_t at = c.Arg(0);
        const uint32_t type = memory.Get<uint32_t>(at + 4);
        if (c.kernel.options.trace)
            c.kernel.log(Format("device state type %u device %x", type, memory.Get<uint32_t>(at)));
        if (type == 1) return memory.Put<uint32_t>(at + 8, 1) ? kSuccess : kAccessViolation;  // active
        if (type == 2 || type == 4) {
            // VidPnSourceId stays the caller's; present counters can stay zero until a frame lands.
            return kSuccess;
        }
        if (type == 3) return memory.Put<uint32_t>(at + 8, 0) ? kSuccess : kAccessViolation;
        if (type == 6) return memory.Put<uint8_t>(at + 12, 0) ? kSuccess : kAccessViolation;
        return kSuccess;
    };
    handlers["NtGdiDdDDISignalSynchronizationObject2"] = [](const Call&) -> uint32_t {
        return kSuccess;
    };
    // {device, global share, runtime data*, runtime size, driver size, resource driver size, allocations}
    handlers["NtGdiDdDDIQueryResourceInfo"] = [](const Call& c) -> uint32_t {
        auto& memory = c.Memory();
        const uint32_t share = memory.Get<uint32_t>(c.Arg(0) + 4);
        if (c.kernel.options.trace)
            c.kernel.log(Format("query resource share %x device %x", share,
                                memory.Get<uint32_t>(c.Arg(0))));
        memory.Put<uint32_t>(c.Arg(0) + 12, 0x64);  // runtime data D3D11 copies when larger than 0x60
        memory.Put<uint32_t>(c.Arg(0) + 16, 8);
        memory.Put<uint32_t>(c.Arg(0) + 20, 8);
        memory.Put<uint32_t>(c.Arg(0) + 24, 1);
        return kSuccess;
    };
    // GDI32's OpenResource turns the call into OpenResource2 and passes the same block:
    // {device, global share, allocations, open info*, ... , resource out at +40}.
    handlers["NtGdiDdDDIOpenResource2"] = [](const Call& c) -> uint32_t {
        auto& memory = c.Memory();
        const uint32_t share = memory.Get<uint32_t>(c.Arg(0) + 4);
        const uint32_t count = memory.Get<uint32_t>(c.Arg(0) + 8);
        const uint32_t info = memory.Get<uint32_t>(c.Arg(0) + 12);
        const uint32_t runtime = memory.Get<uint32_t>(c.Arg(0) + 16);
        const uint32_t runtime_size = memory.Get<uint32_t>(c.Arg(0) + 20);
        if (c.kernel.options.trace) {
            uint32_t words[12] = {};
            memory.Read(c.Arg(0), words, sizeof words);
            c.kernel.log(Format("open resource share %x count %u info %x words %x %x %x %x %x %x %x %x %x %x",
                                share, count, info, words[0], words[1], words[2], words[3], words[4],
                                words[5], words[6], words[7], words[8], words[9]));
        }
        if (!count || count > 16 || !info) return kInvalidParameter;
        for (uint32_t i = 0; i < count; i++) {
            // OpenResource2 allocation records are 0x30 bytes after GDI32's conversion.
            const uint32_t entry = info + i * 0x30;
            uint32_t width = 720, height = 1280;
            const uint32_t private_data = memory.Get<uint32_t>(entry + 4);
            const uint32_t private_size = memory.Get<uint32_t>(entry + 8);
            if (c.kernel.options.trace) {
                uint32_t record[12] = {};
                memory.Read(entry, record, sizeof record);
                c.kernel.log(Format(
                    "open allocation record %x %x %x %x %x %x %x %x %x %x %x %x",
                    record[0], record[1], record[2], record[3], record[4], record[5],
                    record[6], record[7], record[8], record[9], record[10], record[11]));
            }
            // Only write dimensions into a mapped private buffer of a plausible size.
            if (private_data >= 0x10000 && private_size >= 8 && private_size <= 0x1000) {
                memory.Put<uint32_t>(private_data, width);
                memory.Put<uint32_t>(private_data + 4, height);
            }
            const uint32_t bytes = width * height * 4;
            const uint32_t pixels = c.process.Allocate(bytes);
            if (!pixels) return kNoMemory;
            const uint32_t handle = 0x80000000 + 4 * (c.kernel.surfaces.size() + 1);
            c.kernel.surfaces[handle] = Kernel::Surface{c.process.id, pixels, width, height};
            memory.Put<uint32_t>(entry, handle);
        }
        const uint32_t resource = 0x40000020 + 4 * count;
        memory.Put<uint32_t>(c.Arg(0) + 40, resource);
        // D3D11 reads a keyed-mutex flag at +0x18, shared handles at +0x1c and +0x20,
        // then when +4 is 4 it takes the dimension at +0x30 and a TEXTURE2D_DESC at +0x34.
        // The keyed-mutex flag stays clear: a keyed-mutex buffer is not drawable until it is
        // acquired, and the swap chain never acquires one.
        if (runtime && runtime_size >= 0x60) {
            const uint32_t mutex = 0xC2000000 + 4 * c.kernel.next_sync++;
            const uint32_t sync = 0xC0000000 + 4 * c.kernel.next_sync++;
            c.kernel.sync_objects[mutex] = mutex;
            c.kernel.sync_objects[sync] = sync;
            const uint32_t runtime_words[] = {
                0x60, 4, 0, 0, 0, 0, 0, mutex, sync, 0, 0, 0,
                3, 720, 1280, 1, 1, 28, 1, 0, 0, 0x20, 0, 0};
            if (!memory.Write(runtime, runtime_words, sizeof runtime_words) && c.kernel.options.trace)
                c.kernel.log("open resource runtime write failed");
            if (c.kernel.options.trace) {
                uint32_t back[2] = {}, dimension = 0;
                memory.Read(runtime, back, sizeof back);
                uint32_t format = 0, bind = 0, misc = 0;
                memory.Read(runtime + 0x30, &dimension, 4);
                memory.Read(runtime + 0x44, &format, 4);
                memory.Read(runtime + 0x54, &bind, 4);
                memory.Read(runtime + 0x5c, &misc, 4);
                c.kernel.log(Format("open resource runtime %x version %x dimension %x format %x bind %x misc %x",
                                    back[0], back[1], dimension, format, bind, misc));
            }
        }
        (void)share;
        return kSuccess;
    };
    handlers["NtGdiDdDDIOpenKeyedMutex2"] = [](const Call& c) -> uint32_t {
        auto& memory = c.Memory();
        const uint32_t shared = memory.Get<uint32_t>(c.Arg(0));
        if (c.kernel.options.trace) c.kernel.log(Format("open keyed mutex %x", shared));
        const uint32_t local = 0xC2000000 + 4 * c.kernel.next_sync++;
        c.kernel.sync_objects[local] = shared ? shared : local;
        return memory.Put<uint32_t>(c.Arg(0) + 4, local) ? kSuccess : kAccessViolation;
    };
    handlers["NtGdiDdDDICreateKeyedMutex2"] = [](const Call& c) -> uint32_t {
        auto& memory = c.Memory();
        const uint32_t local = 0xC2000000 + 4 * c.kernel.next_sync++;
        c.kernel.sync_objects[local] = local;
        if (c.kernel.options.trace) c.kernel.log(Format("create keyed mutex %x", local));
        memory.Put<uint32_t>(c.Arg(0) + 4, local);
        memory.Put<uint32_t>(c.Arg(0) + 8, local);
        return kSuccess;
    };
    handlers["NtGdiDdDDIDestroyKeyedMutex"] = [](const Call&) -> uint32_t { return kSuccess; };
    handlers["NtGdiDdDDIAcquireKeyedMutex2"] = [](const Call&) -> uint32_t { return kSuccess; };
    handlers["NtGdiDdDDIReleaseKeyedMutex2"] = [](const Call&) -> uint32_t { return kSuccess; };
    handlers["NtGdiDdDDIDestroyAllocation"] = [](const Call& c) -> uint32_t {
        // {device, resource, allocations*, count}
        auto& memory = c.Memory();
        const uint32_t list = memory.Get<uint32_t>(c.Arg(0) + 8);
        const uint32_t count = memory.Get<uint32_t>(c.Arg(0) + 12);
        if (list && count && count < 64) {
            for (uint32_t i = 0; i < count; i++)
                c.kernel.surfaces.erase(memory.Get<uint32_t>(list + 4 * i));
        }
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
    // floats pointed at, 3 shows it, 4 draws clip-space x,y pairs in the colour pointed at,
    // 5 writes a 720x1280 frame of packed pixels.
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
            c.kernel.cleared_target = target;
        } else if (operation == 3) {
            c.kernel.ShowFrame([&] { gpu->Show(target); });
        } else if (operation == 4) {
            const uint32_t count = c.Arg(3);
            float xy[16], colour[4];
            if (count < 3 || count > 8) return kInvalidParameter;
            if (!c.Memory().Read(c.Arg(2), xy, count * 2 * sizeof(float))) return kAccessViolation;
            if (!c.Memory().Read(c.Arg(4), colour, sizeof colour)) return kAccessViolation;
            gpu->Draw(target, xy, count, colour);
            c.kernel.cleared_target = target;
        } else if (operation == 5) {
            std::vector<uint32_t> pixels(720 * 1280);
            if (!c.Memory().Read(c.Arg(2), pixels.data(), pixels.size() * 4)) return kAccessViolation;
            gpu->Write(target, pixels.data());
            c.kernel.cleared_target = target;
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
