// Named objects, synchronisation, waiting, I/O completion and assorted system queries.
#include <algorithm>
#include <chrono>

#include "kernel.h"

namespace rj {
namespace {

constexpr uint32_t kOpenIf = 0x80;  // OBJ_OPENIF

// NtCreateXxx: (handle*, access, attributes, ...). Names the new object, or opens the old one.
uint32_t Create(Call& c, const Ref& object) {
    const uint32_t attributes = c.Arg(2);
    const std::u16string path = c.Path(attributes);
    if (path.empty()) return c.Return(c.Arg(0), object) ? kSuccess : kAccessViolation;
    Ref existing;
    const uint32_t status = c.kernel.Insert(path, object, &existing);
    if (status == kSuccess) return c.Return(c.Arg(0), object) ? kSuccess : kAccessViolation;
    if (status != kNameCollision || !(c.Memory().Get<uint32_t>(attributes + 12) & kOpenIf))
        return status;
    if (std::string(existing->Type()) != object->Type()) return kObjectTypeMismatch;
    return c.Return(c.Arg(0), existing) ? kObjectNameExists : kAccessViolation;
}

template <typename T> uint32_t Open(Call& c) {
    const uint32_t attributes = c.Arg(2);
    std::u16string rest;
    const bool link = std::is_same_v<T, SymbolicLink>;
    const Ref object = c.kernel.Lookup(c.Path(attributes), &rest, !link);
    if (!object || !rest.empty()) return kNameNotFound;
    if (!std::dynamic_pointer_cast<T>(object)) return kObjectTypeMismatch;
    return c.Return(c.Arg(0), object) ? kSuccess : kAccessViolation;
}

// A timeout argument: null waits for ever, negative is relative, positive an absolute time.
int64_t Deadline(Call& c, uint32_t pointer) {
    if (!pointer) return INT64_MAX;
    const int64_t value = c.Memory().Get<int64_t>(pointer);
    return value <= 0 ? SystemTime() - value : value;
}

uint32_t WaitFor(Call& c, std::vector<Ref> objects, bool all, uint32_t timeout_pointer) {
    for (const Ref& o : objects)
        if (!o) return kInvalidHandle;
    const int64_t deadline = Deadline(c, timeout_pointer);
    const uint32_t thread = c.thread.id;
    return c.Wait([objects, all, deadline, thread]() -> std::optional<uint32_t> {
        size_t ready = 0;
        for (size_t i = 0; i < objects.size(); i++) {
            auto mutant = std::dynamic_pointer_cast<Mutant>(objects[i]);
            if (!objects[i]->Signaled() && !(mutant && mutant->owner == thread)) continue;
            if (!all) {
                objects[i]->Consume(thread);
                return static_cast<uint32_t>(i);
            }
            ready++;
        }
        if (all && ready == objects.size()) {
            for (const Ref& o : objects) o->Consume(thread);
            return kSuccess;
        }
        if (SystemTime() >= deadline) return kTimeout;
        return std::nullopt;
    });
}

uint32_t QueryDirectory(Call& c) {
    const auto directory = c.As<Directory>(c.Arg(0));
    if (!directory) return kInvalidHandle;
    const uint32_t buffer = c.Arg(1), length = c.Arg(2), single = c.Arg(3) & 0xFF,
                   restart = c.Arg(4) & 0xFF, context = c.Arg(5), returned = c.Arg(6);
    uint32_t index = restart ? 0 : c.Memory().Get<uint32_t>(context);
    if (index >= directory->entries.size()) return kNoMoreEntries;
    // OBJECT_DIRECTORY_INFORMATION records (two UNICODE_STRINGs), a zero record, then the text.
    struct Entry { std::u16string name, type; };
    std::vector<Entry> entries;
    uint32_t used = 16, at = 0;
    for (const auto& [folded, object] : directory->entries) {
        if (at++ < index) continue;
        Entry e{directory->spelling[folded], Widen(object->Type())};
        const uint32_t size = 16 + 2 * (e.name.size() + e.type.size() + 2);
        if (used + size > length) break;
        used += size;
        entries.push_back(e);
        if (single) break;
    }
    if (entries.empty()) return kBufferTooSmall;
    uint32_t text = buffer + 16 * (entries.size() + 1);
    uint32_t record = buffer;
    auto put = [&](const std::u16string& s) {
        c.Memory().Put<uint16_t>(record, s.size() * 2);
        c.Memory().Put<uint16_t>(record + 2, s.size() * 2 + 2);
        c.Memory().Put<uint32_t>(record + 4, text);
        c.Memory().Write(text, s.c_str(), s.size() * 2 + 2);
        text += s.size() * 2 + 2;
        record += 8;
    };
    for (const Entry& e : entries) put(e.name), put(e.type);
    const uint32_t zero[4] = {};
    c.Memory().Write(record, zero, sizeof zero);
    index += entries.size();
    c.Out(context, index);
    c.Out(returned, used);
    return index < directory->entries.size() && !single ? 0x105 /* more entries */ : kSuccess;
}

uint32_t QuerySystem(Call& c, bool extended) {
    const uint32_t kind = c.Arg(0);
    const int first = extended ? 3 : 1;
    const uint32_t buffer = c.Arg(first), length = c.Arg(first + 1), returned = c.Arg(first + 2);
    auto reply = [&](const void* data, uint32_t size) {
        return c.Reply(buffer, length, returned, data, size);
    };
    switch (kind) {
    case 0: case 62: {  // basic information
        const uint32_t info[11] = {0, 156250, kPage, 0x40000, 1, 0x40000, kGranularity,
                                   kGranularity, kUserTop - 1, 1, 1};
        return reply(info, sizeof info);
    }
    case 1: {  // processor: ARM, ARMv7
        const uint16_t info[6] = {5, 7, 0, 1, 0, 0};
        return reply(info, sizeof info);
    }
    case 3: {  // time of day: boot, now, zone bias, zone id
        const int64_t now = SystemTime();
        const int64_t info[6] = {now, now, 0, 0, 0, 0};
        return reply(info, std::min<uint32_t>(length, sizeof info));
    }
    case 5: {  // processes: one record each, its threads after it, then its name
        std::vector<uint8_t> out;
        size_t previous = 0;
        for (const auto& p : c.kernel.processes) {
            if (p->ended) continue;
            std::vector<const Thread*> threads;
            for (const auto& t : p->threads)
                if (!t->ended) threads.push_back(t.get());
            const std::u16string image = Widen(p->image_name);
            const size_t at = out.size(), name = 0xB8 + 0x40 * threads.size();
            out.resize(at + ((name + image.size() * 2 + 2 + 7) & ~size_t{7}));
            auto put = [&](size_t offset, uint32_t v) { std::memcpy(&out[at + offset], &v, 4); };
            if (at) {
                const uint32_t next = at - previous;
                std::memcpy(&out[previous], &next, 4);
            }
            previous = at;
            put(0x04, threads.size());
            put(0x38, image.size() * 2 | (image.size() * 2 + 2) << 16);
            put(0x3C, buffer + at + name);
            std::memcpy(&out[at + name], image.data(), image.size() * 2);
            put(0x40, 8);
            put(0x44, p->id);
            put(0x48, p->parent_id);
            put(0x4C, p->handles.size());
            put(0x50, p->session);
            for (size_t i = 0; i < threads.size(); i++) {
                const size_t t = 0xB8 + 0x40 * i;
                put(t + 0x20, p->id);
                put(t + 0x24, threads[i]->id);
                put(t + 0x28, 8);
                put(t + 0x2C, 8);
                put(t + 0x34, threads[i]->wait ? 5 : 2);  // waiting or running
            }
        }
        c.Out(returned, out.size());
        if (length < out.size()) return kInfoLengthMismatch;
        return c.Memory().Write(buffer, out.data(), out.size()) ? kSuccess : kAccessViolation;
    }
    case 9: {  // global flags: none
        const uint32_t flags = 0;
        return reply(&flags, sizeof flags);
    }
    case 35: {  // kernel debugger: none
        const uint8_t info[2] = {0, 1};
        return reply(info, sizeof info);
    }
    case 50: {  // range start
        const uint32_t start = 0x80000000;
        return reply(&start, sizeof start);
    }
    case 90: {  // boot environment: UEFI firmware
        uint32_t info[8] = {};
        info[4] = 2;
        return reply(info, sizeof info);
    }
    case 55: {  // NUMA map: one node holding the one processor
        const uint32_t info[66] = {0, 0, 1};
        return reply(info, sizeof info);
    }
    case 103: {  // code integrity: not enforced
        const uint32_t info[2] = {8, 0};
        return reply(info, sizeof info);
    }
    case 123: {  // 16 bytes of policy state: nothing set
        const uint32_t info[4] = {};
        return reply(info, sizeof info);
    }
    case 58: {  // recommended alignment of shared data: a cache line
        const uint32_t line = 64;
        return reply(&line, sizeof line);
    }
    case 134: {  // system policy: {input*, output*, input size, output size, version}
        if (c.Arg(2) < 20) return kInfoLengthMismatch;
        const uint32_t input = c.Memory().Get<uint32_t>(buffer), output = c.Memory().Get<uint32_t>(buffer + 4),
                       size = c.Memory().Get<uint32_t>(buffer + 8), capacity = c.Memory().Get<uint32_t>(buffer + 12);
        if (!size || size > 0x10000) return kInvalidParameter;
        std::vector<uint8_t> in(size), out;
        if (!c.Memory().Read(input, in.data(), size)) return kAccessViolation;
        const uint32_t status = c.kernel.PolicyQuery(in, capacity, &out);
        c.kernel.log(Format("  policy query of %u bytes: %08x, %zu bytes back", size, status, out.size()));
        if (status != kSuccess) return status;
        if (out.size() > capacity) return kBufferTooSmall;
        if (!c.Memory().Write(output, out.data(), out.size())) return kAccessViolation;
        c.Memory().Put<uint32_t>(buffer + 12, out.size());
        return kSuccess;
    }
    case 107: {  // logical processors and groups, for one processor
        const uint32_t relation = c.Memory().Get<uint32_t>(c.Arg(1));
        std::vector<uint8_t> out;
        auto record = [&](uint32_t type, uint32_t size) {
            const size_t at = out.size();
            out.resize(at + size);
            std::memcpy(&out[at], &type, 4);
            std::memcpy(&out[at + 4], &size, 4);
            return at;
        };
        auto put = [&](size_t at, uint32_t v) { std::memcpy(&out[at], &v, 4); };
        for (uint32_t type : {0u, 1u, 3u, 4u}) {  // core, NUMA node, package, group
            if (relation != 0xFFFF && relation != type) continue;
            if (type == 4) {
                const size_t at = record(type, 76);
                out[at + 8] = out[at + 10] = 1;        // one group
                out[at + 32] = out[at + 33] = 1;       // of one processor
                put(at + 72, 1);
            } else {
                const size_t at = record(type, 44);
                if (type != 1) out[at + 30] = 1;       // group count
                put(at + 32, 1);                       // affinity mask
            }
        }
        const uint32_t buffer2 = c.Arg(3), length2 = c.Arg(4), returned2 = c.Arg(5);
        c.Out(returned2, out.size());
        if (length2 < out.size()) return kInfoLengthMismatch;
        return c.Memory().Write(buffer2, out.data(), out.size()) ? kSuccess : kAccessViolation;
    }
    default:
        c.kernel.log(Format("  (system information class %u not provided)", kind));
        return kInvalidInfoClass;
    }
}

}  // namespace

void RegisterObjectCalls(HandlerTable& t) {
    t["NtClose"] = [](Call& c) -> uint32_t {
        return c.process.handles.erase(c.Arg(0) & ~3u) ? kSuccess : kInvalidHandle;
    };
    t["NtDuplicateObject"] = [](Call& c) -> uint32_t {
        const auto source = c.As<Process>(c.Arg(0));
        if (!source) return kInvalidHandle;
        Ref object;
        const uint32_t handle = c.Arg(1);
        if (handle == 0xFFFFFFFF) object = source;
        else if (handle == 0xFFFFFFFE) object = c.Handle(handle);
        else if (source->handles.count(handle)) object = source->handles[handle];
        if (!object) return kInvalidHandle;
        if (c.Arg(6) & 1) source->handles.erase(handle);  // DUPLICATE_CLOSE_SOURCE
        if (const auto target = c.As<Process>(c.Arg(2))) c.Out(c.Arg(3), target->AddHandle(object));
        return kSuccess;
    };

    t["NtCreateDirectoryObject"] = [](Call& c) { return Create(c, std::make_shared<Directory>()); };
    t["NtCreateDirectoryObjectEx"] = t["NtCreateDirectoryObject"];
    t["NtOpenDirectoryObject"] = Open<Directory>;
    t["NtQueryDirectoryObject"] = QueryDirectory;
    t["NtCreateSymbolicLinkObject"] = [](Call& c) {
        auto link = std::make_shared<SymbolicLink>();
        link->target = c.Text(c.Arg(3));
        return Create(c, link);
    };
    t["NtOpenSymbolicLinkObject"] = Open<SymbolicLink>;
    t["NtQuerySymbolicLinkObject"] = [](Call& c) -> uint32_t {
        const auto link = c.As<SymbolicLink>(c.Arg(0));
        if (!link) return kInvalidHandle;
        const uint32_t s = c.Arg(1), bytes = link->target.size() * 2;
        c.Out(c.Arg(2), bytes + 2);
        if (c.Memory().Get<uint16_t>(s + 2) < bytes) return kBufferTooSmall;
        c.Memory().Put<uint16_t>(s, bytes);
        const uint32_t buffer = c.Memory().Get<uint32_t>(s + 4);
        return c.Memory().Write(buffer, link->target.data(), bytes) ? kSuccess : kAccessViolation;
    };
    t["NtMakeTemporaryObject"] = [](Call& c) {
        if (const Ref o = c.Handle(c.Arg(0)); o && !o->name.empty()) c.kernel.Remove(o->name);
        return kSuccess;
    };
    t["NtMakePermanentObject"] = [](Call&) { return kSuccess; };
    t["NtSetInformationObject"] = [](Call&) { return kSuccess; };  // handle flags

    t["NtCreateEvent"] = [](Call& c) {
        auto event = std::make_shared<Event>();
        event->manual = c.Arg(3) == 0;  // NotificationEvent
        event->set = c.Arg(4) & 0xFF;
        return Create(c, event);
    };
    t["NtOpenEvent"] = [](Call& c) {
        PublishCompositorNamed(c.kernel, c.Path(c.Arg(2)));
        return Open<Event>(c);
    };
    auto set = [](Call& c, bool value) -> uint32_t {
        const auto event = c.As<Event>(c.Arg(0));
        if (!event) return kInvalidHandle;
        c.Out(c.Arg(1), event->set);
        event->set = value;
        return kSuccess;
    };
    t["NtSetEvent"] = [set](Call& c) { return set(c, true); };
    t["NtResetEvent"] = [set](Call& c) { return set(c, false); };
    t["NtClearEvent"] = [](Call& c) -> uint32_t {
        const auto event = c.As<Event>(c.Arg(0));
        if (!event) return kInvalidHandle;
        event->set = false;
        return kSuccess;
    };
    t["NtQueryEvent"] = [](Call& c) -> uint32_t {
        const auto event = c.As<Event>(c.Arg(0));
        if (!event) return kInvalidHandle;
        const uint32_t info[2] = {event->manual ? 0u : 1u, event->set};
        return c.Reply(c.Arg(2), c.Arg(3), c.Arg(4), info, sizeof info);
    };
    t["NtCreateMutant"] = [](Call& c) {
        auto mutant = std::make_shared<Mutant>();
        if (c.Arg(3) & 0xFF) mutant->Consume(c.thread.id);
        return Create(c, mutant);
    };
    t["NtOpenMutant"] = Open<Mutant>;
    t["NtReleaseMutant"] = [](Call& c) -> uint32_t {
        const auto mutant = c.As<Mutant>(c.Arg(0));
        if (!mutant || mutant->owner != c.thread.id) return kAccessDenied;
        if (!--mutant->count) mutant->owner = 0;
        return kSuccess;
    };
    t["NtCreateSemaphore"] = [](Call& c) {
        auto semaphore = std::make_shared<Semaphore>();
        semaphore->count = c.Arg(3);
        semaphore->limit = c.Arg(4);
        return Create(c, semaphore);
    };
    t["NtOpenSemaphore"] = Open<Semaphore>;
    t["NtReleaseSemaphore"] = [](Call& c) -> uint32_t {
        const auto semaphore = c.As<Semaphore>(c.Arg(0));
        if (!semaphore) return kInvalidHandle;
        c.Out(c.Arg(2), semaphore->count);
        semaphore->count += c.Arg(1);
        return kSuccess;
    };
    t["NtCreateTimer"] = [](Call& c) { return Create(c, std::make_shared<Timer>()); };
    t["NtCreateTimer2"] = [](Call& c) {
        auto timer = std::make_shared<Timer>();
        return c.Return(c.Arg(0), timer) ? kSuccess : kAccessViolation;
    };
    t["NtSetTimer"] = [](Call& c) -> uint32_t {
        const auto timer = c.As<Timer>(c.Arg(0));
        if (!timer) return kInvalidHandle;
        timer->due = Deadline(c, c.Arg(1));
        return kSuccess;
    };
    t["NtSetTimer2"] = t["NtSetTimer"];
    t["NtDeleteWnfStateName"] = [](Call&) -> uint32_t { return kSuccess; };
    t["NtDeleteWnfStateData"] = [](Call&) -> uint32_t { return kSuccess; };
    // C: is read-only, so a watched directory never changes: the request stays pending.
    t["NtNotifyChangeDirectoryFile"] = [](Call&) -> uint32_t { return kPending; };
    // (timer, class, information, length): class 0 sets it; the due time leads the information and
    // the period in milliseconds is at +20.
    t["NtSetTimerEx"] = [](Call& c) -> uint32_t {
        const auto timer = c.As<Timer>(c.Arg(0));
        if (!timer) return kInvalidHandle;
        if (c.Arg(1)) return kInvalidInfoClass;
        timer->due = Deadline(c, c.Arg(2));
        timer->period = c.Memory().Get<int32_t>(c.Arg(2) + 20) * int64_t{10000};
        return kSuccess;
    };
    t["NtCancelTimer"] = [](Call& c) -> uint32_t {
        if (const auto timer = c.As<Timer>(c.Arg(0))) timer->due = 0;
        return kSuccess;
    };
    t["NtCancelTimer2"] = t["NtCancelTimer"];

    t["NtWaitForSingleObject"] = [](Call& c) {
        return WaitFor(c, {c.Handle(c.Arg(0))}, false, c.Arg(2));
    };
    t["NtWaitForMultipleObjects"] = [](Call& c) {
        std::vector<Ref> objects;
        const uint32_t count = std::min(c.Arg(0), 64u);
        for (uint32_t i = 0; i < count; i++)
            objects.push_back(c.Handle(c.Memory().Get<uint32_t>(c.Arg(1) + 4 * i)));
        return WaitFor(c, objects, c.Arg(2) == 0 /* WaitAll */, c.Arg(4));
    };
    t["NtDelayExecution"] = [](Call& c) {
        const int64_t deadline = Deadline(c, c.Arg(1));
        return c.Wait([deadline]() -> std::optional<uint32_t> {
            if (SystemTime() >= deadline) return kSuccess;
            return std::nullopt;
        });
    };
    // The pair behind SRW locks and condition variables: wait until another thread names you.
    // Ends an alertable wait early. None of our waits end that way yet, so there is nothing to do.
    t["NtAlertThread"] = [](Call&) -> uint32_t { return kSuccess; };
    t["NtAlertThreadByThreadId"] = [](Call& c) -> uint32_t {
        for (const auto& thread : c.process.threads)
            if (thread->id == c.Arg(0)) {
                thread->alerted = true;
                return kSuccess;
            }
        return kInvalidParameter;
    };
    t["NtWaitForAlertByThreadId"] = [](Call& c) {
        const int64_t deadline = Deadline(c, c.Arg(1));
        Thread* thread = &c.thread;
        return c.Wait([thread, deadline]() -> std::optional<uint32_t> {
            if (thread->alerted) {
                thread->alerted = false;
                return 0x101u;  // STATUS_ALERTED
            }
            if (SystemTime() >= deadline) return kTimeout;
            return std::nullopt;
        });
    };
    t["NtAllocateLocallyUniqueId"] = [](Call& c) -> uint32_t {
        static uint64_t next = 0x10000;
        return c.Memory().Put(c.Arg(0), ++next) ? kSuccess : kAccessViolation;
    };
    // Security is not enforced: every object reports the system account and no access list.
    t["NtQuerySecurityObject"] = [](Call& c) -> uint32_t {
        uint8_t sd[44] = {1, 0, 0x04, 0x80, 20, 0, 0, 0, 32, 0, 0, 0};  // self-relative, null DACL
        const uint8_t system_sid[12] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0};
        std::memcpy(sd + 20, system_sid, 12);
        std::memcpy(sd + 32, system_sid, 12);
        c.Out(c.Arg(4), sizeof sd);
        if (c.Arg(3) < sizeof sd) return kBufferTooSmall;
        return c.Memory().Write(c.Arg(2), sd, sizeof sd) ? kSuccess : kAccessViolation;
    };
    // Windows notification facility: no state has ever been published.
    t["NtQueryWnfStateData"] = [](Call& c) {
        c.Out(c.Arg(3), 0);  // change stamp
        c.Out(c.Arg(5), 0);  // size
        return kSuccess;
    };
    // (name*, class, scope, buffer, size): every name exists and nobody listens to it.
    t["NtQueryWnfStateNameInformation"] = [](Call& c) {
        return c.Out(c.Arg(3), c.Arg(1) == 0) ? kSuccess : kAccessViolation;
    };
    t["NtQueryInformationJobObject"] = [](Call&) { return kAccessDenied; };  // in no job
    // Identifiers built from a time, a count and a machine seed.
    t["NtSetUuidSeed"] = [](Call&) { return kSuccess; };
    // The global atom table: short numbers standing for strings, the same for every process.
    t["NtAddAtomEx"] = [](Call& c) -> uint32_t {  // (name, length in bytes, atom*, flags)
        const uint32_t name = c.Arg(0), length = c.Arg(1), out = c.Arg(2);
        uint16_t atom = name < 0x10000 ? name : 0;  // a number given as a name is its own atom
        if (!atom) {
            std::u16string text(length / 2, 0);
            if (length > 510 || !c.Memory().Read(name, text.data(), length & ~1u)) return kInvalidParameter;
            text = Fold(text);
            auto& slot = c.kernel.atoms[text];
            if (!slot) slot = 0xC000 + c.kernel.atoms.size() - 1;
            atom = slot;
        }
        return c.Memory().Put<uint16_t>(out, atom) ? kSuccess : kAccessViolation;
    };
    t["NtAllocateUuids"] = [](Call& c) {  // (time*, range*, sequence*, seed)
        static uint64_t next = 0;
        next = std::max<uint64_t>(next + 0x10000, SystemTime());
        c.Memory().Put<uint64_t>(c.Arg(0), next);
        c.Out(c.Arg(1), 0x10000);
        c.Out(c.Arg(2), 1);
        const uint8_t seed[6] = {2, 'r', 'j', 0, 0, 1};
        c.Memory().Write(c.Arg(3), seed, sizeof seed);
        return kSuccess;
    };
    for (const char* name : {"NtSubscribeWnfStateChange", "NtUnsubscribeWnfStateChange",
                             "NtCreateWnfStateName", "NtDeleteWnfStateData",
                             "NtSetWnfProcessNotificationEvent", "NtGetCompleteWnfStateSubscription"})
        t[name] = [](Call&) { return kSuccess; };
    // (descriptor, token, access, mapping, privileges, length*, granted*, status*): all is allowed.
    t["NtAccessCheck"] = [](Call& c) -> uint32_t {
        const uint32_t access = c.Arg(2);
        c.Out(c.Arg(6), access & 0x02000000 ? 0x1FFFFF : access);
        c.Out(c.Arg(7), kSuccess);
        return kSuccess;
    };
    // No cached language settings: callers read the registry themselves.
    t["NtGetMUIRegistryInfo"] = [](Call&) { return kNotSupported; };
    t["NtIsUILanguageComitted"] = [](Call&) { return kSuccess; };  // Windows' spelling
    t["NtQueryDefaultLocale"] = [](Call& c) {
        c.Out(c.Arg(1), 0x409);
        return kSuccess;
    };
    auto language = [](Call& c) -> uint32_t {
        return c.Memory().Put<uint16_t>(c.Arg(0), 0x409) ? kSuccess : kAccessViolation;
    };
    t["NtQueryDefaultUILanguage"] = language;
    t["NtQueryInstallUILanguage"] = language;
    t["NtPrivilegeCheck"] = [](Call& c) {  // every privilege is held
        c.Memory().Put<uint8_t>(c.Arg(2), 1);
        return kSuccess;
    };
    t["NtMapCMFModule"] = [](Call&) { return kNotSupported; };  // resource cache: none
    // (type, id, context, base*, size*): maps a code page or normalisation table.
    t["NtGetNlsSectionPtr"] = [](Call& c) -> uint32_t {
        const uint32_t type = c.Arg(0), id = c.Arg(1);
        const std::string name = type == 11 ? Format("c_%u.nls", id)
                                 : type == 12 ? Format("norm%s.nls", id == 1 ? "nfc" : id == 2 ? "nfd"
                                                       : id == 5 ? "nfkc" : id == 6 ? "nfkd" : "idna")
                                              : "l_intl.nls";
        const std::string host = c.kernel.HostPath(u"\\Windows\\System32\\" + Widen(name));
        if (host.empty()) return kNameNotFound;
        const auto data = c.kernel.Contents(host);
        const uint32_t at = c.process.Allocate(data->size());
        c.Memory().Write(at, data->data(), data->size());
        c.Out(c.Arg(3), at);
        c.Out(c.Arg(4), data->size());
        return kSuccess;
    };
    // The other forms of the access check. The arguments named are the positions of the desired
    // access, the granted access and the status.
    auto allow = [](int access_at, int granted_at) {
        return [access_at, granted_at](Call& c) -> uint32_t {
            const uint32_t access = c.Arg(access_at);
            c.Out(c.Arg(granted_at), access & 0x02000000 ? 0x1FFFFF : access);
            c.Out(c.Arg(granted_at + 1), kSuccess);
            return kSuccess;
        };
    };
    t["NtAccessCheckByType"] = allow(3, 9);
    t["NtAccessCheckAndAuditAlarm"] = allow(5, 8);
    t["NtAccessCheckByTypeAndAuditAlarm"] = allow(6, 13);
    // (handle, class, buffer, length, returned*): basic, name, type and handle flags.
    t["NtQueryObject"] = [](Call& c) -> uint32_t {
        const Ref object = c.Handle(c.Arg(0));
        if (!object) return kInvalidHandle;
        const uint32_t kind = c.Arg(1), buffer = c.Arg(2), length = c.Arg(3);
        if (kind == 0) {  // attributes, access, handle count, reference count
            uint32_t info[14] = {0, 0x1F0000, 1, 2};
            return c.Reply(buffer, length, c.Arg(4), info, sizeof info);
        }
        if (kind == 4) {
            const uint8_t flags[2] = {};
            return c.Reply(buffer, length, c.Arg(4), flags, sizeof flags);
        }
        if (kind != 1 && kind != 2) return kInvalidInfoClass;
        const std::u16string text = kind == 1 ? object->name : Widen(object->Type());
        const uint32_t header = kind == 1 ? 8 : 0x60, size = header + text.size() * 2 + 2;
        c.Out(c.Arg(4), size);
        if (length < size) return kInfoLengthMismatch;
        std::vector<uint8_t> out(size);
        const uint32_t counts = text.size() * 2 | (text.size() * 2 + 2) << 16, at = buffer + header;
        std::memcpy(&out[0], &counts, 4);
        std::memcpy(&out[4], &at, 4);
        std::memcpy(&out[header], text.data(), text.size() * 2);
        return c.Memory().Write(buffer, out.data(), size) ? kSuccess : kAccessViolation;
    };
    // Kernel drivers cannot run here; our kernel stands in for them, so loading "succeeds".
    for (const char* name : {"NtLoadDriver", "NtUnloadDriver", "NtPlugPlayControl"})
        t[name] = [](Call& c) {
            c.kernel.log("  driver request accepted: " + Narrow(c.Text(c.Arg(0))));
            return kSuccess;
        };
    t["NtYieldExecution"] = [](Call&) { return kSuccess; };

