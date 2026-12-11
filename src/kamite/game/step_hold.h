#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#include <unordered_map>

struct R5900Context;
class PS2Runtime;

// The step hold, part of the frame-rate module (Native 60 FPS batch B, claude/native-60-map.md "Grilled: batch B"):
// moved unchanged from frame_patches.cpp (enemyStepHold .. handlerEnd, Oct 31 - Nov 29), split into a pure decision
// and its commits so a shadowed native can decide without touching the module.
//
// An object's state change (mode / phase / step, the +0x2F4 word) takes effect the next game update: at 30 FPS that is
// the next 30 FPS frame, at k = 2 the next update, so every change its handler made on a 30 FPS frame's first update
// ran the new step an update early (66sec case, Oct 31: +1 vblank per change, up to 6 ahead between hits). On an
// update after the frame's first (`held`: not the tick), after such a change, the dispatcher holds the handler for
// that update as the 30 FPS game would: its jalr goes to NoOp_100318, and what the handler did every frame is done
// again from the tick's record (frame_patches.cpp's comments, kept with each piece below). At k > 2 the hold lasts to the frame's last update. Four dispatchers read it:
// Gene's func_0010B6B0 and mode 0's func_0020F3C0 through hooks (not matched in the decomp yet); the hit reactions'
// mode 1 func_0024C0F0 and mode 2 func_0025E600 as natives (game/enemies/cEm00_dispatch.cpp). The hold runs at k > 1
// only (the fps60 hooks; proven for k = 2).
namespace kamite::game::rate::hold
{
    // The object's state as its last dispatch saw it (`after`: as the handler left it, handlerEnd; the entry's until then).
    struct EnemyStep
    {
        uint32_t state = 0, counter = 0, motion = 0, after = 0;
        bool held = false; // k > 2: this update was held, so the rest of its 30 FPS frame is too
        bool operator==(const EnemyStep &) const = default;
    };
    // A step store that runs straight on into the new step's code (Nov 29; tools/fps60/fallthrough_census.py, the
    // generated block in kamite.toml): setup step 2k stores 2k + 1 and runs on, so at 30 that frame is already the new
    // step's first. A change the tick's handler ended on with such a store is not held: the update after runs the new
    // step's second half (LEVELDIE_DEMON_ORB's blink, phase 18 step 3, lasted 6 vblanks for 4 before; Elvis's DIE dash
    // lost 0.96 m).
    struct StepFallThrough
    {
        uint32_t counter = 0;
        uint8_t step = 0;
        bool phase = false; // objects (F1): a phase store (+0x2F5) that runs on into the new phase; `step` is the phase
        uint32_t state = 0; // the state word as the store left it, inside an enemy kind's dispatch (their rule: nothing changed
                            // after it); 0 elsewhere (the other rules don't read it, and the F1 natives store in their own order)
        bool operator==(const StepFallThrough &) const = default;
    };
    // An object's state as its last dispatch saw it (F1, Dec 10: claude/f1-map.md): the state at the dispatch, the state
    // the handler left (`after`), the state when the next update began (`begun`, frameStart; `seen`: read).
    struct ObjectStep
    {
        uint32_t state = 0, counter = 0, after = 0, begun = 0;
        bool seen = false;
        bool held = false; // k > 2: held, so the rest of its 30 FPS frame is too
        bool operator==(const ObjectStep &) const = default;
    };
    // A button-action request a handler made (func_1F7858 / func_1F7900 / cCollisionSolidManage_SetActive) and its
    // a0..a3, t0..t2.
    struct ActionRequest
    {
        uint32_t fn = 0;
        uint32_t args[7] = {};
        bool operator==(const ActionRequest &) const = default;
    };
    // What the tick's handler did that a held update repeats (Nov 2, 66sec: Gene 0.05 m off the 30 FPS run from his
    // first attack on): its motion calls (moveMotion 0x157C18, cObjBase_addNullSpeed_Rotation 0x14F9F0,
    // cObjBase_addNullSpeed 0x14F928, with their f12; up to 3 each), its action requests (up to 6: the pickup prompt
    // flickered as Gene walked up to an object, 60 only; the body switches, Nov 3), and the motion / step / rate it left
    // (Nov 4, the phase 59 mash: a held update repeated moveMotion at 1.0 and the second-half snap cut the frame).
    struct HandlerMoves
    {
        uint32_t counter = 0;
        uint8_t move = 0, rot = 0, null = 0, requests = 0;
        float rotF12 = 1.0f, nullF12 = 1.0f;
        ActionRequest request[6];
        bool stepped = false; // handlerEnd saw the tick's handler return: motion / step / rate below
        uint32_t motion = 0;  // +0x428 as the handler left it
        float step = 1.0f;    // +0x444 (SetMotionStep)
        float rate = 1.0f;    // +0x5A8
        // The handler's own speed (Dec 7, the rate lab: a knocked-back enemy's slide, 0.26 m an update, stood still for the
        // held update at each step change): moveMotion leaves the motion's root delta in the null speed +0x330; a handler
        // that writes its own there before addNullSpeed (slides, charges, brakes) moves by that again on a held update.
        float root[3] = {}, speed[3] = {}; // what moveMotion left; what addNullSpeed added
        bool ownSpeed = false, ownY = false; // ownY: its height too (not when the handler set the height itself after it)
        float heightAfter = 0.0f;            // the height addNullSpeed left
        uint8_t byNull = 0;                  // cObjBase_MoveByNullSpeed 0x14FA60 (mode 0 phase 50)
        float byNullF12 = 1.0f;
        bool ended = false;   // the motion (one that does not loop) ended in the tick's moveMotion
        uint32_t late = 0;    // a test the handler asked for that belongs at the 30 FPS frame's end (askLater)
        float lateFrom[3] = {}; // the position an update before (+0x490) then: the 30 FPS frame's start
        // Enemies: the rest of the 30 FPS frame's turn (Dec 7, the rate lab: every step change made while turning lost half a
        // frame's turn, 2.8 - 15 degrees). Turn_dest's steps (cGameObj_SetTgtTurn's and the handlers' own) are 1 / k of the 30
        // FPS ones: `turn` is how far that game's heading is ahead after the tick. Open: a Turn_dest answer not yet seen in
        // the heading (+0x104; some callers only ask for the angle).
        float turn = 0.0f, heading = 0.0f; // heading: as the last turn (and the motion's rotation since) left it
        bool turnOpen = false;
        float turnFrom = 0.0f, turnStep = 0.0f, turnTo = 0.0f; // the heading asked with, the answer, `turn` with it
        float follow = 0.0f; // Gene: the camera's keep +0x15F0 his handler left (his update sets 0.88 again before the dispatch)
        bool operator==(const HandlerMoves &o) const
        {
            bool same = ownSpeed == o.ownSpeed && ownY == o.ownY && byNull == o.byNull && ended == o.ended && late == o.late && std::memcmp(root, o.root, sizeof(root)) == 0 && turn == o.turn && turnOpen == o.turnOpen &&
                        std::memcmp(speed, o.speed, sizeof(speed)) == 0 && counter == o.counter && move == o.move && rot == o.rot && null == o.null &&
                        requests == o.requests && stepped == o.stepped && motion == o.motion;
            for (int i = 0; i < 6; ++i)
                same = same && request[i] == o.request[i];
            return same && std::bit_cast<uint32_t>(rotF12) == std::bit_cast<uint32_t>(o.rotF12) &&
                   std::bit_cast<uint32_t>(nullF12) == std::bit_cast<uint32_t>(o.nullF12) &&
                   std::bit_cast<uint32_t>(step) == std::bit_cast<uint32_t>(o.step) &&
                   std::bit_cast<uint32_t>(rate) == std::bit_cast<uint32_t>(o.rate);
        }
    };
    // The enemies' per-frame flag bits the tick's handler set (Nov 3, T1's "Female enemy grab (bitchslap attack)": their
    // update clears these bits of +0x16D0 / +0x16D4 every frame before the handler; a held update left "no floor snap"
    // clear and the slap grab's hand closed above Gene's head).
    struct EnemyFlags
    {
        uint32_t counter = 0, before[2] = {}, added[2] = {};
        bool operator==(const EnemyFlags &) const = default;
    };

