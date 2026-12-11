// native_fuzz.h. A spec (tools/native/fuzz/*.txt), one function a block; '#' starts a comment:
//     fn <name> <address> gene|em [<frame bytes>]    the native, and what its object is cloned from
//     f <offset>:<bytes> <values>                    a field of the object, drawn for every call (and rewritten by stubs)
//     F <offset>:<bytes> <values>                    the same, never rewritten by a stub
//     g <address>:<bytes> <values>                   a global; with a name in front (a+10:4, b+0:1, s+0:4): the object A / B, the buffer
//     a <n> <values>                                 the entry's argument a<n>
//     r <callee> <values>                            what the callee returns in v0 (default 0 / 1 / small)
//     q <callee> <values>                            ... in f0
//     x <callee>                                     the callee runs for real (a leaf)
//     w <callee> <arg> <bytes>                       the callee fills the memory its argument points at with floats
//     i <callee> <arg> <bytes>                       the memory its argument points at is compared (a pointer into the
//                                                    caller's frame: 12 bytes unless said)
//     ra <values>                                    the entry's return address (default 0x100008): for code that tells
//                                                    its callers apart
//     inner                                          the original is the function a C++ replace() wraps at the address
//                                                    (its native goes under the wrapper: native.cpp kUnderHooks)
//     hold                                           an enemy dispatcher: the step hold's records seeded (seedHold)
//     kind                                           an enemy kind's handler: run inside its kind's dispatch (batch E)
// The options run (KAMITE_FUZZ_OPTIONS) also puts the Modern camera's enemy view on, with the free camera's yaw drawn
// for every call (kamite::enemy_view).
// values: hex numbers and ranges (0 1 5..9), floats (f0.5, f-1..1), @self @a @b @s @gene, @a+10 ..., one drawn evenly.
#include "kamite/native_fuzz.h"

#ifdef KAMITE_RATE_LAB
#include "kamite/enemy_view.h"
#include "kamite/frame_patches.h"
#include "kamite/function_hooks.h"
#include "kamite/game/countdown_notes.h"
#include "kamite/game/frame_rate.h"
#include "kamite/game/guest_call.h"
#include "kamite/game/step_hold.h"
#include "kamite/game_layout.h"
#include "kamite/mash_assist.h"
#include "kamite/native/ee_ctx.h"
#include "kamite/native/native_function.h"
#include "ps2_runtime.h"
#include "runtime/ps2_address.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <sys/mman.h>
#include <unordered_map>
#include <vector>

extern std::atomic<uint64_t> g_ps2xEeDeferBudget; // EeScheduler.cpp: checkpoints below it only add up
extern uint64_t g_ps2xEeDeferred;
extern const uint32_t g_ps2RecompiledFunctionTableBase, g_ps2RecompiledFunctionTableSlotCount;

namespace kamite::native
{
    int g_callInts = 8, g_callFloats = 0; // RealEnv::callGuest: what the native said it passes
}

namespace kamite::native_fuzz
{
    namespace
    {
        namespace ee = kamite::native::ee;
        namespace hold = kamite::game::rate::hold;
        namespace cd = kamite::game::rate::countdown;
        using kamite::native::NativeFunction;
        constexpr uint32_t kRam = 0x2000000u, kPage = 0x1000u;
        // Where the clones live (the RAM is put back after every call, and nothing but the function under test runs).
        constexpr uint32_t kSelf = 0x1C00000u, kObjA = 0x1C10000u, kObjB = 0x1C20000u, kBuffer = 0x1C30000u, kStackTop = 0x1C60000u;
        constexpr uint32_t kClone = 0x2400u, kReturn = 0x00100008u;

        struct Value
        {
            enum Kind { Int, Float, Pointer } kind = Int;
            int64_t a = 0, b = 0;
            float fa = 0, fb = 0;
        };
        struct Field
        {
            uint32_t address = 0, bytes = 4;
            std::vector<Value> values;
            bool stubs = true;
        };
        struct Callee
        {
            std::vector<Value> v0, f0;
            bool real = false;
            std::vector<std::pair<int, uint32_t>> writes, reads;
        };
        struct Spec
        {
            std::string name;
            uint32_t address = 0, frame = 0;
            bool gene = true;
            std::vector<Field> fields;
            std::vector<std::pair<int, std::vector<Value>>> args;
            std::vector<Value> ra;
            bool inner = false;
            // `hold`: an enemy dispatcher's step hold, its records seeded as the update before left them (batch E, Dec 11: the
            // kinds' updates call their mode as a stub, so no handler of theirs changes the state between the halves)
            bool hold = false;
            // `kind`: an enemy kind's handler, run inside its update's dispatch (the step hold's stacks name it, so its
            // fall-through stores note the state they leave: step_hold.cpp kindFellThrough)
            bool kind = false;
            std::unordered_map<uint32_t, Callee> callees;
        };

