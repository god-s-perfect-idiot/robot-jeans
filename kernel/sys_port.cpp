// The thread pool's kernel side (worker factories, completion ports, wait completion packets)
// and message ports.
#include <unistd.h>

#include <algorithm>

#include "kernel.h"

namespace rj {
namespace {

struct WorkerFactory : Object {
    const char* Type() const override { return "TpWorkerFactory"; }
    std::shared_ptr<IoCompletion> port;
    std::weak_ptr<Process> process;
    uint32_t start = 0, parameter = 0, minimum = 0, maximum = 4, stack = 0;
    std::vector<std::shared_ptr<Thread>> workers;
    uint32_t idle = 0;  // workers blocked waiting for work
    uint32_t releases = 0;  // wake-ups asked for without a completion packet
    bool shutdown = false;
};

struct WaitPacket : Object {
    const char* Type() const override { return "WaitCompletionPacket"; }
    Ref target;
    std::shared_ptr<IoCompletion> port;
    Completion completion;
    uint64_t generation = 0;  // bumped to drop a pending association
};

// Starts pool threads: up to the minimum, and one more whenever work is queued with nobody free.
bool Staff(Kernel& kernel, const std::weak_ptr<WorkerFactory>& weak) {
    const auto factory = weak.lock();
    if (!factory || factory->shutdown) return false;
    const auto process = factory->process.lock();
    if (!process || process->ended) return false;
    std::erase_if(factory->workers, [](const auto& t) { return t->ended; });
    bool starting = false;
    for (const auto& t : factory->workers) starting |= t->waiting_in.empty();
    const uint32_t count = factory->workers.size();
    const uint32_t cap = std::min(factory->maximum, 8u);
    if (count < std::min(factory->minimum, cap) ||
        ((!factory->port->queue.empty() || factory->releases) && !factory->idle && !starting && count < cap))
        factory->workers.push_back(kernel.CreateThread(*process, factory->start,
                                                       factory->parameter, factory->stack, false));
    return true;
}

int64_t Deadline(Call& c, uint32_t pointer) {
    if (!pointer) return INT64_MAX;
    const int64_t value = c.Memory().Get<int64_t>(pointer);
    return value <= 0 ? SystemTime() - value : value;
}

// ---- message ports --------------------------------------------------------------------------
// A connection port receives connection requests and the messages of every client. Accepting
// makes a pair: the client's port and the server's port for that client.

constexpr uint32_t kHeader = 24;  // PORT_MESSAGE
constexpr uint16_t kRequest = 1, kReply = 2, kDatagram = 3, kConnectionRequest = 10;

struct Port;
struct Message {
    std::vector<uint8_t> bytes;  // header and data
    uint32_t id = 0, port_context = 0;
    uint32_t context = 0;  // the sender's own value, handed back to it with the reply
    std::shared_ptr<Port> from;  // the client port, for requests
    uint32_t view_base = 0, view_size = 0;  // a client's shared view, as the receiver sees it
    std::shared_ptr<Section> section;  // data passed by reference: mapped when received

    uint16_t Type() const { uint16_t t; std::memcpy(&t, &bytes[4], 2); return t; }
    void Stamp(uint16_t type, uint32_t process, uint32_t thread) {
        std::memcpy(&bytes[4], &type, 2);
        std::memcpy(&bytes[8], &process, 4);
        std::memcpy(&bytes[12], &thread, 4);
        std::memcpy(&bytes[16], &id, 4);
    }
};

// A connecting client may offer a section to be mapped into both ends, for large arguments.
struct PortView {
    std::shared_ptr<Section> section;
    uint32_t offset = 0, size = 0, server_base = 0;
};

struct Port : Object {
    const char* Type() const override { return "ALPC Port"; }
    std::deque<Message> queue;
    std::weak_ptr<Port> peer;         // client <-> server communication port
    std::weak_ptr<Port> connection;   // the named port behind a communication port
    uint32_t context = 0;             // chosen by the server when it accepts
    uint32_t max_message = 0x148;
    PortView view;
    std::weak_ptr<Process> owner;  // of a named port
    bool kernel = false;           // served by us: connections are accepted at once
    std::shared_ptr<IoCompletion> completion;
    uint32_t key = 0;
    std::map<uint32_t, std::optional<Message>> replies;  // requests this port is waiting on
    std::map<uint32_t, uint32_t> expected;  // sent without waiting: id -> the sender's context
    std::map<uint32_t, uint32_t> sent;  // the sender's context of requests being waited on
    std::optional<uint32_t> refused;
    bool Signaled() const override { return !queue.empty(); }