    t["NtCreateIoCompletion"] = [](Call& c) { return Create(c, std::make_shared<IoCompletion>()); };
    t["NtSetIoCompletion"] = [](Call& c) -> uint32_t {
        const auto port = c.As<IoCompletion>(c.Arg(0));
        if (!port) return kInvalidHandle;
        port->queue.push_back({c.Arg(1), c.Arg(2), c.Arg(3), c.Arg(4)});
        return kSuccess;
    };

    t["NtQuerySystemInformation"] = [](Call& c) { return QuerySystem(c, false); };
    t["NtQuerySystemInformationEx"] = [](Call& c) { return QuerySystem(c, true); };
    t["NtQueryPerformanceCounter"] = [](Call& c) -> uint32_t {
        const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count() / 100;
        const int64_t frequency = 10000000;
        if (!c.Memory().Put(c.Arg(0), now)) return kAccessViolation;
        if (c.Arg(1)) c.Memory().Put(c.Arg(1), frequency);
        return kSuccess;
    };
    t["NtQuerySystemTime"] = [](Call& c) -> uint32_t {
        return c.Memory().Put(c.Arg(0), SystemTime()) ? kSuccess : kAccessViolation;
    };
    t["NtDisplayString"] = [](Call& c) {
        std::string text = Narrow(c.Text(c.Arg(0)));
        while (!text.empty() && text.back() == '\n') text.pop_back();
        c.kernel.log("[guest] " + text);
        return kSuccess;
    };
    // Accepted and ignored: tracing, security descriptors, state notifications and the like.
    for (const char* name : {"NtTraceEvent", "NtTraceControl", "NtApphelpCacheControl",
                             "NtSetSecurityObject", "NtUpdateWnfStateData", "NtSerializeBoot",
                             "NtInitializeRegistry", "NtSetSystemInformation", "NtTestAlert",
                             "NtAdjustPrivilegesToken", "NtAdjustGroupsToken",
                             "NtSetInformationToken", "NtFlushProcessWriteBuffers",
                             "NtSetDefaultHardErrorPort",
                             "NtQueryDebugFilterState", "NtSetThreadExecutionState",
                             // Security auditing: there is no audit log.
                             "NtPrivilegeObjectAuditAlarm", "NtPrivilegedServiceAuditAlarm",
                             "NtOpenObjectAuditAlarm", "NtCloseObjectAuditAlarm",
                             "NtDeleteObjectAuditAlarm"})
        t[name] = [](Call&) { return kSuccess; };
    t["NtCreatePagingFile"] = [](Call&) { return kSuccess; };
    t["NtPowerInformation"] = [](Call& c) -> uint32_t {
        const uint32_t out = c.Arg(3), length = c.Arg(4);
        const std::vector<uint8_t> zero(std::min(length, 256u));
        if (out) c.Memory().Write(out, zero.data(), zero.size());
        return kSuccess;
    };
    auto raise = [](Call& c, const char* what) {
        const uint32_t code = what[0] == 'e' ? c.Memory().Get<uint32_t>(c.Arg(0)) : c.Arg(0);
        std::string detail;
        if (what[0] == 'e')
            detail = " at " + c.process.Describe(c.Memory().Get<uint32_t>(c.Arg(0) + 12));
        else if (const uint32_t p = c.Arg(3); p && c.Arg(1))
            detail = " " + Narrow(c.Text(c.Memory().Get<uint32_t>(p)));
        c.kernel.Stop(Format("%s raised %s %08x%s", c.process.image_name.c_str(), what, code,
                             detail.c_str()));
        return kSuccess;
    };
    // (status, parameter count, text mask, parameters, option, response*): a service's way of saying
    // something is wrong. There is no one to ask, so note it and let the caller go on.
    t["NtRaiseHardError"] = [](Call& c) -> uint32_t {
        c.kernel.events.push_back(Format("%s raised hard error %08x", c.process.image_name.c_str(), c.Arg(0)));
        c.kernel.log(c.kernel.events.back());
        c.Out(c.Arg(5), 0);  // returned to the caller
        return kSuccess;
    };
    t["NtRaiseException"] = [raise](Call& c) { return raise(c, "exception"); };
    // A private namespace is a directory found by its boundary descriptor rather than by a name.
    // (handle*, access, attributes, boundary*), the descriptor's total size at +8.
    auto private_namespace = [](Call& c, bool create) -> uint32_t {
        const uint32_t size = c.Memory().Get<uint32_t>(c.Arg(3) + 8);
        if (size < 16 || size > 0x1000) return kInvalidParameter;
        std::vector<uint8_t> boundary(size);
        if (!c.Memory().Read(c.Arg(3), boundary.data(), size)) return kAccessViolation;
        std::u16string path = u"\\PrivateNamespaces";
        std::u16string rest;
        if (!c.kernel.Lookup(path, &rest) || !rest.empty())
            c.kernel.Insert(path, std::make_shared<Directory>(), nullptr);
        uint64_t hash = 1469598103934665603u;  // FNV-1a: a name made from the descriptor
        for (uint8_t byte : boundary) hash = (hash ^ byte) * 1099511628211u;
        path += u"\\" + Widen(Format("%016llx", static_cast<unsigned long long>(hash)));
        Ref found = c.kernel.Lookup(path, &rest);
        if (!rest.empty()) found = nullptr;
        if (create) {
            if (found) return kNameCollision;
            found = std::make_shared<Directory>();
            c.kernel.Insert(path, found, nullptr);
        }
        if (!found) return kPathNotFound;
        return c.Return(c.Arg(0), found) ? kSuccess : kAccessViolation;
    };
    t["NtCreatePrivateNamespace"] = [private_namespace](Call& c) { return private_namespace(c, true); };
    t["NtOpenPrivateNamespace"] = [private_namespace](Call& c) { return private_namespace(c, false); };
}

}  // namespace rj
