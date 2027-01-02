// Runs single routines of the image's own kernel, NTOSKRNL.EXE, in a private address space. Used
// where an answer is Windows' own business to compute: we call its code rather than imitate it.
#include <algorithm>
#include <stdexcept>

#include "kernel.h"

namespace rj {
namespace {

constexpr uint32_t kTrapped = 2, kReturned = 3;  // svc numbers of our own
constexpr uint32_t kStack = 0x40000;

// One thread runs at a time and nothing interrupts it, so these have no work; zero is the
// answer where there is one (the lowest interrupt level).
constexpr const char* kNothingToDo[] = {"KeGetCurrentIrql", "KfRaiseIrql", "KfLowerIrql",
                                      "EtwRegister",      "EtwUnregister", "EtwWrite", "EtwWriteTransfer",
                                      "EtwEventEnabled",  "EtwProviderEnabled"};  // nobody is listening

bool IsNothingToDo(const std::string& name) {
    return std::find(std::begin(kNothingToDo), std::end(kNothingToDo), name) != std::end(kNothingToDo);
}

uint32_t Word(const std::vector<uint8_t>& file, size_t at) {
    uint32_t value = 0;
    if (at + 4 <= file.size()) std::memcpy(&value, &file[at], 4);
    return value;
}

}  // namespace

class NtosHost {
public:
    explicit NtosHost(Kernel& k) : kernel_(k), p_(std::make_shared<Process>(k)) {
        const auto file = k.Contents(k.HostPath(u"\\Windows\\System32\\ntoskrnl.exe"));
        if (file->empty()) throw std::runtime_error("no ntoskrnl.exe on the volume");
        p_->image_name = "ntoskrnl.exe";
        k.MapImage(*p_, *file, "ntoskrnl.exe", &base_);
        // The copy and fill routines read the processor's features from the shared data page.
        if (!p_->space.Reserve(kSharedData, kPage, 2, kMemPrivate) || !p_->space.Commit(kSharedData, kPage, 2))
            throw std::runtime_error("cannot map shared data");
        const uint32_t pe = Word(*file, 0x3C), directories = pe + 24 + 96;
        exports_ = Exports(p_->space, base_, base_ + Word(*file, directories));
        for (const auto& [name, address] : exports_) names_[address & ~1u] = name;

        // Whatever it imports from other drivers traps back to us.
        traps_ = p_->Allocate(0x10000, kExecuteRead);
        uint32_t trap = traps_;
        for (uint32_t at = base_ + Word(*file, directories + 8); p_->space.Get<uint32_t>(at + 16); at += 20) {
            uint32_t names = p_->space.Get<uint32_t>(at), slots = p_->space.Get<uint32_t>(at + 16);
            if (!names) names = slots;
            for (uint32_t i = 0; const uint32_t entry = p_->space.Get<uint32_t>(base_ + names + 4 * i); i++) {
                std::string name = Format("#%u", entry & 0xFFFF);
                if (!(entry & 0x80000000)) {
                    name.clear();
                    for (uint32_t a = base_ + entry + 2; char ch = p_->space.Get<char>(a); a++) name += ch;
                }
                Trap(trap, name);
                p_->space.Put<uint32_t>(base_ + slots + 4 * i, trap | 1);
                trap += 4;
            }
        }
        return_ = trap;
        p_->space.Put<uint32_t>(return_, 0x4770DF00 | kReturned);

        // A table the kernel sets up empty as it boots: 64 buckets of two lists and a lock.
        const uint32_t table = p_->space.Get<uint32_t>(base_ + 0x29F834) - 0x400000 + base_;
        for (uint32_t bucket = table; bucket < table + 64 * 20; bucket += 20)
            for (uint32_t list : {bucket, bucket + 8}) {
                p_->space.Put<uint32_t>(list, list);
                p_->space.Put<uint32_t>(list + 4, list);
            }
        // The character table boot loading would have supplied. The text formatted here is ASCII.
        const uint32_t characters = p_->Allocate(kPage);
        for (uint32_t c = 0; c < 256; c++) p_->space.Put<uint16_t>(characters + 2 * c, c);
        p_->space.Put<uint32_t>(p_->space.Get<uint32_t>(base_ + 0x280080) + 0x208, characters);
        stack_ = p_->Allocate(kStack);
        p_->teb_register = p_->Allocate(0x4000);   // stands for the current thread
        p_->pcr_register = p_->Allocate(0x8000);   // and the processor
        scratch_ = p_->Allocate(0x10000);
        pending_ = true;

        // A system call from inside the kernel would go nowhere: each one traps, by name.
        for (const auto& [name, address] : exports_)
            if (name.rfind("Zw", 0) == 0) Trap(address & ~1u, name);

        // The services of the running kernel that the routines lean on are ours to give.
        for (const char* name : {"ExAllocatePoolWithTag", "ExFreePoolWithTag", "ObReferenceObjectByHandle",
                                 "ObfDereferenceObject", "ObfReferenceObject", "MmMapViewInSystemSpace",
                                 "MmUnmapViewInSystemSpace", "KeQueryPerformanceCounter"})
            if (exports_.count(name)) Trap(exports_.at(name) & ~1u, name);  // the rest are imports
        for (const char* name : kNothingToDo)
            if (exports_.count(name)) Trap(exports_.at(name) & ~1u, name);
        Trap(base_ + 0x9D510, kNothingToDo[0]);  // delivery of pending kernel APCs: there are none
    }