    void Deliver(Message m) {
        queue.push_back(std::move(m));
        if (completion) completion->queue.push_back({key, 0, 0, 0});
    }
};

uint32_t next_message = 1;

bool ReadMessage(Call& c, uint32_t at, Message* m) {
    const uint16_t total = c.Memory().Get<uint16_t>(at + 2);
    const uint16_t data = c.Memory().Get<uint16_t>(at);
    const uint32_t size = std::max<uint32_t>(total, data + kHeader);
    m->bytes.resize(std::max(size, kHeader));
    return c.Memory().Read(at, m->bytes.data(), m->bytes.size());
}

// Data too large for a message travels in a port section: the sender maps a view, fills it and
// names it in a "view" message attribute; the receiver gets its own view of the same memory.
struct PortSections {
    std::map<uint32_t, std::shared_ptr<Section>> sections;  // by ALPC section handle
    std::map<std::pair<Process*, uint32_t>, std::shared_ptr<Section>> views;  // by process and base
    uint32_t next = 0x10;
} port_sections;

uint32_t MapSection(Process& process, const std::shared_ptr<Section>& section) {
    const uint32_t size = static_cast<uint32_t>(section->size);
    const uint32_t base = process.space.Reserve(0, size, kReadWrite, kMemMapped);
    if (!base) return 0;
    if (!process.space.MapShared(base, size, section->fd, 0, kReadWrite)) {
        process.space.Release(base, size);
        return 0;
    }
    process.views[base] = section;
    port_sections.views[{&process, base}] = section;
    return base;
}

// Offset of the view attribute among those the caller made room for.
uint32_t ViewAttribute(uint32_t attributes, uint32_t allocated) {
    return attributes + 8 + (allocated & 0x80000000 ? 12 : 0);
}

// Copies a message out, with the context attribute if the receiver asked for it.
uint32_t WriteMessage(AddressSpace& memory, const Message& m, uint32_t at, uint32_t length_pointer,
                      uint32_t attributes, Process* receiver = nullptr) {
    if (at) {
        if (length_pointer) {
            if (memory.Get<uint32_t>(length_pointer) < m.bytes.size()) return kBufferTooSmall;
            memory.Put<uint32_t>(length_pointer, m.bytes.size());
        }
        if (!memory.Write(at, m.bytes.data(), m.bytes.size())) return kAccessViolation;
    }
    if (attributes) {
        const uint32_t allocated = memory.Get<uint32_t>(attributes);
        uint32_t valid = 0;
        if (m.view_base && (allocated & 0x40000000)) {  // view: flags, section, base, size
            const uint32_t words[4] = {0, 0, m.view_base, m.view_size};
            memory.Write(attributes + 8 + (allocated & 0x80000000 ? 12 : 0), words, sizeof words);
            valid |= 0x40000000;
        }
        if (m.section && receiver && (allocated & 0x40000000)) {
            const uint32_t words[4] = {0, 0, MapSection(*receiver, m.section),
                                       static_cast<uint32_t>(m.section->size)};
            memory.Write(ViewAttribute(attributes, allocated), words, sizeof words);
            valid |= 0x40000000;
        }
        if (allocated & 0x20000000) {  // context: port, message, sequence, message id, callback id
            const uint32_t offset =
                8 + (allocated & 0x80000000 ? 12 : 0) + (allocated & 0x40000000 ? 16 : 0);
            const uint32_t words[5] = {m.port_context, m.context, m.id, m.id, 0};
            memory.Write(attributes + offset, words, sizeof words);
            valid |= 0x20000000;
        }
        memory.Put<uint32_t>(attributes + 4, valid);
    }
    return kSuccess;
}

// Delivers one outgoing message: a reply to whoever is waiting for its id, otherwise a new
// request or datagram to the other end.
uint32_t Send(Call& c, const std::shared_ptr<Port>& port, uint32_t send, uint32_t attributes,
              bool sync, uint32_t* waiting_for) {
    Message m;
    if (!ReadMessage(c, send, &m)) return kAccessViolation;
    if (attributes && (c.Memory().Get<uint32_t>(attributes + 4) & 0x40000000)) {
        const uint32_t view = ViewAttribute(attributes, c.Memory().Get<uint32_t>(attributes));
        const uint32_t base = c.Memory().Get<uint32_t>(view + 8);
        const auto found = port_sections.views.find({&c.process, base});
        if (found != port_sections.views.end()) m.section = found->second;
    }
    uint32_t context = 0;
    if (attributes && (c.Memory().Get<uint32_t>(attributes + 4) & 0x20000000)) {
        const uint32_t allocated = c.Memory().Get<uint32_t>(attributes);
        context = c.Memory().Get<uint32_t>(attributes + 8 + (allocated & 0x80000000 ? 12 : 0) +
                                           (allocated & 0x40000000 ? 16 : 0) + 4);
    }
    uint32_t id;
    std::memcpy(&id, &m.bytes[16], 4);
    // A reply goes back to whoever is waiting for this message id.
    std::shared_ptr<Port> waiter;
    std::vector<std::shared_ptr<Port>> clients = {port->peer.lock()};
    for (const auto& [handle, object] : c.process.handles)
        if (auto other = std::dynamic_pointer_cast<Port>(object)) clients.push_back(other->peer.lock());
    for (const auto& client : clients)
        if (id && client && (client->replies.count(id) || client->expected.count(id))) waiter = client;
    if (waiter) {
        m.id = id;
        m.Stamp(kReply, c.process.id, c.thread.id);
        if (const auto found = waiter->expected.find(id); found != waiter->expected.end()) {
            m.context = found->second;
            waiter->expected.erase(found);
            waiter->Deliver(std::move(m));
        } else {
            m.context = waiter->sent[id];
            waiter->sent.erase(id);
            waiter->replies[id] = std::move(m);
        }
    } else {
        m.id = next_message++;
        const bool request = sync || (m.Type() & 0xFF) != kDatagram;
        m.Stamp(request ? kRequest : kDatagram, c.process.id, c.thread.id);
        c.Memory().Put<uint32_t>(send + 16, m.id);
        auto target = port->connection.lock();
        if (!target) target = port->peer.lock();
        if (!target) return 0xC0000037u;  // port disconnected
        const auto server = port->peer.lock();
        m.port_context = server ? server->context : 0;
        m.from = port;
        if (target->kernel && sync) {  // served by us: every request succeeds, answering nothing
            if (target->name.find(u"CompositorAlpcPort") != std::u16string::npos) {
                if (c.kernel.options.trace) {
                    std::string hex;
                    for (uint8_t b : m.bytes) hex += Format("%02x", b);
                    c.kernel.log("  compositor request " + hex);
                }
                // ClientCreate: command 0, TotalLength 0x24. Reply: command 1, TotalLength 0x28,
                // HRESULT, then dwServerId and dwClientId. CompClient rejects any other length.
                uint16_t total = 0;
                uint32_t command = 0;
                if (m.bytes.size() >= 0x24) {
                    std::memcpy(&total, &m.bytes[2], 2);
                    std::memcpy(&command, &m.bytes[0x18], 4);
                }
                if (total == 0x24 && command == 0) {
                    static uint32_t next_client = 1;
                    m.bytes.assign(0x28, 0);
                    const uint16_t data = 0x10, reply_total = 0x28;
                    const uint32_t reply_command = 1, hr = 0, server_id = 1, client_id = next_client++;
                    std::memcpy(&m.bytes[0], &data, 2);
                    std::memcpy(&m.bytes[2], &reply_total, 2);
                    std::memcpy(&m.bytes[0x18], &reply_command, 4);
                    std::memcpy(&m.bytes[0x1c], &hr, 4);
                    std::memcpy(&m.bytes[0x20], &server_id, 4);
                    std::memcpy(&m.bytes[0x24], &client_id, 4);
                } else {
                    std::fill(m.bytes.begin() + kHeader, m.bytes.end(), 0);
                }
            } else {
                std::fill(m.bytes.begin() + kHeader, m.bytes.end(), 0);
            }
            m.Stamp(kReply, c.process.id, c.thread.id);
            port->sent[m.id] = context, *waiting_for = m.id;
            m.context = context;
            port->replies[*waiting_for] = std::move(m);
            return kSuccess;
        }
        if (sync) port->replies[m.id].reset(), port->sent[m.id] = context, *waiting_for = m.id;
        else if (request) port->expected[m.id] = context;
        target->Deliver(std::move(m));
    }
    return kSuccess;
}

// (port, flags, send, send attributes, receive, receive length*, receive attributes, timeout*)
uint32_t SendReceive(Call& c) {
    const auto port = c.As<Port>(c.Arg(0));
    if (!port) return kInvalidHandle;
    const uint32_t flags = c.Arg(1), send = c.Arg(2), receive = c.Arg(4), length = c.Arg(5),
                   attributes = c.Arg(6);
    const int64_t deadline = Deadline(c, c.Arg(7));
    const bool sync = flags & 0x20000;
    uint32_t waiting_for = 0;
    if (send)
        if (const uint32_t status = Send(c, port, send, c.Arg(3), sync, &waiting_for)) return status;
    if (!receive && !waiting_for) return kSuccess;
    AddressSpace* memory = &c.Memory();
    Process* receiver = &c.process;
    return c.Wait([=]() -> std::optional<uint32_t> {
        if (waiting_for) {
            auto& reply = port->replies[waiting_for];
            if (reply) {
                const uint32_t status = WriteMessage(*memory, *reply, receive, length, attributes, receiver);
                port->replies.erase(waiting_for);
                return status;
            }
        } else if (!port->queue.empty()) {
            const uint32_t status =
                WriteMessage(*memory, port->queue.front(), receive, length, attributes, receiver);
            if (status == kSuccess) port->queue.pop_front();
            return status;
        }
        if (SystemTime() >= deadline) return kTimeout;
        return std::nullopt;
    });
}

// NtReplyWaitReceivePort(port, port context*, reply, receive[, timeout*]): the older interface.
uint32_t ReplyWaitReceive(Call& c, bool timed) {
    const auto port = c.As<Port>(c.Arg(0));
    if (!port) return kInvalidHandle;
    const uint32_t context = c.Arg(1), reply = c.Arg(2), receive = c.Arg(3);
    const int64_t deadline = timed ? Deadline(c, c.Arg(4)) : INT64_MAX;
    if (reply) {
        Message m;
        if (!ReadMessage(c, reply, &m)) return kAccessViolation;
        std::memcpy(&m.id, &m.bytes[16], 4);
        for (const auto& [handle, object] : c.process.handles)
            if (auto other = std::dynamic_pointer_cast<Port>(object))
                if (const auto client = other->peer.lock(); client && client->replies.count(m.id)) {
                    m.Stamp(kReply, c.process.id, c.thread.id);
                    client->replies[m.id] = m;
                    break;
                }
    }
    AddressSpace* memory = &c.Memory();
    return c.Wait([=]() -> std::optional<uint32_t> {
        if (!port->queue.empty()) {
            const Message& m = port->queue.front();
            memory->Put<uint32_t>(context, m.port_context);
            const uint32_t status = WriteMessage(*memory, m, receive, 0, 0);
            port->queue.pop_front();
            return status;
        }
        if (SystemTime() >= deadline) return kTimeout;
        return std::nullopt;
    });
}

// Requests waiting to be accepted, by message id.
std::map<uint32_t, std::weak_ptr<Port>> connecting;

// MobileUI would publish this port. It never starts, because COM security class 134 is unanswered.
// DXGI still asks CompClient for a swap-chain shared state, and CompClient connects here.
void PublishCompositorPort(Kernel& kernel, const std::u16string& path) {
    const std::u16string leaf = u"\\CompositorAlpcPort";
    if (path.size() <= leaf.size() ||
        Fold(path.substr(path.size() - leaf.size())) != Fold(leaf))
        return;
    if (Fold(path).find(u"\\APPCONTAINERNAMEDOBJECTS\\") == std::u16string::npos) return;
    size_t at = 1;
    while (at < path.size()) {
        const size_t cut = path.find(u'\\', at);
        if (cut == std::u16string::npos) break;
        const std::u16string prefix = path.substr(0, cut);
        std::u16string rest;
        if (!kernel.Lookup(prefix, &rest) || !rest.empty())
            kernel.Insert(prefix, std::make_shared<Directory>(), nullptr);
        at = cut + 1;
    }
    auto port = std::dynamic_pointer_cast<Port>(MakeKernelPort());
    port->max_message = 0x400;
    kernel.Insert(path, port, nullptr);
}

// (handle*, name*, object attributes, port attributes, flags, required sid, message, length*,
// send attributes, receive attributes, timeout*)
uint32_t Connect(Call& c, bool extended) {
    std::u16string rest;
    // The extended form names the port with object attributes instead of a string.
    c.kernel.last_path = extended ? c.Path(c.Arg(1)) : c.Text(c.Arg(1));
    auto server = std::dynamic_pointer_cast<Port>(c.kernel.Lookup(c.kernel.last_path, &rest));
    if (!server || !rest.empty()) {
        PublishCompositorPort(c.kernel, c.kernel.last_path);
        rest.clear();
        server = std::dynamic_pointer_cast<Port>(c.kernel.Lookup(c.kernel.last_path, &rest));
    }
    if (!server || !rest.empty()) return kNameNotFound;
    auto client = std::make_shared<Port>();
    client->connection = server;
    Message m;
    const uint32_t at = c.Arg(6), length = c.Arg(7), handle_out = c.Arg(0);
    if (at) {
        if (!ReadMessage(c, at, &m)) return kAccessViolation;
    } else {
        m.bytes.assign(kHeader, 0);
        const uint16_t total = kHeader;
        std::memcpy(&m.bytes[2], &total, 2);
    }
    m.id = next_message++;
    m.Stamp(kConnectionRequest | 0x2000, c.process.id, c.thread.id);
    m.from = client;
    const uint32_t id = m.id;
    connecting[id] = client;
    client->replies[id].reset();
    if (server->kernel) client->replies[id] = std::move(m);
    else server->Deliver(std::move(m));
    const int64_t deadline = Deadline(c, c.Arg(10));
    Process* process = &c.process;
    return c.Wait([=]() -> std::optional<uint32_t> {
        if (client->refused) return *client->refused;
        auto& reply = client->replies[id];
        if (!reply) {
            if (SystemTime() >= deadline) return kTimeout;
            return std::nullopt;
        }
        if (at) WriteMessage(process->space, *reply, at, length, 0);
        client->replies.erase(id);
        process->space.Put<uint32_t>(handle_out, process->AddHandle(client));
        return kSuccess;
    });
}

uint32_t MapPortView(Process& process, const PortView& view) {
    uint32_t base = process.space.Reserve(0, view.size, kReadWrite, kMemMapped);
    if (!base) return 0;
    if (!process.space.MapShared(base, view.size, view.section->fd, view.offset, kReadWrite)) {
        process.space.Release(base, view.size);
        return 0;
    }
    process.views[base] = view.section;
    return base;
}

// NtConnectPort(handle*, name*, quality of service, client view, [sid,] server view, max message*,
// information, information length*): the information travels in a connection request.
uint32_t LegacyConnect(Call& c, bool secure) {
    std::u16string rest;
    const std::u16string name = c.Text(c.Arg(1));
    c.kernel.last_path = name;
    const auto server = std::dynamic_pointer_cast<Port>(c.kernel.Lookup(name, &rest));
    if (!server || !rest.empty()) return kNameNotFound;
    const int shift = secure;
    const uint32_t handle_out = c.Arg(0), info = c.Arg(6 + shift), length = c.Arg(7 + shift);
    c.Out(c.Arg(5 + shift), server->max_message);  // callers check this
    const uint32_t bytes = length ? std::min(c.Memory().Get<uint32_t>(length), 1024u) : 0;
    auto client = std::make_shared<Port>();
    client->connection = server;
    // PORT_VIEW: length, section handle, offset, size, our base, their base.
    if (const uint32_t view = c.Arg(3)) {
        PortView& v = client->view;
        v.section = c.As<Section>(c.Memory().Get<uint32_t>(view + 4));
        if (!v.section || v.section->fd < 0) return kInvalidHandle;
        v.offset = c.Memory().Get<uint32_t>(view + 8);
        v.size = c.Memory().Get<uint32_t>(view + 12);
        if (!v.size) v.size = v.section->size;
        v.size = (v.size + kPage - 1) & ~(kPage - 1);
        const uint32_t mine = MapPortView(c.process, v);
        if (!mine) return kNoMemory;
        if (const auto owner = server->owner.lock()) v.server_base = MapPortView(*owner, v);
        c.Out(view + 12, v.size);
        c.Out(view + 16, mine);
        c.Out(view + 20, v.server_base);
    }
    Message m;
    m.bytes.assign(kHeader + bytes, 0);
    const uint16_t data = bytes, total = kHeader + bytes;
    std::memcpy(&m.bytes[0], &data, 2);
    std::memcpy(&m.bytes[2], &total, 2);
    if (bytes && !c.Memory().Read(info, &m.bytes[kHeader], bytes)) return kAccessViolation;
    m.id = next_message++;
    m.Stamp(kConnectionRequest, c.process.id, c.thread.id);
    m.from = client;
    m.view_base = client->view.server_base;
    m.view_size = client->view.size;
    const uint32_t id = m.id;
    connecting[id] = client;
    client->replies[id].reset();
    if (server->kernel) client->replies[id] = m;
    else server->Deliver(std::move(m));
    Process* process = &c.process;
    return c.Wait([=]() -> std::optional<uint32_t> {
        if (client->refused) return *client->refused;
        auto& reply = client->replies[id];
        if (!reply) return std::nullopt;
        const uint32_t answered = reply->bytes.size() - kHeader;
        if (info && answered) process->space.Write(info, &reply->bytes[kHeader], std::min(answered, bytes));
        client->replies.erase(id);
        process->space.Put<uint32_t>(handle_out, process->AddHandle(client));
        return kSuccess;
    });
}

// NtListenPort(port, message): waits for a connection request. The real kernel's security
// monitor connects to the authority's command port; we play that part.
uint32_t Listen(Call& c) {
    const auto port = c.As<Port>(c.Arg(0));
    if (!port) return kInvalidHandle;
    if (port->name == u"\\SeLsaCommandPort") {
        static std::vector<std::shared_ptr<Port>> monitor;  // our end, kept alive
        auto client = std::make_shared<Port>();
        client->connection = port;
        Message m;
        m.bytes.assign(kHeader, 0);
        const uint16_t total = kHeader;
        std::memcpy(&m.bytes[2], &total, 2);
        m.id = next_message++;
        m.Stamp(kConnectionRequest, 4, 4);
        connecting[m.id] = client;
        monitor.push_back(client);
        port->queue.push_front(std::move(m));
    }
    const uint32_t receive = c.Arg(1);
    AddressSpace* memory = &c.Memory();
    return c.Wait([=]() -> std::optional<uint32_t> {
        if (port->queue.empty()) return std::nullopt;
        const uint32_t status = WriteMessage(*memory, port->queue.front(), receive, 0, 0);
        port->queue.pop_front();
        return status;
    });
}

// NtAcceptConnectPort(handle*, port context, request, accept, server view, client view)
uint32_t LegacyAccept(Call& c) {
    Message m;
    if (!ReadMessage(c, c.Arg(2), &m)) return kAccessViolation;
    uint32_t id;
    std::memcpy(&id, &m.bytes[16], 4);
    const auto client = connecting[id].lock();
    connecting.erase(id);
    if (!client) return kInvalidParameter;
    if (!(c.Arg(3) & 0xFF)) {
        client->refused = 0xC0000041;
        return kSuccess;
    }
    auto server = std::make_shared<Port>();
    server->connection = client->connection;
    server->peer = client;
    server->context = c.Arg(1);
    client->peer = server;
    if (const uint32_t remote = c.Arg(5); remote && client->view.server_base) {
        c.Out(remote + 4, client->view.size);  // REMOTE_PORT_VIEW: length, size, base
        c.Out(remote + 8, client->view.server_base);
    }
    m.id = id;
    m.Stamp(kReply, c.process.id, c.thread.id);
    client->replies[id] = std::move(m);
    return c.Return(c.Arg(0), server) ? kSuccess : kAccessViolation;
}

// NtRequestWaitReplyPort(port, request, reply)
uint32_t RequestWaitReply(Call& c) {
    const auto port = c.As<Port>(c.Arg(0));
    if (!port) return kInvalidHandle;
    Message m;
    if (!ReadMessage(c, c.Arg(1), &m)) return kAccessViolation;
    auto target = port->connection.lock();
    if (!target) return 0xC0000037;
    const auto server = port->peer.lock();
    m.id = next_message++;
    m.Stamp(kRequest, c.process.id, c.thread.id);
    m.port_context = server ? server->context : 0;
    const uint32_t id = m.id, reply_at = c.Arg(2);
    port->replies[id].reset();
    if (target->kernel) {  // our security monitor: every command succeeds
        std::fill(m.bytes.begin() + kHeader, m.bytes.end(), 0);
        m.Stamp(kReply, c.process.id, c.thread.id);
        port->replies[id] = std::move(m);
    } else {
        target->Deliver(std::move(m));
    }
    AddressSpace* memory = &c.Memory();
    return c.Wait([=]() -> std::optional<uint32_t> {
        auto& reply = port->replies[id];
        if (!reply) return std::nullopt;
        const uint32_t status = WriteMessage(*memory, *reply, reply_at, 0, 0);
        port->replies.erase(id);
        return status;
    });
}

// (handle*, connection port, flags, object attributes, port attributes, port context, request,
// attributes, accept)
uint32_t Accept(Call& c) {
    const auto connection = c.As<Port>(c.Arg(1));
    if (!connection) return kInvalidHandle;
    Message m;
    if (!ReadMessage(c, c.Arg(6), &m)) return kAccessViolation;
    uint32_t id;
    std::memcpy(&id, &m.bytes[16], 4);
    const auto client = connecting[id].lock();
    connecting.erase(id);
    if (!client) return kInvalidParameter;
    if (!(c.Arg(8) & 0xFF)) {
        client->refused = 0xC0000041;  // connection refused
        return kSuccess;
    }
    auto server = std::make_shared<Port>();
    server->connection = connection;
    server->peer = client;
    server->context = c.Arg(5);
    client->peer = server;
    m.id = id;
    m.Stamp(kReply, c.process.id, c.thread.id);
    client->replies[id] = std::move(m);
    return c.Return(c.Arg(0), server) ? kSuccess : kAccessViolation;
}

// NtCreatePort(handle*, attributes, max information, max message, pool)
uint32_t CreatePort(Call& c);
uint32_t CreateLegacyPort(Call& c) {
    const uint32_t max_message = c.Arg(3), handle_out = c.Arg(0);
    const uint32_t status = CreatePort(c);
    if (status == kSuccess && max_message)
        if (const auto port = c.As<Port>(c.Memory().Get<uint32_t>(handle_out)))
            port->max_message = max_message;
    return status;
}

// (handle*, object attributes, port attributes)
uint32_t CreatePort(Call& c) {
    auto port = std::make_shared<Port>();
    for (const auto& p : c.kernel.processes)
        if (p.get() == &c.process) port->owner = p;
    const std::u16string path = c.Path(c.Arg(1));
    if (!path.empty()) {
        const uint32_t status = c.kernel.Insert(path, port, nullptr);
        if (status != kSuccess) return status;
    }
    return c.Return(c.Arg(0), port) ? kSuccess : kAccessViolation;
}

// FILE_IO_COMPLETION_INFORMATION: key, context, status, information.
void PutCompletion(AddressSpace& memory, uint32_t at, const Completion& c) {
    const uint32_t words[4] = {c.key, c.context, c.status, c.information};
    memory.Write(at, words, sizeof words);
}

uint32_t RemoveCompletions(Call& c, const std::shared_ptr<IoCompletion>& port, uint32_t entries,
                           uint32_t count, uint32_t removed, int64_t deadline,
                           std::function<void()> woken) {
    AddressSpace* memory = &c.Memory();
    return c.Wait([=]() -> std::optional<uint32_t> {
        uint32_t n = 0;
        while (n < count && !port->queue.empty()) {
            PutCompletion(*memory, entries + 16 * n++, port->queue.front());
            port->queue.pop_front();
        }
        if (!n && SystemTime() < deadline) return std::nullopt;
        if (removed) memory->Put<uint32_t>(removed, n);
        if (woken) woken();
        return n ? kSuccess : kTimeout;
    });
}

}  // namespace

// A port the real kernel serves itself, such as the security monitor's.
Ref MakeKernelPort() {
    auto port = std::make_shared<Port>();
    port->kernel = true;
    port->max_message = 0x100;  // lsass insists
    return port;
}

void RegisterPortCalls(HandlerTable& t) {
    t["NtAlpcCreatePort"] = CreatePort;
    t["NtListenPort"] = Listen;
    t["NtConnectPort"] = [](Call& c) { return LegacyConnect(c, false); };
    t["NtSecureConnectPort"] = [](Call& c) { return LegacyConnect(c, true); };
    t["NtAcceptConnectPort"] = LegacyAccept;
    t["NtCompleteConnectPort"] = [](Call&) { return kSuccess; };
    t["NtRequestWaitReplyPort"] = RequestWaitReply;
    t["NtReplyWaitReceivePort"] = [](Call& c) { return ReplyWaitReceive(c, false); };
    t["NtReplyWaitReceivePortEx"] = [](Call& c) { return ReplyWaitReceive(c, true); };
    t["NtCreatePort"] = CreateLegacyPort;  // the older interface to the same object
    t["NtCreateWaitablePort"] = CreateLegacyPort;  // waiting on the port itself is not supported
    t["NtAlpcSendWaitReceivePort"] = SendReceive;
    t["NtAlpcConnectPort"] = [](Call& c) { return Connect(c, false); };
    t["NtAlpcConnectPortEx"] = [](Call& c) { return Connect(c, true); };
    t["NtAlpcAcceptConnectPort"] = Accept;
    t["NtAlpcSetInformation"] = [](Call& c) -> uint32_t {
        const auto port = c.As<Port>(c.Arg(0));
        if (!port) return kInvalidHandle;
        if (c.Arg(1) == 2) {  // associate a completion port: key, handle
            port->completion = c.As<IoCompletion>(c.Memory().Get<uint32_t>(c.Arg(2) + 4));
            port->key = c.Memory().Get<uint32_t>(c.Arg(2));
            if (port->completion)
                for (size_t i = 0; i < port->queue.size(); i++)
                    port->completion->queue.push_back({port->key, 0, 0, 0});
        }
        return kSuccess;
    };
    t["NtAlpcQueryInformation"] = [](Call& c) -> uint32_t {
        const auto port = c.As<Port>(c.Arg(0));
        if (!port) return kInvalidHandle;
        if (c.Arg(1) != 0) return kInvalidInfoClass;
        const uint32_t basic[3] = {0, 0, port->context};  // flags, sequence, context
        return c.Reply(c.Arg(2), c.Arg(3), c.Arg(4), basic, sizeof basic);
    };
    // (port, message, class, buffer, length, returned*)
    t["NtAlpcQueryInformationMessage"] = [](Call& c) -> uint32_t {
        const uint32_t kind = c.Arg(2), length = c.Arg(4);
        const uint8_t system_sid[12] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0};
        if (kind == 0) return c.Reply(c.Arg(3), length, c.Arg(5), system_sid, sizeof system_sid);
        const uint64_t modified = 1;
        if (kind == 1) return c.Reply(c.Arg(3), length, c.Arg(5), &modified, sizeof modified);
        return kInvalidInfoClass;
    };
    // (port, flags, section, size, port section handle*, actual size*)
    t["NtAlpcCreatePortSection"] = [](Call& c) -> uint32_t {
        auto section = std::make_shared<Section>();
        section->size = (c.Arg(3) + 0xFFFFull) & ~0xFFFFull;
        if (!section->size || section->size > (64u << 20)) return kInvalidParameter;
        section->fd = AnonymousFile();
        if (section->fd < 0 || ftruncate(section->fd, section->size) != 0) return kNoMemory;
        const uint32_t handle = port_sections.next += 4;
        port_sections.sections[handle] = section;
        c.Out(c.Arg(4), handle);
        c.Out(c.Arg(5), section->size);
        return kSuccess;
    };
    // (port, flags, view attribute {flags, section handle, base, size})
    t["NtAlpcCreateSectionView"] = [](Call& c) -> uint32_t {
        const uint32_t view = c.Arg(2);
        const auto found = port_sections.sections.find(c.Memory().Get<uint32_t>(view + 4));
        if (found == port_sections.sections.end()) return kInvalidHandle;
        const uint32_t base = MapSection(c.process, found->second);
        if (!base) return kNoMemory;
        c.Out(view + 8, base);
        c.Out(view + 12, found->second->size);
        return kSuccess;
    };
    t["NtAlpcDeleteSectionView"] = [](Call& c) -> uint32_t {  // (port, flags, base)
        const uint32_t base = c.Arg(2);
        const auto found = port_sections.views.find({&c.process, base});
        if (found == port_sections.views.end()) return kInvalidParameter;
        c.process.space.Release(base, static_cast<uint32_t>(found->second->size));
        c.process.views.erase(base);
        port_sections.views.erase(found);
        return kSuccess;
    };
    t["NtAlpcDeletePortSection"] = [](Call& c) -> uint32_t {  // (port, flags, handle)
        return port_sections.sections.erase(c.Arg(2)) ? kSuccess : kInvalidHandle;
    };
    // A message buffer set aside in advance: messages are never short of memory here.
    t["NtAlpcCreateResourceReserve"] = [](Call& c) -> uint32_t {  // (port, flags, size, id*)
        return c.Out(c.Arg(3), port_sections.next += 4) ? kSuccess : kAccessViolation;
    };
    t["NtAlpcDeleteResourceReserve"] = [](Call&) { return kSuccess; };
    // A client's identity, captured once for reuse. There is only one identity here.
    t["NtAlpcCreateSecurityContext"] = [](Call& c) -> uint32_t {  // (port, flags, {flags, qos, handle})
        return c.Out(c.Arg(2) + 8, port_sections.next += 4) ? kSuccess : kAccessViolation;
    };
    t["NtAlpcDeleteSecurityContext"] = [](Call&) { return kSuccess; };
    t["NtAlpcRevokeSecurityContext"] = [](Call&) { return kSuccess; };
    t["NtAlpcCancelMessage"] = [](Call&) { return kSuccess; };
    t["NtAlpcDisconnectPort"] = [](Call&) { return kSuccess; };
    // (handle*, access, attributes, completion port, process, start, parameter, max, reserve, commit)
    t["NtCreateWorkerFactory"] = [](Call& c) -> uint32_t {
        auto factory = std::make_shared<WorkerFactory>();
        factory->port = c.As<IoCompletion>(c.Arg(3));
        const auto process = c.As<Process>(c.Arg(4));
        if (!factory->port || !process) return kInvalidHandle;
        factory->process = process;
        factory->start = c.Arg(5);
        factory->parameter = c.Arg(6);
        if (c.Arg(7)) factory->maximum = c.Arg(7);
        factory->stack = c.Arg(8);
        Kernel* kernel = &c.kernel;
        std::weak_ptr<WorkerFactory> weak = factory;
        c.kernel.pumps.push_back([kernel, weak] { return Staff(*kernel, weak); });
        return c.Return(c.Arg(0), factory) ? kSuccess : kAccessViolation;
    };
    t["NtSetInformationWorkerFactory"] = [](Call& c) -> uint32_t {
        const auto factory = c.As<WorkerFactory>(c.Arg(0));
        if (!factory) return kInvalidHandle;
        const uint32_t kind = c.Arg(1), value = c.Memory().Get<uint32_t>(c.Arg(2));
        if (kind == 4) factory->minimum = value;
        if (kind == 5) factory->maximum = value;
        return kSuccess;
    };
    t["NtWorkerFactoryWorkerReady"] = [](Call&) { return kSuccess; };
    t["NtReleaseWorkerFactoryWorker"] = [](Call& c) -> uint32_t {
        const auto factory = c.As<WorkerFactory>(c.Arg(0));
        if (!factory) return kInvalidHandle;
        factory->releases++;
        return kSuccess;
    };
    t["NtShutdownWorkerFactory"] = [](Call& c) -> uint32_t {
        const auto factory = c.As<WorkerFactory>(c.Arg(0));
        if (!factory) return kInvalidHandle;
        factory->shutdown = true;
        return kSuccess;
    };
    // (factory, packets, count, returned*, deferred work*)
    t["NtWaitForWorkViaWorkerFactory"] = [](Call& c) -> uint32_t {
        const auto factory = c.As<WorkerFactory>(c.Arg(0));
        if (!factory) return kInvalidHandle;
        // Deferred work {message, port handle, flags}: a reply to send before sleeping.
        if (const uint32_t work = c.Arg(4)) {
            const uint32_t message = c.Memory().Get<uint32_t>(work);
            const auto target = c.As<Port>(c.Memory().Get<uint32_t>(work + 4));
            uint32_t waiting_for = 0;
            if (message && target) Send(c, target, message, 0, false, &waiting_for);
        }
        factory->idle++;
        const uint32_t entries = c.Arg(1), count = c.Arg(2), removed = c.Arg(3);
        AddressSpace* memory = &c.Memory();
        return c.Wait([=]() -> std::optional<uint32_t> {
            auto& queue = factory->port->queue;
            if (queue.empty() && !factory->releases) return std::nullopt;
            uint32_t n = 0;
            while (n < count && !queue.empty()) {
                PutCompletion(*memory, entries + 16 * n++, queue.front());
                queue.pop_front();
            }
            if (!n) {  // woken to look at the pool's own queue: one empty packet
                factory->releases--;
                PutCompletion(*memory, entries, Completion{});
                n = 1;
            }
            memory->Put<uint32_t>(removed, n);
            factory->idle--;
            return kSuccess;
        });
    };