    constexpr uint32_t kNoOp = 0x100318u;        // NoOp_100318: `jr ra; nop`, the held handler
    constexpr uint32_t kMoveMotion = 0x157C18u;  // moveMotion(obj)
    constexpr uint32_t kNullRotation = 0x14F9F0u; // cObjBase_addNullSpeed_Rotation(obj, f12)
    constexpr uint32_t kNullSpeed = 0x14F928u;   // cObjBase_addNullSpeed(obj, f12)
    constexpr uint32_t kMoveByNull = 0x14FA60u;  // cObjBase_MoveByNullSpeed(obj, f12)
    constexpr uint32_t kSetSpeedRate = 0x292F38u; // cEmManage_SetSpeedRate(manager, f12)
    constexpr uint32_t kHeading = 0x104u, kRootTurn = 0x364u; // what addNullSpeed_Rotation adds to the heading (x f12)
    constexpr uint32_t kMotionStep = 0x444u, kSpeedRate = 0x5A8u, kMotion = 0x428u, kState = 0x2F4u, kNullSpeedAt = 0x330u, kGeneFollow = 0x15F0u;
    constexpr uint32_t kEnemyFrameFlags[2] = {0x16D0u, 0x16D4u};
    constexpr uint32_t kEnemyFrameMask[2] = {~0x77288B82u, ~0xFFB1DBBBu}; // the bits the update clears every frame
    constexpr uint32_t kGeneFrameFlags = 0x15F4u; // Gene's per-frame flags (the action chooser's "an action is available")
    constexpr uint32_t kModelFlags = 0x250u, kNeverClipped = 0x10000u; // cModel_isClip 0x14B4A8
    constexpr uint32_t kGeneAim[2] = {0x640u, 0x648u};                 // the object his camera looks at, and a byte