        std::FILE *g_report = stdout; // KAMITE_FUZZ_OUT (GHR keeps its own stdout)
        uint32_t g_geneObj = 0;
        bool g_options = false; // KAMITE_FUZZ_OPTIONS
        uint64_t g_state = 1;
        uint32_t rnd()
        {
            g_state += 0x9E3779B97F4A7C15ull;
            uint64_t z = g_state;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            return static_cast<uint32_t>(z ^ (z >> 31));
        }
        float rndFloat(float a, float b) { return a + (b - a) * (static_cast<float>(rnd() >> 8) / 16777216.0f); }

        std::vector<Value> parseValues(std::istringstream &s)
        {
            std::vector<Value> out;
            for (std::string t; s >> t;)
            {
                if (t[0] == '#')
                    break;
                Value v;
                if (t[0] == '@')
                {
                    v.kind = Value::Pointer;
                    const size_t plus = t.find('+');
                    const std::string n = t.substr(1, plus == std::string::npos ? plus : plus - 1);
                    const uint32_t off = plus == std::string::npos ? 0u : static_cast<uint32_t>(std::strtoul(t.c_str() + plus + 1, nullptr, 16));
                    v.a = (n == "self" ? kSelf : n == "a" ? kObjA : n == "b" ? kObjB : n == "s" ? kBuffer : g_geneObj) + off;
                }
                else if (t[0] == 'f')
                {
                    v.kind = Value::Float;
                    const size_t dots = t.find("..");
                    v.fa = std::strtof(t.c_str() + 1, nullptr);
                    v.fb = dots == std::string::npos ? v.fa : std::strtof(t.c_str() + dots + 2, nullptr);
                }
                else
                {
                    const size_t dots = t.find("..");
                    v.a = std::strtoll(t.c_str(), nullptr, 16);
                    v.b = dots == std::string::npos ? v.a : std::strtoll(t.c_str() + dots + 2, nullptr, 16);
                }
                out.push_back(v);
            }
            return out;
        }
        uint32_t draw(const std::vector<Value> &values)
        {
            if (values.empty())
                return rnd();
            const Value &v = values[rnd() % values.size()];
            if (v.kind == Value::Pointer)
                return static_cast<uint32_t>(v.a);
            if (v.kind == Value::Int)
                return static_cast<uint32_t>(v.a + static_cast<int64_t>(rnd() % static_cast<uint64_t>(v.b - v.a + 1)));
            const float f = v.fa == v.fb ? v.fa : rndFloat(v.fa, v.fb);
            uint32_t bits;
            std::memcpy(&bits, &f, 4);
            return bits;
        }
        std::vector<Spec> parse(const char *path)
        {
            std::vector<Spec> out;
            std::ifstream in(path);
            int at = 0;
            for (std::string line; std::getline(in, line);)
            {
                ++at;
                std::istringstream s(line);
                std::string k, t;
                if (!(s >> k) || k[0] == '#')
                    continue;
                if (k == "fn")
                {
                    Spec f;
                    std::string address, who;
                    s >> f.name >> address >> who;
                    f.address = static_cast<uint32_t>(std::strtoul(address.c_str(), nullptr, 16));
                    f.gene = who != "em";
                    out.push_back(f);
                    continue;
                }
                if (k == "inner" && !out.empty())
                {
                    out.back().inner = true;
                    continue;
                }
                if (k == "hold" && !out.empty())
                {
                    out.back().hold = true;
                    continue;
                }
                if (k == "kind" && !out.empty())
                {
                    out.back().kind = true;
                    continue;
                }
                if (k == "ra" && !out.empty())
                {
                    out.back().ra = parseValues(s);
                    continue;
                }
                if (out.empty() || !(s >> t))
                {
                    std::fprintf(g_report, "fuzz: line %d not read: %s\n", at, line.c_str());
                    continue;
                }
                Spec &f = out.back();
                const uint32_t n = static_cast<uint32_t>(std::strtoul(t.c_str(), nullptr, 16));
                if (k == "f" || k == "F" || k == "g" || k == "G")
                {
                    Field x;
                    const size_t colon = t.find(':'), plus = t.find('+');
                    x.bytes = colon == std::string::npos ? 4u : static_cast<uint32_t>(std::atoi(t.c_str() + colon + 1));
                    x.address = n;
                    if (k == "f" || k == "F")
                        x.address = kSelf + n;
                    else if (plus != std::string::npos)
                        x.address = (t[0] == 'a' ? kObjA : t[0] == 'b' ? kObjB : kBuffer) + static_cast<uint32_t>(std::strtoul(t.c_str() + plus + 1, nullptr, 16));
                    x.stubs = k == "f" || k == "g";
                    x.values = parseValues(s);
                    f.fields.push_back(x);
                }
                else if (k == "a")
                    f.args.push_back({static_cast<int>(n), parseValues(s)});
                else if (k == "r")
                    f.callees[n].v0 = parseValues(s);
                else if (k == "q")
                    f.callees[n].f0 = parseValues(s);
                else if (k == "x")
                    f.callees[n].real = true;
                else if (k == "w" || k == "i")
                {
                    int arg = 0;
                    std::string bytes;
                    s >> arg >> bytes;
                    (k == "w" ? f.callees[n].writes : f.callees[n].reads).push_back({arg, static_cast<uint32_t>(std::strtoul(bytes.c_str(), nullptr, 0))});
                }
                else
                    std::fprintf(g_report, "fuzz: line %d not read: %s\n", at, line.c_str());
            }
            return out;
        }

