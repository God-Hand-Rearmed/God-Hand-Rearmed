#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// IOP natives: host code in place of a function of a loaded IRX (native-next.md item 6, step 1a: CRI's mixer first).
// A module is recognised by words of its image at module-relative offsets (its run base comes from the loader, so a
// different load order still finds it). While the module is resident, each native's entry word is replaced by
// kNativeMarker; save states never hold the marker (the original words are written back while the IOP RAM is saved,
// and a load puts the markers in again), so a state loads in a build with or without natives.
namespace ps2x::iop
{
    inline constexpr uint32_t kNativeMarker = 0x7C4E4154u; // opcode 0x1F: reserved on the R3000, never executed

    // Kernel services a native may ask for (native audio step 1b): only what the replaced code itself calls.
    class NativeServices
    {
    public:
        virtual ~NativeServices() = default;
        // sceSifSetDma (sifman 7), as the guest's import runs it: each transfer's bytes go to the EE now; the transfer id,
        // 0 = refused
        virtual uint32_t sifSetDma(uint32_t descriptors, uint32_t count) = 0;
        // the id the next accepted sceSifSetDma returns, and whether these descriptors would be accepted (no copy)
        [[nodiscard]] virtual uint32_t sifNextDmaId() const = 0;
        [[nodiscard]] virtual bool sifDmaAccepts(uint32_t descriptors, uint32_t count) const = 0;
        // where an import of a loaded module's export goes (the guest's own code, as an import stub's call reaches it): the
        // export's address, 0 = not exported (step 1b part 2: libsd's sceSdBlockTransStatus, to read the word it returns)
        [[nodiscard]] virtual uint32_t importTarget(const char *library, uint16_t ordinal) const = 0;
        // Native audio step 2 (snddrv's worker): an SPU2 register read / write as the guest's own lhu / sh at that address
        // does it (the IOP memory's SPU2 window: the SPU2 first catches up to the IOP clock); false = not an SPU2
        // register (nothing done). The defaults serve hosts without an SPU2 (offline tests of other natives).
        [[nodiscard]] virtual bool spu2Read16(uint32_t address, uint16_t &value)
        {
            (void)address;
            value = 0u;
            return false;
        }
        [[nodiscard]] virtual bool spu2Write16(uint32_t address, uint16_t value)
        {
            (void)address;
            (void)value;
            return false;
        }
        // a kernel semaphore's count (thsemap), -1 = no such semaphore
        [[nodiscard]] virtual int32_t semaphoreCount(int32_t id) const
        {
            (void)id;
            return -1;
        }
    };

    // The shadow's view of the guest's SPU2 register accesses (native audio step 2): every read / write through the IOP
    // memory's SPU2 window, with the pc and the accessing CPU state (one per IOP thread / interrupt context) as the address
    // of its registers (compare &NativeCall::gpr); nullptr = none.
    using Spu2Observer = void (*)(uint32_t physical, uint16_t value, bool write, uint32_t pc, const void *cpu);
    void setSpu2Observer(Spu2Observer observer);
    [[nodiscard]] Spu2Observer spu2Observer();

    // The shadow's view of the guest's own sceSifSetDma: called for each transfer as its bytes are copied (IOP thread).
    using SifDmaObserver = void (*)(uint32_t source, uint32_t destination, const uint8_t *bytes, uint32_t size);
    void setSifDmaObserver(SifDmaObserver observer);
    [[nodiscard]] SifDmaObserver sifDmaObserver();

    struct NativeCall
    {
        std::array<uint32_t, 32> &gpr; // the calling thread's registers: $a0-$a3 the arguments, $v0 the result
        uint8_t *ram;                  // IOP RAM, little-endian
        uint32_t ramSize;
        uint32_t moduleBase;
        uint64_t cycle;            // IOP cycle (logs)
        uint32_t interruptControl; // I_CTRL at the call: what an interpreted CpuSuspendIntr would save (0 / 1)
        NativeServices *services = nullptr;
    };

    enum class NativeResult
    {
        Done,        // the native did the whole function: return to $ra (charges one IOP cycle: K, Dec 9)
        RunOriginal, // the interpreted function runs (a decline, or a shadow comparing at its return)
    };

    using NativeFn = NativeResult (*)(NativeCall &call);
    using NativeReturnFn = void (*)(NativeCall &call); // after RunOriginal: the guest function returned (same thread, $sp)

    struct NativeEntry
    {
        uint32_t offset; // module-relative function entry
        NativeFn fn;
        NativeReturnFn onReturn; // nullptr: nothing to do at the return
        const char *name;
    };

    struct NativeModule
    {
        std::string name;
        std::vector<std::pair<uint32_t, uint32_t>> signature; // (module offset, word) identifying the module's image
        std::vector<NativeEntry> entries;
    };

    // Before the module loads (at startup). A module matching more than one registration takes the first.
    void registerNativeModule(NativeModule module);
    [[nodiscard]] const std::vector<NativeModule> &nativeModules();
}