    // The module's records (game thread). Tools read and set them through state() (shadow_test: seeded per check,
    // compared after each run).
    struct State
    {
        std::unordered_map<uint32_t, EnemyStep> step;
        std::unordered_map<uint32_t, StepFallThrough> fallThrough;
        std::unordered_map<uint32_t, HandlerMoves> moves;
        std::unordered_map<uint32_t, EnemyFlags> flags;
        uint32_t handlerStack[8] = {};  // the object whose handler runs (0 on a held update: nothing is recorded)
        uint32_t dispatchStack[8] = {}; // the object of every dispatch, ticks and held updates alike
        bool kindStack[8] = {};         // ... an enemy kind's (batch E: its fall-through stores note the state they leave)
        int handlerDepth = 0;
        bool holdCalling = false; // a held update's repeats run: the recorders ignore them
        std::unordered_map<uint32_t, EnemyStep> press; // the pad's pressed word on an object's held update: state = the bits, counter
        uint32_t pressAdded[8] = {}; // by handler: the bits put back for it alone
        uint32_t slowRateAt = 0, slowRateManager = 0;
        float slowRateValue = 1.0f;
        std::unordered_map<uint32_t, EnemyStep> contact; // what an attack hit, seen between ticks (frameContact): state, counter
        uint32_t geneState = 0; // Gene's state as an enemy's handler found it (a catch changes it)
        uint32_t geneFlagsObj = 0, geneFlagsAt = 0, geneFlagsBefore = 0, geneFlagsAdded = 0;
        bool geneShown = false;
        uint32_t geneAim[2] = {};
        uint32_t geneAtStart = 0; // Gene's state when the update began (he updates first: a later change of it is his own)
        std::unordered_map<uint32_t, ObjectStep> objects; // F1: the objects' dispatches
        uint32_t objectStack[8] = {};                      // the object whose handler runs (held updates too)
        bool objectTail[8] = {};                           // ... held, its handler run for its tail only (heldTail)
        int objectDepth = 0;
        bool operator==(const State &o) const
        {
            bool same = step == o.step && fallThrough == o.fallThrough && moves == o.moves && flags == o.flags &&
                        objects == o.objects && objectDepth == o.objectDepth &&
                        handlerDepth == o.handlerDepth && holdCalling == o.holdCalling &&
                        press == o.press &&
                        slowRateAt == o.slowRateAt && slowRateManager == o.slowRateManager &&
                        std::bit_cast<uint32_t>(slowRateValue) == std::bit_cast<uint32_t>(o.slowRateValue) &&
                        geneFlagsObj == o.geneFlagsObj && geneFlagsAt == o.geneFlagsAt &&
                        geneFlagsBefore == o.geneFlagsBefore && geneFlagsAdded == o.geneFlagsAdded;
            for (int i = 0; i < 8; ++i)
                same = same && handlerStack[i] == o.handlerStack[i] && dispatchStack[i] == o.dispatchStack[i] && kindStack[i] == o.kindStack[i] &&
                       pressAdded[i] == o.pressAdded[i] &&
                       objectStack[i] == o.objectStack[i] && objectTail[i] == o.objectTail[i];
            return same;
        }
    };
    State &state();