        // ---- the RAM: write-protected, each page opened (and kept) at its first write, put back after the run ----
        uint8_t *g_ram = nullptr;
        uint32_t g_first = 0; // the first host page's RAM offset (the RAM isn't page-aligned: the bytes before it are copied every time)
        uint32_t pageAt(uint32_t page) { return g_first + page * kPage; }
        void protect(uint32_t at, uint32_t bytes, int how)
        {
            if (mprotect(g_ram + at, bytes, how) != 0)
            {
                std::fprintf(g_report, "fuzz: mprotect failed\n");
                std::fflush(g_report);
                std::_Exit(4);
            }
        }
        std::vector<uint8_t> g_pristine;
        uint8_t g_open[kRam / kPage];
        uint32_t g_openList[kRam / kPage];
        std::atomic<uint32_t> g_openCount{0};
        struct sigaction g_oldSegv;
        void onFault(int sig, siginfo_t *info, void *context)
        {
            const uintptr_t at = reinterpret_cast<uintptr_t>(info->si_addr), base = reinterpret_cast<uintptr_t>(g_ram);
            if (at >= base + g_first && at < base + kRam)
            {
                const uint32_t page = static_cast<uint32_t>((at - base - g_first) / kPage);
                protect(pageAt(page), kPage, PROT_READ | PROT_WRITE);
                if (!g_open[page])
                {
                    g_open[page] = 1;
                    g_openList[g_openCount.fetch_add(1)] = page;
                }
                return;
            }
            if (g_oldSegv.sa_flags & SA_SIGINFO)
                g_oldSegv.sa_sigaction(sig, info, context);
            else
            {
                signal(SIGSEGV, SIG_DFL);
                raise(SIGSEGV);
            }
        }
        // The pages written since the last call, as they are now; the RAM as before them.
        using Pages = std::map<uint32_t, std::vector<uint8_t>>;
        constexpr uint32_t kLow = 0xFFFFFFFFu; // the key of the bytes before the first page (writes through a null pointer)
        void takePages(Pages *out)
        {
            if (g_first != 0u && std::memcmp(g_ram, g_pristine.data(), g_first) != 0)
            {
                if (out)
                    (*out)[kLow].assign(g_ram, g_ram + g_first);
                std::memcpy(g_ram, g_pristine.data(), g_first);
            }
            const uint32_t n = g_openCount.exchange(0);
            for (uint32_t i = 0; i < n; ++i)
            {
                const uint32_t page = g_openList[i];
                uint8_t *p = g_ram + pageAt(page);
                if (out)
                    (*out)[page].assign(p, p + kPage);
                std::memcpy(p, &g_pristine[pageAt(page)], kPage);
                protect(pageAt(page), kPage, PROT_READ);
                g_open[page] = 0;
            }
        }

        // ---- the callees ----
        struct Log
        {
            uint32_t target = 0, ra = 0;
            uint64_t a[8] = {};
            uint32_t f[8] = {};
            uint32_t sp = 0;
            bool nested = false;
            int ints = 8, floats = 0;
            std::vector<uint8_t> memory[8];
        };
        const Spec *g_spec = nullptr;
        std::vector<Log> g_log;
        std::vector<PS2Runtime::RecompiledFunction> g_table;
        uint64_t g_callSeed = 0;
        int g_nested = 0;
        uint32_t g_entrySp = 0;