    // (port, key*, context*, status block*, timeout*)
    t["NtRemoveIoCompletion"] = [](Call& c) -> uint32_t {
        const auto port = c.As<IoCompletion>(c.Arg(0));
        if (!port) return kInvalidHandle;
        const uint32_t key = c.Arg(1), context = c.Arg(2), block = c.Arg(3);
        const int64_t deadline = Deadline(c, c.Arg(4));
        AddressSpace* memory = &c.Memory();
        return c.Wait([=]() -> std::optional<uint32_t> {
            if (port->queue.empty())
                return SystemTime() < deadline ? std::nullopt : std::optional<uint32_t>(kTimeout);
            const Completion done = port->queue.front();
            port->queue.pop_front();
            memory->Put(key, done.key);
            memory->Put(context, done.context);
            memory->Put(block, done.status);
            memory->Put(block + 4, done.information);
            return kSuccess;
        });
    };
    // (port, entries, count, removed*, timeout*, alertable)
    t["NtRemoveIoCompletionEx"] = [](Call& c) -> uint32_t {
        const auto port = c.As<IoCompletion>(c.Arg(0));
        if (!port) return kInvalidHandle;
        return RemoveCompletions(c, port, c.Arg(1), c.Arg(2), c.Arg(3), Deadline(c, c.Arg(4)), {});
    };