    // ---- a dispatch: decide (pure), then the commits and the held update's work ----
    // What the dispatcher has in hand at its jalr (read through its env: a shadowed native reads its scratch).
    struct Dispatch
    {
        uint32_t obj = 0, state = 0, motion = 0, counter = 0;
        bool gene = false; // Gene's dispatcher (the press carry, his frame flags, his slow-motion rate)
        // The enemy kinds (batch E, Dec 11: claude/f1-map.md "The enemy kinds' step hold"): the 8 enemy classes whose update
        // dispatches the mode through its own table (cEm30 0x277568 .. cEma5 0x289E38; their modes are phase dispatchers).
        // Their update does not clear the frame flags (+0x16D0 / +0x16D4: only cEm00's does), so these are not repeated; a
        // step that starts a motion comes from their own census (fn: the mode's function the jalr goes to); a fall-through
        // store, phase or step, is the last change if the state is still as it left it.
        bool kind = false;
        uint32_t fn = 0;
    };
    // What this update does (decide: reads the records, changes nothing).
    struct Plan
    {
        bool held = false;        // the handler is held: the repeats below, then the jalr to kNoOp
        bool fromTick = false;    // the tick's record (`moves`); else moveMotion + both null speeds at 1.0
        HandlerMoves moves;
        bool setStep = false;     // the tick's motion step and rate again (same motion)
        bool ownSpeed = false;    // the handler's own null speed again (enemies)
        float turn = 0.0f;        // this update's share of the turn the tick left (enemies)
        // The motion's own movement ended on the tick (enemies): it reached its end, or the next step starts another motion, so
        // at 30 the pose this update goes on to never comes. Moved by it, every motion took the enemy half a frame further than at 30: up to 0.2 m
        // in a charge, 15 - 19 degrees in a spin (Dec 7, the rate lab: mode 0 phases 13 and 99, mode 1 phase 7).
        bool rootDone = false;
        bool follow = false;      // Gene: his handler's camera keep again
        bool enemyFlags = false;  // the per-frame bits the tick's handler set
        uint32_t flagsAdd[2] = {};
        bool geneFlags = false;
        uint32_t geneFlagsAdd = 0;
        bool geneShown = false;   // the "never clipped" bit the tick's handler set (the grabs)
        bool geneAim = false;     // mode 1: what the tick left in kGeneAim
        uint32_t geneAimAt[2] = {};
        bool slowRate = false;    // Gene: the tick's cEmManage_SetSpeedRate again
        uint32_t slowManager = 0;
        float slowValue = 1.0f;
    };
    Plan decide(const Dispatch &d);

    // The commits (the hooks and RealEnv natives; never a shadow run: the original's hooks commit there).
    // The dispatch's records (before the plan's work): its state, the handler stack, the tick's empty records. A press on the
    // object's held update before is put back for its handler (handlers read the pad's pressed edge, which exists for one
    // update only: Gene's moves, the enemy that counts his presses in a grab); handlerEnd takes it out again.
    void begin(const Dispatch &d, uint8_t *rdram);
    // Around a held update's repeats: the recorders ignore the calls.
    void heldCalls(bool on);
    // After the plan's work: the press on this held update, for the object's next.
    void afterHeld(const Dispatch &d, uint8_t *rdram);
    // Every 1024 updates: the records two updates old go.
    void upkeep(uint32_t counter);
    // After a dispatcher's handler returns (Gene 0x10B750, mode 0 0x20FAF8, mode 1 0x24C37C, mode 2 0x25E778; the
    // natives call it there): pops the handler, records the state, motion, step, rate and frame flags it left.
    void handlerEnd(uint8_t *rdram);