        void write(uint32_t address, uint32_t value, uint32_t bytes) { std::memcpy(g_ram + (address & (kRam - 1u)), &value, bytes); }
        void scramble(R5900Context *ctx) // everything a callee may leave changed
        {
            for (int r = 1; r < 32; ++r)
                if (r < 16 || (r >= 24 && r < 28))
                    for (int i = 0; i < 4; ++i)
                    {
                        const uint32_t v = rnd();
                        std::memcpy(reinterpret_cast<uint8_t *>(&ctx->r[r]) + 4 * i, &v, 4);
                    }
            for (int r = 0; r < 20; ++r)
                ctx->f[r] = rndFloat(-100.0f, 100.0f);
            for (int r = 1; r < 32; ++r)
            {
                const float v[4] = {rndFloat(-10, 10), rndFloat(-10, 10), rndFloat(-10, 10), rndFloat(-10, 10)};
                std::memcpy(&ctx->vu0_vf[r], v, 16);
            }
        }
        void stub(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t target = ctx->pc, raReg = ee::u32(ctx, ee::ra);
            if (g_log.size() > 4000u)
            {
                std::fprintf(g_report, "fuzz: %s doesn't end (%zu calls)\n", g_spec->name.c_str(), g_log.size());
                std::fflush(g_report);
                std::_Exit(3);
            }
            const auto it = g_spec->callees.find(target);
            static const Callee none;
            const Callee &c = it == g_spec->callees.end() ? none : it->second;
            Log l;
            l.target = target;
            l.ra = kamite::game::guest::siteOf(raReg);
            l.nested = g_nested != 0;
            l.ints = kamite::native::g_callInts;
            l.floats = kamite::native::g_callFloats;
            l.sp = ee::u32(ctx, ee::sp);
            for (int i = 0; i < 8; ++i)
            {
                l.a[i] = ee::u64(ctx, 4 + i);
                std::memcpy(&l.f[i], &ctx->f[12 + i], 4);
                const uint32_t p = static_cast<uint32_t>(l.a[i]);
                uint32_t bytes = p >= l.sp && p < g_entrySp && (p & 3u) == 0u ? 12u : 0u;
                for (const auto &[arg, n] : c.reads)
                    if (arg == i)
                        bytes = n;
                if (bytes && (p & 0x1FFFFFFFu) + bytes <= kRam)
                    l.memory[i].assign(rdram + (p & (kRam - 1u)), rdram + (p & (kRam - 1u)) + bytes);
            }
            g_log.push_back(l);
            if (c.real)
            {
                ++g_nested;
                g_table[(target - g_ps2RecompiledFunctionTableBase) >> 2](rdram, ctx, runtime);
                --g_nested;
                return;
            }
            const uint64_t outer = g_state;
            g_state = g_callSeed + g_log.size() * 0x1234567ull;
            for (const auto &[arg, n] : c.writes)
                for (uint32_t i = 0; i + 4u <= n; i += 4u)
                {
                    const float v = rndFloat(-20.0f, 20.0f);
                    uint32_t bits;
                    std::memcpy(&bits, &v, 4);
                    write(static_cast<uint32_t>(l.a[arg]) + i, bits, 4);
                }
            if (rnd() % 3u == 0u && !g_spec->fields.empty())
            {
                const Field &f = g_spec->fields[rnd() % g_spec->fields.size()];
                const uint32_t v = draw(f.values);
                if (f.stubs)
                    write(f.address, v, f.bytes);
            }
            scramble(ctx);
            static const std::vector<Value> usual = [] { std::istringstream s("0 0 1 1 2..9 FFFFFFFF"); return parseValues(s); }();
            ee::setS32(ctx, ee::v0, draw(c.v0.empty() ? usual : c.v0));
            const uint32_t f0 = c.f0.empty() ? 0u : draw(c.f0);
            if (c.f0.empty())
                ctx->f[0] = rndFloat(-8.0f, 8.0f);
            else
                std::memcpy(&ctx->f[0], &f0, 4);
            g_state = outer;
            ee::setS32(ctx, ee::ra, raReg);
            ctx->pc = raReg;
            ctx->in_delay_slot = false;
        }

        struct Outcome
        {
            R5900Context ctx;
            std::vector<Log> log;
            Pages pages;
            uint64_t cycles = 0;
            hold::State holdState;
            cd::State cdState;
            kamite::game::rate::toggle::State toggleState;
            bool ran = true;
        };
        struct Case
        {
            uint64_t seed = 0;
            int regime = 0; // 30: 0; 60: 1 a first half, 2 a second half, 3 both, 4 a second half and the next frame's first
        };

        void clone(uint32_t from, uint32_t to)
        {
            std::memcpy(g_ram + to, g_ram + (from & (kRam - 1u)), kClone);
            for (uint32_t o = 0; o < kClone; o += 4u)
            {
                uint32_t v;
                std::memcpy(&v, g_ram + to + o, 4);
                if (v >= from && v < from + kClone)
                    write(to + o, v - from + to, 4);
            }
        }
        uint32_t counterAt() { return game::GameWork::address(game::GameWork::kFrameCount) & (kRam - 1u); }

