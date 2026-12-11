#pragma once

// Guest memory for IOP natives (native audio): IOP RAM with an undo journal, the guest's access rules (alignment,
// bounds: anything the R3000 would fault on declines) and the decline that puts back what a native wrote. Shared by
// CRI's natives (steps 1a / 1b, cri_native.cpp) and snddrv's (step 2, snd_native.cpp); moved here unchanged (Dec 11).
// Every guest integer is u32, as in a register: signed compares, shifts and divisions cast where the guest uses
// slt / sra / div.

#include <cstdint>
#include <cstring>
#include <vector>

namespace kamite::audio::iop_guest
{
    // A native that cannot finish as the module would: what it wrote is put back and the original runs.
    struct Decline
    {
        const char *why;
        uint32_t value;
    };
    [[noreturn]] inline void decline(const char *why, uint32_t value = 0u)
    {
        throw Decline{why, value};
    }

    // ---- IOP RAM with an undo journal: 128-byte pages saved at their first write ----
    class Journal
    {
    public:
        static constexpr uint32_t kPageBits = 7u, kPage = 1u << kPageBits, kMaxPages = 4096u; // 512 KB

        void attach(uint8_t *ram, uint32_t size)
        {
            if (m_ram == ram && m_size == size)
                return;
            m_ram = ram;
            m_size = size;
            m_marks.assign(size >> kPageBits, 0u);
            m_pages.clear();
            m_saved.resize(static_cast<size_t>(kMaxPages) * kPage);
        }
        void touch(uint32_t phys, uint32_t bytes) // phys + bytes <= size (checked by the caller); bytes > 0
        {
            for (uint32_t page = phys >> kPageBits, last = (phys + bytes - 1u) >> kPageBits; page <= last; ++page)
            {
                if (m_marks[page])
                    continue;
                if (m_pages.size() == kMaxPages)
                    decline("journal full");
                m_marks[page] = 1u;
                std::memcpy(m_saved.data() + m_pages.size() * kPage, m_ram + (static_cast<size_t>(page) << kPageBits), kPage);
                m_pages.push_back(page);
            }
        }
        void rollback() // each page was saved once, before its first write: the order does not matter
        {
            for (size_t i = 0; i < m_pages.size(); ++i)
                std::memcpy(m_ram + (static_cast<size_t>(m_pages[i]) << kPageBits), m_saved.data() + i * kPage, kPage);
            clear();
        }
        void clear()
        {
            for (const uint32_t page : m_pages)
                m_marks[page] = 0u;
            m_pages.clear();
        }
        [[nodiscard]] const std::vector<uint32_t> &pages() const { return m_pages; }

    private:
        uint8_t *m_ram = nullptr;
        uint32_t m_size = 0u;
        std::vector<uint8_t> m_marks;
        std::vector<uint32_t> m_pages;
        std::vector<uint8_t> m_saved;
    };

    class Mem
    {
    public:
        Mem(uint8_t *ram, uint32_t size, Journal &journal) : m_ram(ram), m_size(size), m_journal(journal) {}

        // IopMemory::physicalAddress; anything outside RAM (or unaligned: an address error on the R3000) declines
        uint32_t phys(uint32_t address, uint32_t bytes) const
        {
            const uint32_t p = address & 0x1FFFFFFFu;
            if (p > m_size || bytes > m_size - p)
                decline("outside IOP RAM", address);
            return p;
        }
        uint32_t r32(uint32_t a) const
        {
            if (a & 3u)
                decline("unaligned word", a);
            uint32_t v;
            std::memcpy(&v, m_ram + phys(a, 4u), 4u);
            return v;
        }
        uint32_t rs8(uint32_t a) const // lb: sign-extended
        {
            return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(m_ram[phys(a, 1u)])));
        }
        uint32_t ru8(uint32_t a) const // lbu
        {
            return m_ram[phys(a, 1u)];
        }
        uint32_t r16(uint32_t a) const // lhu
        {
            if (a & 1u)
                decline("unaligned halfword", a);
            uint16_t v;
            std::memcpy(&v, m_ram + phys(a, 2u), 2u);
            return v;
        }
        void w8(uint32_t a, uint32_t v)
        {
            const uint32_t p = phys(a, 1u);
            m_journal.touch(p, 1u);
            m_ram[p] = static_cast<uint8_t>(v);
        }
        void w16(uint32_t a, uint32_t v)
        {
            if (a & 1u)
                decline("unaligned halfword", a);
            const uint32_t p = phys(a, 2u);
            m_journal.touch(p, 2u);
            const auto h = static_cast<uint16_t>(v);
            std::memcpy(m_ram + p, &h, 2u);
        }
        void w32(uint32_t a, uint32_t v)
        {
            if (a & 3u)
                decline("unaligned word", a);
            const uint32_t p = phys(a, 4u);
            m_journal.touch(p, 4u);
            std::memcpy(m_ram + p, &v, 4u);
        }
        // bulk access: the range checked once (align = the guest's access size)
        const uint8_t *readSpan(uint32_t a, uint32_t bytes, uint32_t align) const
        {
            if (a & (align - 1u))
                decline("unaligned span", a);
            return m_ram + phys(a, bytes);
        }
        uint8_t *writeSpan(uint32_t a, uint32_t bytes, uint32_t align)
        {
            if (a & (align - 1u))
                decline("unaligned span", a);
            const uint32_t p = phys(a, bytes);
            if (bytes != 0u)
                m_journal.touch(p, bytes);
            return m_ram + p;
        }
        static bool overlap(uint32_t a, uint32_t an, uint32_t b, uint32_t bn)
        {
            const uint32_t pa = a & 0x1FFFFFFFu, pb = b & 0x1FFFFFFFu;
            return an != 0u && bn != 0u && pa < pb + bn && pb < pa + an;
        }

    private:
        uint8_t *m_ram;
        uint32_t m_size;
        Journal &m_journal;
    };

    inline int32_t s32(uint32_t v) { return static_cast<int32_t>(v); }
    inline uint32_t u32(int32_t v) { return static_cast<uint32_t>(v); }
    inline uint16_t load16(const uint8_t *p) { uint16_t v; std::memcpy(&v, p, 2u); return v; }
    inline uint32_t load32(const uint8_t *p) { uint32_t v; std::memcpy(&v, p, 4u); return v; }
    inline void store16(uint8_t *p, uint32_t v) { const auto h = static_cast<uint16_t>(v); std::memcpy(p, &h, 2u); }
    inline void store32(uint8_t *p, uint32_t v) { std::memcpy(p, &v, 4u); }

    // div's remainder (hi); the guest traps (break 7 / 6) where C++ is undefined
    inline uint32_t remainder(uint32_t a, uint32_t b)
    {
        if (b == 0u)
            decline("division by 0 (break 7)");
        if (b == 0xFFFFFFFFu && a == 0x80000000u)
            decline("division overflow (break 6)");
        return u32(s32(a) % s32(b));
    }
    inline uint32_t quotient(uint32_t a, uint32_t b)
    {
        if (b == 0u)
            decline("division by 0 (break 7)");
        if (b == 0xFFFFFFFFu && a == 0x80000000u)
            decline("division overflow (break 6)");
        return u32(s32(a) / s32(b));
    }
}
