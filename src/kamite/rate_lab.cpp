// rate_lab.h. A trial (a line of the KAMITE_LAB file):
//     <name> <who> <frames> <field>=<value> ...
// who = gene, em<i> (the i-th of the enemy list), @<address> or v<vtable>.<i> (the i-th object with that vtable word at
// +0x214) or *<address>+<offset> (through the pointer there); frames in 30 FPS frames; field = a hex offset into the object,
// @<address> or *<address>+<offset>, with :1 / :2 / :4 bytes (4 without), |= instead of = ors, value = hex, F<float>, gene or em<i> (an object's address). Settings among the fields: wait=<30 FPS frames
// before the pokes, 4>, half=1 (poke before the frame's second update), ai=1 (the enemies think), pad=<DualShock buttons
// held from the pokes on, active high, hex>, ly= / lx= (the left stick, hex, 80 = centre), mash=1 (pad down and up, two 30 FPS frames each), rolls=1 (the game's own random numbers from the pokes on, with the 60 FPS pairing:
// the lab's fixed ones are the same every update), room=<hex>.<point> (the F2 room
// jump first; the wait counts from the new room's first frame), task=<function>.<argument> (a free cTaskWork of the scenario runs it),
// copy=<address> (the pokes and the log go to a copy of the object there, in free RAM: its own update never sees it), call=<function> (called
// on the object once an update: a handler of a class no case holds), part=<n> (its part n is logged). KAMITE_LAB_OUT: one record an
// update: u32 trial, u32 update, u32 address, 0x1A00 bytes of the object, 16 bytes of its position, Gene's and em0's positions.
#include "kamite/rate_lab.h"