        // `hold` specs: the enemy's step records as the update before (`now` - 1) left them (shadow_test's setupEmDispatch's
        // kinds: none, its handler changed the state, a change made outside it, no change, stale), a fall-through store on
        // that tick (phase or step, the state as it left it or not), the tick's moves (no requests: their callees aren't the
        // spec's), so the dispatch is held, not held, from the tick or from the defaults. hold::frameStart, run before each
        // half, keeps them (it only closes open handlers).
        void seedHold(uint32_t now)
        {
            hold::State &st = hold::state();
            uint32_t current = 0, motion = 0;
            std::memcpy(&current, g_ram + kSelf + hold::kState, 4);
            std::memcpy(&motion, g_ram + kSelf + hold::kMotion, 4);
            const uint32_t other = current ^ (1u << (8u * (rnd() % 4u)));
            switch (rnd() % 8u)
            {
            case 0: break;                                                                              // a first dispatch
            case 1: case 2: case 6: case 7: st.step[kSelf] = hold::EnemyStep{other, now - 1u, motion, current}; break; // its handler changed it
            case 3: st.step[kSelf] = hold::EnemyStep{other, now - 1u, motion, other}; break;             // changed outside it
            case 4: st.step[kSelf] = hold::EnemyStep{current, now - 1u, motion, current}; break;         // no change
            default: st.step[kSelf] = hold::EnemyStep{other, now - 3u, motion, current}; break;          // stale
            }
            if (rnd() % 3u == 0u)
            {
                const bool phase = rnd() % 2u != 0u;
                const uint8_t stored = static_cast<uint8_t>(current >> (phase ? 8u : 16u));
                st.fallThrough[kSelf] = hold::StepFallThrough{now - 1u, stored, phase, rnd() % 4u ? current : other};
            }
            if (rnd() % 3u != 0u)
            {
                hold::HandlerMoves m{rnd() % 6u == 0u ? now : now - 1u};
                m.move = static_cast<uint8_t>(rnd() % 4u), m.rot = static_cast<uint8_t>(rnd() % 4u), m.null = static_cast<uint8_t>(rnd() % 4u);
                m.rotF12 = static_cast<float>(rnd() % 200u) / 64.0f, m.nullF12 = static_cast<float>(rnd() % 200u) / 32.0f;
                m.stepped = rnd() % 4u != 0u;
                m.motion = rnd() % 3u ? motion : motion + 1u;
                m.step = static_cast<float>(rnd() % 100u) / 50.0f, m.rate = static_cast<float>(rnd() % 100u) / 40.0f;
                m.ended = rnd() % 4u == 0u;
                m.ownSpeed = rnd() % 4u == 0u, m.ownY = rnd() % 2u != 0u;
                for (float &v : m.speed)
                    v = rndFloat(-1.0f, 1.0f);
                if (rnd() % 4u != 0u)
                    std::memcpy(&m.heading, g_ram + kSelf + hold::kHeading, 4);
                m.turn = rnd() % 3u ? 0.0f : static_cast<float>(rnd() % 200u) / 400.0f - 0.25f;
                st.moves[kSelf] = m;
            }
        }

        // One call (one update, or the two of a 30 FPS frame): the original, or a native.
        Outcome play(const Spec &spec, const Case &c, const NativeFunction *native, PS2Runtime &runtime)
        {
            Outcome o;
            g_spec = &spec;
            g_log.clear();
            g_nested = 0;
            g_state = c.seed;
            hold::state() = hold::State{};
            cd::state() = cd::State{};
            kamite::game::rate::toggle::state() = {};
            mash_assist::forgetPresses();
            if (g_options)
                kamite::enemy_view::setForTests(true, rnd() % 4u != 0u, rndFloat(-3.2f, 3.2f));
            for (const Field &f : spec.fields)
                if (const uint32_t v = draw(f.values); rnd() % 8u != 0u || f.values.empty() || f.values[0].kind == Value::Pointer)
                    write(f.address, v, f.bytes);
            const uint32_t even = kamite::game::rate::counterBase() + 2u * (500u + rnd() % 1000u);
            const int first = c.regime == 2 || c.regime == 4 ? 1 : 0, last = c.regime == 4 ? 2 : c.regime >= 2 ? 1 : 0;
            std::vector<uint32_t> args;
            for (const auto &a : spec.args)
                args.push_back(draw(a.second));
            const uint32_t ra = spec.ra.empty() ? kReturn : draw(spec.ra);
            g_callSeed = c.seed * 31u + 7u;
            static R5900Context base{};
            if (spec.hold)
                seedHold(even + static_cast<uint32_t>(first));
            for (int half = first; half <= last; ++half)
            {
                // The update's start as the game has it (frame_patches frameStart, before the counter goes up): the step hold
                // notes the objects' states as the update begins (F1).
                write(counterAt(), even + static_cast<uint32_t>(half) - 1u, 4);
                hold::frameStart(g_ram);
                write(counterAt(), even + static_cast<uint32_t>(half), 4);
                if (spec.kind)
                {
                    hold::State &st = hold::state();
                    st.handlerDepth = 1, st.handlerStack[0] = st.dispatchStack[0] = kSelf, st.kindStack[0] = true;
                }
                R5900Context ctx = base;
                g_state = c.seed + 99u + static_cast<uint64_t>(half);
                scramble(&ctx);
                for (int r = 16; r < 32; ++r)
                    if (r < 24 || r > 27)
                        ee::setS32(&ctx, r, rnd());
                for (int r = 20; r < 32; ++r)
                    ctx.f[r] = rndFloat(-50.0f, 50.0f);
                const float one[4] = {0, 0, 0, 1};
                std::memcpy(&ctx.vu0_vf[0], one, 16);
                std::memset(static_cast<void *>(&ctx.r[0]), 0, 16);
                ee::setS32(&ctx, ee::a0, kSelf);
                for (size_t i = 0; i < args.size(); ++i)
                    ee::setS32(&ctx, ee::a0 + spec.args[i].first, args[i]);
                g_entrySp = kStackTop;
                ee::setS32(&ctx, ee::sp, kStackTop);
                ee::setS32(&ctx, ee::ra, ra);
                ctx.pc = spec.address;
                // The loop: a checkpoint only adds up (no interrupt, no thread switch).
                const uint64_t before = g_ps2xEeDeferred;
                g_ps2xEeDeferBudget.store(~0ull >> 1);
                if (native)
                {
                    kamite::native::RealEnv env{g_ram, &runtime};
                    o.ran = kamite::native::runNative(*native, native->runReal, env, &ctx) && o.ran;
                }
                else if (const auto wrapped = spec.inner ? FunctionHooks::instance().original(spec.address) : nullptr)
                    wrapped(g_ram, &ctx, &runtime);
                else
                    g_table[(spec.address - g_ps2RecompiledFunctionTableBase) >> 2](g_ram, &ctx, &runtime);
                o.cycles += g_ps2xEeDeferred - before;
                g_ps2xEeDeferred = before;
                o.ctx = ctx;
            }
            o.log = g_log;
            o.holdState = hold::state();
            o.cdState = cd::state();
            o.toggleState = kamite::game::rate::toggle::state();
            takePages(&o.pages);
            return o;
        }