    // The kernel's answer to one policy request (system information class 134).
    uint32_t Policy(const std::vector<uint8_t>& in, uint32_t capacity, std::vector<uint8_t>* out) {
        if (pending_) LoadLicenses(), pending_ = false;  // after the stubs are all in place
        const uint32_t input = p_->Allocate((in.size() + kPage) & ~(kPage - 1));
        p_->space.Write(input, in.data(), in.size());
        p_->space.Put<uint32_t>(scratch_, 0);
        p_->space.Put<uint32_t>(scratch_ + 4, 0);
        const uint32_t stack_args[1] = {scratch_ + 4};
        const uint32_t status = Run(base_ + 0x2CD8BC, {input, static_cast<uint32_t>(in.size()), capacity, scratch_},
                                    stack_args, 1);
        if (status == kSuccess) {
            const uint32_t data = p_->space.Get<uint32_t>(scratch_), size = p_->space.Get<uint32_t>(scratch_ + 4);
            if (size > 0x10000) return kInvalidParameter;
            out->resize(size);
            if (size && !p_->space.Read(data, out->data(), size)) return kAccessViolation;
        }
        return status;
    }

private:
    // Hands the kernel the licensing policy in the image's registry, as its start-up code does.
    void LoadLicenses() {
        RegKey* key = kernel_.FindKey(u"\\Registry\\Machine\\SYSTEM\\ControlSet001\\Control\\ProductOptions", false);
        const Value* policy = key ? key->Find(u"ProductPolicy") : nullptr;
        if (!policy || policy->data.empty()) return kernel_.log("ntoskrnl: the image has no ProductPolicy");
        const uint32_t size = policy->data.size(), data = p_->Allocate((size + kPage) & ~(kPage - 1));
        p_->space.Write(data, policy->data.data(), size);
        const uint32_t status = Run(base_ + 0x335D80, {size, data, 0, 0}, nullptr, 0);
        kernel_.log(Format("ntoskrnl: loaded %u bytes of licensing policy: %08x", size, status));
    }

    void Trap(uint32_t address, const std::string& name) {
        p_->space.Put<uint32_t>(address, 0x4770DF00 | kTrapped);  // svc #2; bx lr
        names_[address] = name;
    }