    // An angle in -pi .. pi.
    float wrapped(float angle);

    // The held update's work, one implementation for the hooks and the natives. Act: callsBegin() / callsEnd() (the
    // commit heldCalls, or nothing in a shadow run), read32 / write32 / setF32 (an offset into the object), call(fn, a0,
    // f12) and request(const ActionRequest &) (host calls: the hooks make them with callGuest, run to their end, the
    // context put back after), noop() (the jalr goes to kNoOp).
    template <class Act>
    void runHeld(const Plan &p, uint32_t obj, Act &act)
    {
        act.callsBegin();
        if (p.fromTick)
        {
            const HandlerMoves &m = p.moves;
            if (p.follow)
                act.setF32(kGeneFollow, m.follow);
            if (p.setStep)
            {
                act.setF32(kMotionStep, m.step);
                act.setF32(kSpeedRate, m.rate);
            }
            if (p.turn != 0.0f && act.read32(kHeading) == std::bit_cast<uint32_t>(m.heading)) // nobody turned it since
                act.setF32(kHeading, wrapped(std::bit_cast<float>(act.read32(kHeading)) + p.turn));
            for (int i = 0; i < m.move; ++i)
                act.call(kMoveMotion, obj, 0.0f);
            if (p.ownSpeed)
                for (uint32_t i = 0; i < 3u; ++i)
                    if (i != 1u || m.ownY)
                        act.setF32(kNullSpeedAt + 4u * i, m.speed[i]);
            const bool rootDone = p.rootDone && m.move != 0u, still = rootDone && !p.ownSpeed;
            for (int i = rootDone ? m.rot : 0; i < m.rot; ++i)
                act.call(kNullRotation, obj, m.rotF12);
            for (int i = still ? m.null : 0; i < m.null; ++i)
                act.call(kNullSpeed, obj, m.nullF12);
            for (int i = still ? m.byNull : 0; i < m.byNull; ++i)
                act.call(kMoveByNull, obj, m.byNullF12);
            for (int i = 0; i < m.requests; ++i)
                act.request(m.request[i]);
            if (m.late != 0u)
                act.call(m.late, obj, 0.0f);
        }
        else
        {
            act.call(kMoveMotion, obj, 0.0f);
            act.call(kNullRotation, obj, 1.0f);
            act.call(kNullSpeed, obj, 1.0f);
        }
        act.callsEnd();
        if (p.enemyFlags)
            for (int i = 0; i < 2; ++i)
                act.write32(kEnemyFrameFlags[i], act.read32(kEnemyFrameFlags[i]) | p.flagsAdd[i]);
        if (p.geneFlags)
            act.write32(kGeneFrameFlags, act.read32(kGeneFrameFlags) | p.geneFlagsAdd);
        if (p.geneShown)
            act.write32(kModelFlags, act.read32(kModelFlags) | kNeverClipped);
        if (p.geneAim)
        {
            act.write32(kGeneAim[0], p.geneAimAt[0]);
            act.write32(kGeneAim[1], (act.read32(kGeneAim[1]) & ~0xFFu) | (p.geneAimAt[1] & 0xFFu));
        }
        act.noop();
        if (p.slowRate)
            act.call(kSetSpeedRate, p.slowManager, p.slowValue);
    }