        // "" or what differs (`b` is the native's: its argument counts).
        std::string compare(const Spec &spec, const NativeFunction &fn, const Outcome &a, const Outcome &b)
        {
            char t[400];
            if (!b.ran)
                return "the native declined";
            for (size_t i = 0; i < std::min(a.log.size(), b.log.size()); ++i)
            {
                const Log &x = a.log[i], &y = b.log[i];
                if (x.target != y.target || x.ra != y.ra || x.sp != y.sp)
                {
                    std::snprintf(t, sizeof(t), "call %zu: %06X (ra %06X, sp %X) / native %06X (ra %06X, sp %X)", i, x.target, x.ra, x.sp, y.target, y.ra, y.sp);
                    return t;
                }
                if (x.nested)
                    continue;
                for (int r = 0; r < 8; ++r)
                {
                    if (r < y.ints && x.a[r] != y.a[r])
                    {
                        std::snprintf(t, sizeof(t), "call %zu: %06X (ra %06X) argument %d: %llX / native %llX", i, x.target, x.ra, r,
                                      static_cast<unsigned long long>(x.a[r]), static_cast<unsigned long long>(y.a[r]));
                        return t;
                    }
                    if (r < y.floats && x.f[r] != y.f[r])
                    {
                        std::snprintf(t, sizeof(t), "call %zu: %06X (ra %06X) f%d: %08X / native %08X", i, x.target, x.ra, 12 + r, x.f[r], y.f[r]);
                        return t;
                    }
                    if (r < y.ints && x.memory[r] != y.memory[r])
                    {
                        std::snprintf(t, sizeof(t), "call %zu: %06X (ra %06X) argument %d's memory differs", i, x.target, x.ra, r);
                        return t;
                    }
                }
            }
            if (a.log.size() != b.log.size())
            {
                const Log &l = a.log.size() > b.log.size() ? a.log[b.log.size()] : b.log[a.log.size()];
                std::snprintf(t, sizeof(t), "%zu calls / native %zu; the first of the rest: %06X (ra %06X)", a.log.size(), b.log.size(), l.target, l.ra);
                return t;
            }
            std::set<uint32_t> pages;
            for (const auto &p : a.pages)
                pages.insert(p.first);
            for (const auto &p : b.pages)
                pages.insert(p.first);
            R5900Context before{};
            ee::setS32(&before, ee::sp, kStackTop);
            if (pages.erase(kLow) != 0u)
            {
                const auto x = a.pages.find(kLow), y = b.pages.find(kLow);
                if (x == a.pages.end() || y == b.pages.end() || x->second != y->second)
                    return "RAM below the first page (a write through a null pointer) differs";
            }
            for (const uint32_t page : pages)
            {
                const auto x = a.pages.find(page), y = b.pages.find(page);
                const uint8_t *p = x == a.pages.end() ? &g_pristine[pageAt(page)] : x->second.data();
                const uint8_t *q = y == b.pages.end() ? &g_pristine[pageAt(page)] : y->second.data();
                if (std::memcmp(p, q, kPage) == 0)
                    continue;
                for (uint32_t i = 0; i < kPage; ++i)
                {
                    const uint32_t at = pageAt(page) + i;
                    if (p[i] == q[i] || kamite::native::deadStackByte(fn, before, at))
                        continue;
                    uint32_t v, w;
                    const uint32_t word = std::min((i - (at & 3u)) < kPage ? i - (at & 3u) : 0u, kPage - 4u);
                    std::memcpy(&v, p + word, 4);
                    std::memcpy(&w, q + word, 4);
                    std::snprintf(t, sizeof(t), "RAM %s+%X: %08X / native %08X", at - kSelf < kClone ? "self" : at - kObjA < kClone ? "a" : at - kObjB < kClone ? "b" : "",
                                  at - kSelf < kClone ? (at & ~3u) - kSelf : at - kObjA < kClone ? (at & ~3u) - kObjA : at - kObjB < kClone ? (at & ~3u) - kObjB : at & ~3u, v, w);
                    return t;
                }
            }
            const uint8_t *p = reinterpret_cast<const uint8_t *>(&a.ctx), *q = reinterpret_cast<const uint8_t *>(&b.ctx);
            for (size_t i = 0; i < sizeof(R5900Context); ++i)
                if (p[i] != q[i] && kamite::native::lastingContextByte(fn, i))
                {
                    std::snprintf(t, sizeof(t), "the context's byte %zu differs (register %zu if < 512: /16)", i, i / 16);
                    return t;
                }
            if (!(a.holdState == b.holdState))
                return "the step hold's records differ";
            if (!(a.toggleState == b.toggleState))
                return "the toggles' notes differ";
            if (!(a.cdState == b.cdState))
                return "the countdowns' notes differ";
            if (a.cycles != b.cycles)
            {
                std::snprintf(t, sizeof(t), "cycles %llu / native %llu", static_cast<unsigned long long>(a.cycles), static_cast<unsigned long long>(b.cycles));
                return t;
            }
            return "";
        }