    uint32_t Run(uint32_t function, const std::array<uint32_t, 4>& args, const uint32_t* more, int count) {
        auto& jit = *p_->jit;
        jit.Regs() = {};
        jit.Regs()[0] = args[0], jit.Regs()[1] = args[1], jit.Regs()[2] = args[2], jit.Regs()[3] = args[3];
        const uint32_t sp = stack_ + kStack - 0x100;
        if (count) p_->space.Write(sp, more, count * 4);
        jit.Regs()[13] = sp;
        jit.Regs()[14] = return_ | 1;
        jit.Regs()[15] = function;
        jit.SetCpsr(0x30);
        p_->ticks = 400000000;
        for (;;) {
            p_->svc = 0;
            const auto why = jit.Run();
            jit.ClearHalt(Dynarmic::HaltReason::UserDefined1);
            jit.ClearHalt(Dynarmic::HaltReason::UserDefined2);
            const uint32_t pc = jit.Regs()[15], lr = jit.Regs()[14];
            if (!p_->fault.empty()) return Fail(p_->fault);
            if (!p_->ticks) return Fail("ran too long");
            if (!Dynarmic::Has(why, Dynarmic::HaltReason::UserDefined2)) continue;
            if (p_->svc == kReturned) return jit.Regs()[0];
            if (p_->svc != kTrapped) return Fail(Format("svc #%u", p_->svc));
            const std::string name = names_[pc - 2];
            if (Serve(name)) continue;
            if (name == "ExAllocatePoolWithTag") {
                jit.Regs()[0] = p_->Allocate((jit.Regs()[1] + kPage) & ~(kPage - 1));
                continue;
            }
            if (name == "ExFreePoolWithTag" || IsNothingToDo(name)) {
                jit.Regs()[0] = 0;
                continue;
            }
            kernel_.log(Format("ntoskrnl needs %s(%x, %x, %x, %x) from %s", name.c_str(), jit.Regs()[0],
                               jit.Regs()[1], jit.Regs()[2], jit.Regs()[3], p_->Describe(lr).c_str()));
            return Fail("unhandled " + name);
        }
    }

    // The kernel services that keep or share memory. A section is simply memory of its own, and
    // its handle and object are the address.
    bool Serve(const std::string& name) {
        auto& r = p_->jit->Regs();
        auto answer = [&](uint32_t value) { r[0] = value; return true; };
        if (name == "KeQueryPerformanceCounter") {  // result through r0, frequency through r1
            p_->space.Put<int64_t>(r[0], SystemTime());
            if (r[1]) p_->space.Put<int64_t>(r[1], 10000000);
            return true;
        }
        if (name == "ZwCreateSection") {
            const uint32_t size = p_->space.Get<uint32_t>(r[3]);
            if (!size || size > 0x1000000) return answer(kInvalidParameter);
            p_->space.Put<uint32_t>(r[0], p_->Allocate((size + kPage - 1) & ~(kPage - 1)));
            return answer(kSuccess);
        }
        if (name == "ObReferenceObjectByHandle") {
            p_->space.Put<uint32_t>(p_->space.Get<uint32_t>(r[13]), r[0]);  // the fifth argument
            return answer(kSuccess);
        }
        if (name == "MmMapViewInSystemSpace") {
            p_->space.Put<uint32_t>(r[1], r[0]);
            return answer(kSuccess);
        }
        if (name == "ZwClose" || name == "ObfDereferenceObject" || name == "ObfReferenceObject" ||
            name == "MmUnmapViewInSystemSpace")
            return answer(kSuccess);
        return false;
    }

    uint32_t Fail(const std::string& why) {
        std::string regs;
        for (int i = 0; i < 13; i++) regs += Format(" r%d=%x", i, p_->jit->Regs()[i]);
        kernel_.log(Format("ntoskrnl: %s at %s lr %s;%s", why.c_str(), p_->Describe(p_->jit->Regs()[15]).c_str(),
                           p_->Describe(p_->jit->Regs()[14]).c_str(), regs.c_str()));
        std::string stack = "ntoskrnl stack:";
        for (uint32_t a = p_->jit->Regs()[13]; a < stack_ + kStack - 0x100; a += 4) {
            const uint32_t word = p_->space.Get<uint32_t>(a);
            if ((word & 1) && word - base_ < 0x523000) stack += Format(" %x", word);
        }
        kernel_.log(stack);
        p_->fault.clear();
        return kNotImplemented;
    }

    Kernel& kernel_;
    bool pending_ = false;
    std::shared_ptr<Process> p_;
    uint32_t base_ = 0, traps_ = 0, return_ = 0, stack_ = 0, scratch_ = 0;
    std::map<std::string, uint32_t> exports_;
    std::map<uint32_t, std::string> names_;
};

uint32_t Kernel::PolicyQuery(const std::vector<uint8_t>& in, uint32_t capacity, std::vector<uint8_t>* out) {
    if (!ntos_) ntos_ = std::make_shared<NtosHost>(*this);
    return ntos_->Policy(in, capacity, out);
}

}  // namespace rj