#ifdef KAMITE_RATE_LAB
#include "kamite/debug_tools.h"
#include "kamite/frame_patches.h"
#include "kamite/game/frame_rate.h"
#include "kamite/game_layout.h"
#include "kamite/log.h"
#include "kamite/npc_tools.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_memory.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace kamite::rate_lab
{
    namespace
    {
        constexpr uint32_t kObject = 0x1A00u;
        struct Poke
        {
            uint32_t offset = 0, bytes = 4, value = 0;
            bool absolute = false, orIn = false;
            uint32_t pointer = 0;
            int object = -2; // -1 Gene, i: em<i>
        };
        struct Trial
        {
            std::string name;
            int who = -1;
            uint32_t at = 0, vtable = 0, frames = 60, wait = 4, pad = 0, lx = 0x80, ly = 0x80, pointer = 0, offset = 0, task = 0, argument = 0, copy = 0, call = 0;
            int room = -1, point = 0, part = -1;
            bool half = false, ai = false, mash = false, rolls = false;
            std::vector<Poke> pokes;
        };
        std::vector<Trial> g_trials;
        size_t g_at = 0;
        uint32_t g_since = 0, g_update = 0, g_object = 0, g_logged = 0;
        bool g_poked = false, g_jumped = false;
        std::FILE *g_out = nullptr;
        std::unordered_map<uint32_t, uint32_t> g_rolls;
        uint32_t rd32(const uint8_t *rdram, uint32_t at)
        {
            uint32_t v = 0;
            std::memcpy(&v, rdram + (at & PS2_RAM_MASK), 4);
            return v;
        }
        std::vector<uint32_t> enemies(const uint8_t *rdram);
        int who(const std::string &s) { return s == "gene" ? -1 : std::atoi(s.c_str() + 2); }
        uint32_t objectOf(const uint8_t *rdram, int w)
        {
            if (w < 0)
                return rd32(rdram, game::GameWork::address(game::GameWork::kPlayerObj));
            const std::vector<uint32_t> list = enemies(rdram);
            return static_cast<size_t>(w) < list.size() ? list[static_cast<size_t>(w)] : 0u;
        }
        std::vector<uint32_t> enemies(const uint8_t *rdram)
        {
            std::vector<uint32_t> out;
            // cEmManage's list, as test_mode reads it
            uint32_t slot = rd32(rdram, 0x5864F0u + 0x500u);
            for (int guard = 0; guard < 64 && slot >= 0x100000u && slot < 0x1FFFFF0u; ++guard)
            {
                const uint32_t em = rd32(rdram, slot + 8u);
                slot = rd32(rdram, slot + 4u);
                if (em < 0x100000u || em >= 0x1FFE000u)
                    continue;
                const uint32_t kind = rd32(rdram, em + 0x2FCu) >> 16;
                if (kind >= 0x200u && kind < 0x280u)
                    out.push_back(em);
            }
            return out;
        }
        // The i-th live object of a class: its vtable word at +0x214 and a position pointer at +0xF0.
        uint32_t byVtable(const uint8_t *rdram, uint32_t vtable, int index)
        {
            for (uint32_t at = 0x500000u; at < 0x1FFE000u; at += 4u)
                if (rd32(rdram, at + 0x214u) == vtable)
                {
                    const uint32_t pos = rd32(rdram, at + 0xF0u);
                    if (pos >= 0x100000u && pos < 0x2000000u && (pos & 3u) == 0u && index-- == 0)
                        return at;
                }
            return 0u;
        }
        // What cTaskWork's set-up writes (0x2D58E8 / 0x2D5918), into the scenario's first free record.
        bool startTask(uint8_t *rdram, uint32_t function, uint32_t argument)
        {
            const uint32_t works = rd32(rdram, 0x5FEB1Cu), count = rd32(rdram, 0x5FEB28u) & 0xFFFFu;
            for (uint32_t k = 0; k < count; ++k)
            {
                const uint32_t at = works + 0x58u * k;
                if ((rd32(rdram, at + 0xCu) & 0xFFFFu) != 0u || rd32(rdram, at + 4u) != 0xFFFFFFFFu || rd32(rdram, at + 0x10u) == 0u)
                    continue;
                const auto put = [&](uint32_t offset, uint32_t value, uint32_t bytes = 4u) { std::memcpy(rdram + at + offset, &value, bytes); };
                put(0x14u, function), put(0x18u, argument), put(0x1Eu, 1u, 2u), put(0x24u, 0x2D5AD8u), put(0x28u, rd32(rdram, at + 0x10u));
                put(0x2Cu, rd32(rdram, at + 8u)), put(0x30u, 0x468CF0u), put(0x34u, rd32(rdram, at + 0x1Cu) & 0xFFFFu);
                std::memset(rdram + 0x5FEB54u + 8u * k, 0, 8);
                put(0xCu, 2u, 2u);
                KM_INFO(Game, "lab: task record " << k);
                return true;
            }
            return false;
        }
        uint32_t subject(const uint8_t *rdram, const Trial &t)
        {
            if (t.pointer)
                return rd32(rdram, t.pointer) ? rd32(rdram, t.pointer) + t.offset : 0u;
            return t.at ? t.at : t.vtable ? byVtable(rdram, t.vtable, t.who) : objectOf(rdram, t.who);
        }
        void position(const uint8_t *rdram, uint32_t obj, float *p)
        {
            std::memset(p, 0, 16);
            const uint32_t at = obj ? rd32(rdram, obj + 0xF0u) : 0u;
            if (at >= 0x100000u && at < 0x2000000u)
                std::memcpy(p, rdram + at, 16);
        }
        bool load()
        {
            static bool ok = [] {
                const char *path = std::getenv("KAMITE_LAB");
                if (!path || !*path)
                    return false;
                std::ifstream in(path);
                for (std::string line; std::getline(in, line);)
                {
                    std::istringstream s(line);
                    Trial t;
                    std::string w, field;
                    if (!(s >> t.name >> w >> t.frames))
                        continue;
                    if (w[0] == '@')
                        t.at = static_cast<uint32_t>(std::strtoul(w.c_str() + 1, nullptr, 16));
                    else if (w[0] == '*')
                    {
                        char *end = nullptr;
                        t.pointer = static_cast<uint32_t>(std::strtoul(w.c_str() + 1, &end, 16));
                        t.offset = *end == '+' ? static_cast<uint32_t>(std::strtoul(end + 1, nullptr, 16)) : 0u;
                    }
                    else if (w[0] == 'v')
                    {
                        char *end = nullptr;
                        t.vtable = static_cast<uint32_t>(std::strtoul(w.c_str() + 1, &end, 16));
                        t.who = *end == '.' ? std::atoi(end + 1) : 0;
                    }
                    else
                        t.who = who(w);
                    while (s >> field)
                    {
                        Poke p;
                        const size_t eq = field.find('='), colon = field.find(':');
                        if (eq == std::string::npos)
                            continue;
                        const std::string key = field.substr(0, eq), set = field.substr(eq + 1);
                        const uint32_t hex = static_cast<uint32_t>(std::strtoul(set.c_str(), nullptr, 16));
                        if (key == "wait" || key == "half" || key == "ai" || key == "mash" || key == "rolls" || key == "pad" || key == "lx" || key == "ly" || key == "room" ||
                            key == "task" || key == "copy" || key == "call" || key == "part")
                        {
                            if (key == "wait")
                                t.wait = static_cast<uint32_t>(std::atoi(set.c_str()));
                            else if (key == "half")
                                t.half = hex != 0u;
                            else if (key == "part")
                                t.part = std::atoi(set.c_str());
                            else if (key == "copy" || key == "call")
                                (key == "copy" ? t.copy : t.call) = hex;
                            else if (key == "mash")
                                t.mash = hex != 0u;
                            else if (key == "rolls")
                                t.rolls = hex != 0u;
                            else if (key == "ai")
                                t.ai = hex != 0u;
                            else if (key == "task")
                            {
                                t.task = hex;
                                const size_t dot = set.find('.');
                                t.argument = dot == std::string::npos ? 0u : static_cast<uint32_t>(std::strtoul(set.c_str() + dot + 1, nullptr, 16));
                            }
                            else if (key == "room")
                            {
                                t.room = static_cast<int>(hex);
                                const size_t dot = set.find('.');
                                t.point = dot == std::string::npos ? 0 : std::atoi(set.c_str() + dot + 1);
                            }
                            else
                                (key == "pad" ? t.pad : key == "lx" ? t.lx : t.ly) = hex;
                            continue;
                        }
                        p.absolute = field[0] == '@' || field[0] == '*';
                        char *end = nullptr;
                        p.offset = static_cast<uint32_t>(std::strtoul(field.c_str() + (p.absolute ? 1 : 0), &end, 16));
                        if (field[0] == '*')
                            p.pointer = p.offset, p.offset = *end == '+' ? static_cast<uint32_t>(std::strtoul(end + 1, nullptr, 16)) : 0u;
                        p.orIn = eq > 0 && field[eq - 1] == '|';
                        if (colon < eq)
                            p.bytes = static_cast<uint32_t>(std::atoi(field.c_str() + colon + 1));
                        const std::string v = field.substr(eq + 1);
                        if (v == "gene" || v.rfind("em", 0) == 0)
                            p.object = who(v);
                        else if (v[0] == 'F')
                        {
                            const float f = std::strtof(v.c_str() + 1, nullptr);
                            std::memcpy(&p.value, &f, 4);
                        }
                        else
                            p.value = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 16));
                        t.pokes.push_back(p);
                    }
                    g_trials.push_back(t);
                }
                if (const char *from = std::getenv("KAMITE_LAB_FROM"))
                    g_at = static_cast<size_t>(std::atoi(from));
                if (const char *out = std::getenv("KAMITE_LAB_OUT"))
                    g_out = std::fopen(out, "ab");
                return true;
            }();
            return ok;
        }
    }

    bool on() { return load(); }

    void loaded() { g_since = g_update = 0, g_poked = g_jumped = false; }

    void pad(uint8_t *status)
    {
        if (!g_poked || g_at >= g_trials.size())
            return;
        const Trial &t = g_trials[g_at];
        const uint32_t frame = g_update / (fps60() ? 2u : 1u);
        const uint32_t held = !t.mash || (frame / 2u & 1u) != 0u ? t.pad : 0u;
        status[2] = static_cast<uint8_t>(~held), status[3] = static_cast<uint8_t>(~(held >> 8));
        status[6] = static_cast<uint8_t>(t.lx), status[7] = static_cast<uint8_t>(t.ly);
    }

    bool liveRolls() { return g_poked && g_at < g_trials.size() && g_trials[g_at].rolls; }

    uint32_t roll(uint32_t site, uint32_t object, bool real)
    {
        uint32_t h = site * 0x9E3779B1u ^ (static_cast<uint32_t>(g_at) + 1u) * 0x85EBCA77u ^ ++g_rolls[site ^ object * 31u] * 0xC2B2AE3Du;
        h ^= h >> 15, h *= 0x2C1B3C6Du, h ^= h >> 13;
        if (!real)
            return h & 0x7FFFFFFFu;
        const float f = static_cast<float>(h >> 9) * (1.0f / 8388608.0f);
        std::memcpy(&h, &f, 4);
        return h;
    }

    Next frame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_rolls.clear();
        if (g_at >= g_trials.size())
            return Next::Finish;
        const Trial &t = g_trials[g_at];
        const uint32_t k = fps60() ? 2u : 1u;
        if (!g_poked)
        {
            npc_tools::setAiOff(!t.ai);
            ++g_since;
            if (t.room >= 0 && !g_jumped)
            {
                if (g_since <= 8u * k)
                    return Next::Continue;
                if (!debug_tools::jumpTo(rdram, ctx, runtime, static_cast<uint16_t>(t.room), static_cast<uint8_t>(t.point)))
                {
                    KM_INFO(Game, "lab: no jump to room " << t.room);
                    ++g_at;
                    return g_at < g_trials.size() ? Next::Reload : Next::Finish;
                }
                rdram[0x583EFAu] = 1u; // cDoor +0x3A: no "where to?" menu on the way
                g_jumped = true, g_since = 0;
                return Next::Continue;
            }
            uint16_t room = 0;
            std::memcpy(&room, rdram + game::GameWork::address(game::GameWork::kRoom), 2);
            if (t.room >= 0 && room != t.room)
                g_since = 0;
            // the counter moves before the update: the pokes land ahead of the 30 FPS frame's first (half=1: second) one
            if (g_since <= t.wait * k || (k > 1u && game::rate::tick(rdram) != t.half))
                return Next::Continue;
            if (t.room >= 0) // what is in the room: the live objects' ids and vtables (the object array [0x754C58]: +4 begin, +8 end)
            {
                std::ostringstream ids;
                const uint32_t array = rd32(rdram, 0x754C58u), begin = rd32(rdram, array + 4u), end = rd32(rdram, array + 8u);
                for (uint32_t at = begin; at < end && at - begin < 0x4000u; at += 4u)
                    if (const uint32_t obj = rd32(rdram, at); obj >= 0x100000u && obj < 0x2000000u)
                        ids << ' ' << std::hex << (rd32(rdram, obj + 0x2FCu) >> 16) << ':' << rd32(rdram, obj + 0x214u) << '@' << obj;
                KM_INFO(Game, "lab: room " << std::hex << t.room << " objects" << ids.str());
            }
            g_object = subject(rdram, t);
            if (g_object == 0u)
            {
                ++g_at;
                return Next::Reload;
            }
            if (t.copy != 0u)
            {
                std::memmove(rdram + t.copy, rdram + g_object, kObject);
                for (uint32_t at = 0; at < kObject; at += 4u) // pointers into itself
                    if (const uint32_t v = rd32(rdram, t.copy + at); v >= g_object && v < g_object + kObject)
                    {
                        const uint32_t moved = v - g_object + t.copy;
                        std::memcpy(rdram + t.copy + at, &moved, 4);
                    }
                g_object = t.copy;
            }
            for (const Poke &p : t.pokes)
            {
                uint32_t v = p.object == -2 ? p.value : objectOf(rdram, p.object), old = 0;
                uint8_t *at = rdram + (((p.pointer ? rd32(rdram, p.pointer) : p.absolute ? 0u : g_object) + p.offset) & PS2_RAM_MASK);
                std::memcpy(&old, at, p.bytes);
                if (p.orIn)
                    v |= old;
                std::memcpy(at, &v, p.bytes);
            }
            if (t.task != 0u && !startTask(rdram, t.task, t.argument))
                KM_INFO(Game, "lab: no free task record");
            g_poked = true;
            KM_INFO(Game, "lab: trial " << g_at << " " << t.name);
        }
        g_logged = t.part < 0 ? g_object : rd32(rdram, rd32(rdram, g_object + 0x278u) + 4u * static_cast<uint32_t>(t.part));
        if (g_out)
        {
            const uint32_t head[3] = {static_cast<uint32_t>(g_at), g_update, g_object};
            float p[12];
            position(rdram, g_object, p), position(rdram, objectOf(rdram, -1), p + 4), position(rdram, objectOf(rdram, 0), p + 8);
            std::fwrite(head, 4, 3, g_out);
            std::fwrite(rdram + (g_logged & PS2_RAM_MASK), 1, kObject, g_out);
            std::fwrite(p, 4, 12, g_out);
        }
        if (t.call != 0u && runtime->hasFunction(t.call))
        {
            const R5900Context saved = *ctx;
            SET_GPR_U32(ctx, 4, g_object);
            ctx->pc = t.call;
            runtime->eeScheduler().beginHostCall();
            runtime->lookupFunction(t.call)(rdram, ctx, runtime);
            runtime->eeScheduler().endHostCall();
            *ctx = saved;
        }
        if (g_update++ < t.frames * k)
            return Next::Continue;
        ++g_at;
        if (g_out)
            std::fflush(g_out);
        return g_at < g_trials.size() ? Next::Reload : Next::Finish;
    }
}
#endif