        const char *env(const char *name)
        {
            const char *v = std::getenv(name);
            return v && *v ? v : nullptr;
        }
    }

    bool on()
    {
        static const bool yes = env("KAMITE_FUZZ") != nullptr;
        return yes;
    }

    void run(uint8_t *rdram, PS2Runtime &runtime)
    {
        g_ram = rdram;
        g_first = static_cast<uint32_t>((kPage - reinterpret_cast<uintptr_t>(rdram) % kPage) % kPage);
        if (env("KAMITE_FUZZ_OUT"))
            g_report = std::fopen(env("KAMITE_FUZZ_OUT"), "w");
        std::memcpy(&g_geneObj, rdram + (game::GameWork::address(game::GameWork::kPlayerObj) & (kRam - 1u)), 4);
        const std::vector<Spec> specs = parse(env("KAMITE_FUZZ"));
        const int calls = env("KAMITE_FUZZ_CALLS") ? std::atoi(env("KAMITE_FUZZ_CALLS")) : 4000;
        const uint64_t seed = env("KAMITE_FUZZ_SEED") ? std::strtoull(env("KAMITE_FUZZ_SEED"), nullptr, 0) : 1u;
        const int show = env("KAMITE_FUZZ_SHOW") ? std::atoi(env("KAMITE_FUZZ_SHOW")) : 3;
        const char *only = env("KAMITE_FUZZ_ONLY");
        const bool fast = kamite::fps60();
        // The game options with hooks of their own in converted functions, all on or all off.
        const bool options = env("KAMITE_FUZZ_OPTIONS") != nullptr;
        g_options = options;
        if (!options)
            kamite::enemy_view::setForTests(false, false, 0.0f);
        mash_assist::setEnabled(options);
        ps2xSetPatchFlag("ball_buster_women", options);

        // An enemy to clone (the manager's list), else Gene.
        uint32_t em = g_geneObj, slot = 0;
        std::memcpy(&slot, rdram + 0x5864F0u, 4);
        for (int guard = 0; guard < 64 && slot >= 0x100000u && slot < 0x1FFFFF0u; ++guard)
        {
            uint32_t e, kind = 0;
            std::memcpy(&e, rdram + slot + 8u, 4);
            std::memcpy(&slot, rdram + slot + 4u, 4);
            if (e >= 0x100000u && e < 0x1FFC000u)
                std::memcpy(&kind, rdram + e + 0x2FCu, 4);
            if (kind >> 16 >= 0x200u && kind >> 16 < 0x280u)
            {
                em = e;
                break;
            }
        }
        // What a stubbed callee can't be told apart from: the table's functions are put away, the natives' trampolines stay.
        kamite::native::RealEnv first{rdram, &runtime};
        R5900Context dummy{};
        kamite::game::guest::run([](kamite::native::RealEnv &, R5900Context *) { return false; }, first, &dummy); // registers the trampolines
        const uint32_t slots = g_ps2RecompiledFunctionTableSlotCount;
        g_table.assign(g_ps2RecompiledFunctionTable, g_ps2RecompiledFunctionTable + slots);
        for (uint32_t i = 0; i < slots; ++i)
        {
            const uint32_t address = g_ps2RecompiledFunctionTableBase + 4u * i;
            if (g_ps2RecompiledFunctionTable[i] && (address < game::guest::kTrampolineBase || address >= game::guest::kTrampolineBase + 4u * game::guest::kTrampolines))
                g_ps2RecompiledFunctionTable[i] = &stub;
        }

        struct Set
        {
            std::string name;
            std::vector<NativeFunction> natives;
        };
        std::vector<Set> sets;
        const bool plants = env("KAMITE_FUZZ_PLANTS") != nullptr;
        std::ifstream in(env("KAMITE_FUZZ_SO") ? env("KAMITE_FUZZ_SO") : "");
        for (std::string path; std::getline(in, path);)
        {
            void *so = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
            void (*reg)(std::vector<NativeFunction> *) = so ? reinterpret_cast<void (*)(std::vector<NativeFunction> *)>(dlsym(so, "km_plugin")) : nullptr;
            if (!reg)
            {
                std::fprintf(g_report, "%s: not loaded (%s)\n", path.c_str(), dlerror());
                continue;
            }
            Set s{path, {}};
            reg(&s.natives);
            sets.push_back(s);
        }

        int failed = 0;
        struct sigaction action{};
        action.sa_sigaction = &onFault;
        action.sa_flags = SA_SIGINFO | SA_NODEFER;
        for (const Spec &spec : specs)
        {
            if (only && spec.name != only)
                continue;
            for (const uint32_t to : {kSelf, kObjA, kObjB})
                clone(to == kSelf ? (spec.gene ? g_geneObj : em) : to == kObjA ? (spec.gene ? em : g_geneObj) : em, to);
            std::memset(rdram + kBuffer, 0, 0x10000u);
            g_pristine.assign(rdram, rdram + kRam);
            sigaction(SIGSEGV, &action, &g_oldSegv);
            protect(g_first, kRam - kPage, PROT_READ);
            for (const Set &set : sets)
            {
                const NativeFunction *fn = nullptr;
                for (const NativeFunction &n : set.natives)
                    if (n.address == spec.address)
                        fn = &n;
                if (!fn)
                {
                    if (!plants)
                        std::fprintf(g_report, "%-28s no native\n", spec.name.c_str()), ++failed;
                    continue;
                }
                int bad = 0;
                std::map<uint32_t, int> sites; // the original's calls seen (coverage)
                for (int i = 0; i < calls && bad < show; ++i)
                {
                    const Case c{(seed << 32) + static_cast<uint64_t>(i) * 0x10001ull, fast ? 1 + i % 4 : 0};
                    const Outcome a = play(spec, c, nullptr, runtime);
                    if (i < 64) // the original against itself: anything here is the fuzzer's own mistake
                        if (const std::string own = compare(spec, *fn, a, play(spec, c, nullptr, runtime)); !own.empty())
                            std::fprintf(g_report, "fuzz: %s call %d: the original isn't repeatable: %s\n", spec.name.c_str(), i, own.c_str());
                    const Outcome b = play(spec, c, fn, runtime);
                    for (const Log &l : a.log)
                        ++sites[l.ra];
                    const std::string what = compare(spec, *fn, a, b);
                    if (what.empty())
                        continue;
                    ++bad;
                    if (plants)
                    {
                        std::fprintf(g_report, "CAUGHT %s %s at call %d: %s\n", set.name.c_str(), spec.name.c_str(), i, what.c_str());
                        break;
                    }
                    uint32_t state = 0;
                    const uint32_t stateAt = kSelf + 0x2F4u - g_first;
                    if (const auto p = a.pages.find(stateAt / kPage); p != a.pages.end() && stateAt % kPage <= kPage - 4u)
                        std::memcpy(&state, p->second.data() + stateAt % kPage, 4);
                    std::fprintf(g_report, "%s call %d (%s, left +0x2F4 %08X): %s\n", spec.name.c_str(), i,
                                c.regime == 0 ? "30" : c.regime == 1 ? "60 first" : c.regime == 2 ? "60 second" : c.regime == 3 ? "60 both" : "60 second, first", state, what.c_str());
                }
                if (plants && !bad)
                    std::fprintf(g_report, "MISSED %s %s\n", set.name.c_str(), spec.name.c_str());
                if (!plants)
                {
                    // every jal / jalr of the original, and the ones no call reached
                    std::string missing;
                    uint32_t size = fn->size, all = 0, seen = 0;
                    for (uint32_t pc = spec.address; pc < spec.address + size; pc += 4u)
                    {
                        uint32_t w;
                        std::memcpy(&w, rdram + pc, 4);
                        if ((w >> 26) != 3u && !((w >> 26) == 0u && (w & 0x3Fu) == 9u))
                            continue;
                        ++all;
                        if (sites.count(pc + 8u))
                            ++seen;
                        else
                        {
                            char t[16];
                            std::snprintf(t, sizeof(t), " %06X", pc);
                            missing += t;
                        }
                    }
                    std::fprintf(g_report, "%-28s %s: %s, %d calls; %u of %u call sites reached%s%s\n", spec.name.c_str(), fast ? "60" : "30", bad ? "FAILED" : "ok", calls, seen, all,
                                missing.empty() ? "" : ", not", missing.c_str());
                    failed += bad ? 1 : 0;
                }
                std::fflush(g_report);
            }
            protect(g_first, kRam - kPage, PROT_READ | PROT_WRITE);
            sigaction(SIGSEGV, &g_oldSegv, nullptr);
        }
        std::fprintf(g_report, "fuzz: %s\n", failed ? "FAILED" : "done");
        std::fflush(g_report);
        std::_Exit(failed ? 1 : 0); // the function table is the stubs': nothing more can run
    }
}
#endif