    // ---- the hooks (frame_patches.cpp registers them) ----
    // The dispatch hook on Gene's and mode 0's dispatchers (and the mode 1 / 2 originals while their natives are off or
    // shadowed), and on the enemy kinds' mode calls (kind): the object in ObjReg, the handler in FnReg.
    void dispatchHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, int objReg, int fnReg, bool gene, bool kind = false);
    // The recorders, while a dispatcher's handler runs on a tick: the motion calls (which: 0 moveMotion, 1 rotation,
    // 2 null speed, 3 cObjBase_MoveByNullSpeed), an action request, a fall-through store.
    void motionCalled(uint8_t *rdram, int which, uint32_t obj, float f12);
    // moveMotion is done (its epilogue): the root delta it left in the null speed.
    void motionMoved(uint8_t *rdram, uint32_t obj, bool ended);
    // Is this one of the enemies' handlers running on a tick, for this enemy? (a state change it makes now is held)
    bool inTickHandler(const uint8_t *rdram, uint32_t obj);
    // Turn_dest / Turn_dest_dir inside a handler: the heading asked with, the angle to the goal, the most it may turn.
    void turnAsked(uint8_t *rdram, float heading, float angle, float most);
    // A test (a guest function of the object, answered "no" on this update) that the 30 FPS game asks at the frame's end: when
    // the handler is held there, the hold asks it. On a tick, inside the object's handler.
    void askLater(uint8_t *rdram, uint32_t obj, uint32_t fn);
    // The tick's record of such a test, for the frame's later updates (null: it was not asked on the tick).
    const HandlerMoves *askedOnTick(const uint8_t *rdram, uint32_t obj, uint32_t fn);
    const HandlerMoves *askedOnTickAt(uint32_t counter, uint32_t obj, uint32_t fn); // a native: the counter read through its env
    // What an enemy's attack has hit (record: its volume's, hit: the object or 0), as the 30 FPS game's handlers see it: once a
    // frame, on the tick. A hit made out between ticks is kept for the next one.
    uint32_t frameContact(const uint8_t *rdram, uint32_t record, uint32_t hit);
    void requestMade(uint8_t *rdram, uint32_t fn, const uint32_t args[7]);
    void fallThroughStored(uint8_t *rdram, uint32_t obj, uint8_t step, bool phase = false);
    // Gene's cEmManage_SetSpeedRate on this update (his slow-motion states call it every frame).
    void slowRateCalled(uint8_t *rdram, uint32_t manager, float value);
    // At each frame's start: no handler spans a frame (a load or a rate switch left one open).
    void frameStart(const uint8_t *rdram);

    // A hook's host call is running (shadow.cpp's lockstep matches a shadowed native's hostCall against it).
    bool inHookCall();
    // The game's frame counter as the records note it (GameWork +0x210).
    uint32_t counterNow(const uint8_t *rdram);

    // ---- the objects' step hold (F1, Dec 10: claude/f1-map.md "Grilled") ----
    // The props' and gimmicks' Moves (78 in 0x171200 .. 0x1C9860: lbu +0x2F4 -> the mode's member-function table -> jalr
    // handler) hold the handler on an update after the 30 FPS frame's first when the object's state changed after its
    // dispatch on the tick and before this update began: its handler's own change, or one made by whatever updated after it
    // (a later object, the effects, the camera): at 30 the new state's code first runs on the next frame (K, Dec 10). A
    // change made in this update before the dispatch (the damage pass, the Move's own hit check, Gene, the enemies, who all
    // update before the objects) runs at once, as at 30; so does a fall-through store's (a phase or step stored and run
    // straight into: tools/fps60/fallthrough_census.py, Handler::stepInto / phaseInto). Nothing of the handler runs on a held
    // update (no repeats). At k > 2 the hold lasts to the frame's last update. 75 Moves through hooks (the generated
    // block in recomp/kamite.toml), the three native ones (game/objects/om_ticks.cpp modeTick) through decide / commit.
    struct ObjectDispatch
    {
        uint32_t obj = 0, state = 0, counter = 0;
    };
    bool decideObject(const ObjectDispatch &d);                // pure: is this update's handler held?
    // A held update of a handler with work after its state's switch that runs every update (the breaks' debris, the crusher's
    // hit test): the handler still runs, its state's load reads 0xFF (the switch is skipped, the rest runs). The 42 handlers
    // the one-update stopgaps were on (their dispatch loads: km_fps60_held_tail_*; the natives' dispatchState()). The rest
    // are held whole (the jalr to NoOp_100318).
    bool tailHandler(uint32_t fn);
    void beginObject(const ObjectDispatch &d, bool held, bool tail = false); // commit: the record, the handler pushed
    bool heldTail(uint32_t obj); // the handler running now is `obj`'s, as a held update's tail
    void objectHandlerEnd(uint8_t *rdram);                     // after the handler (or the held NoOp) returns
    // The hook before a Move's jalr (the object in ObjReg, the handler in FnReg).
    void objectDispatchHook(uint8_t *rdram, R5900Context *ctx, int objReg, int fnReg);
}