    t["NtCreateWaitCompletionPacket"] = [](Call& c) -> uint32_t {
        return c.Return(c.Arg(0), std::make_shared<WaitPacket>()) ? kSuccess : kAccessViolation;
    };
    // (packet, port, target, key, context, status, information, already signalled*)
    t["NtAssociateWaitCompletionPacket"] = [](Call& c) -> uint32_t {
        const auto packet = c.As<WaitPacket>(c.Arg(0));
        const auto port = c.As<IoCompletion>(c.Arg(1));
        const Ref target = c.Handle(c.Arg(2));
        if (!packet || !port || !target) return kInvalidHandle;
        packet->completion = {c.Arg(3), c.Arg(4), c.Arg(5), c.Arg(6)};
        const uint64_t generation = ++packet->generation;
        const bool ready = target->Signaled();
        if (c.Arg(7)) c.Memory().Put<uint8_t>(c.Arg(7), ready);
        c.kernel.pumps.push_back([packet, port, target, generation] {
            if (packet->generation != generation) return false;
            if (!target->Signaled()) return true;
            target->Consume(0);
            port->queue.push_back(packet->completion);
            return false;
        });
        return kSuccess;
    };
    t["NtCancelWaitCompletionPacket"] = [](Call& c) -> uint32_t {
        const auto packet = c.As<WaitPacket>(c.Arg(0));
        if (!packet) return kInvalidHandle;
        packet->generation++;
        return kSuccess;
    };
}

}  // namespace rj
