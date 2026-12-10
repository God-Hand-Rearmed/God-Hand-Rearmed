// Native audio step 1b part 3: cri_adxi.irx's SIF RPC server function (f_0720) and the handlers the game calls that
// stay in the module's memory, members of class Cri (cri_native.cpp includes this inside the class). The reference is
// the audio kit's find/S1d_tree.c (proven against the original words: find/tools/difftest_cases_1d.h); the layouts are
// cri_layout.h. Handlers that reach the kernel or libsd (0x40C init, 0x40D teardown, 0x40E / 0x40F the movies' core
// switch) and those the game never calls run the module's own code: rpcNative() says which (K, Dec 10: the original
// code until the IOP-off step). The guest's printf lines on its error paths are not repeated (no RAM effect).

public:
// whether f_0720 runs natively for this function number (else the module's code runs, the call is not counted)
bool rpcNative(uint32_t fno)
{
    if (fno < 4u)
        return true; // 0 / 1: nothing; 2 open; 3 close
    const uint32_t n = fno - 0x400u;
    if (n >= L::kRpcHandlers.count)
        return true; // no handler: nothing
    const uint32_t handler = m.r32(at(L::kRpcHandlers.offset) + n * 4u);
    if (handler == 0u)
        return true;
    switch (handler - m_base)
    {
    case kRpcSjxCreate:
    case kRpcSjxDestroy:
    case kRpcSjxInit:
    case kRpcRnaCreate:
    case kRpcRnaDestroy:
    case kRpcRnaInit:
    case kRpcUniCreate:
    case kRpcSjDestroy:
        return true;
    default:
        return false;
    }
}

// f_0720(fno, buf, size): the reply is the argument buffer, changed in place; returns buf
uint32_t rpcServer(uint32_t fno, uint32_t buf)
{
    if (fno == 2u)
        m.w32(buf, dtxOpen(m.r32(buf), m.r32(buf + 4u), m.r32(buf + 8u), m.r32(buf + 12u)));
    else if (fno == 3u)
        fillGuest(m.r32(buf), 0u, L::kDtx.stride); // f_0AE8: the channel cleared
    else if (fno >= 0x400u && fno - 0x400u < L::kRpcHandlers.count)
    {
        const uint32_t handler = m.r32(at(L::kRpcHandlers.offset) + (fno - 0x400u) * 4u);
        if (handler == 0u)
            return buf;
        switch (handler - m_base)
        {
        case kRpcSjxCreate:
            sjxCreate(buf);
            break;
        case kRpcSjxDestroy: // f_960C
            m.w8(m.r32(buf), 0u);
            break;
        case kRpcSjxInit:
            dtxCallbacks(0u, L::kSjxChannel, kSjxRecv, kSjxSend);
            break;
        case kRpcRnaCreate:
            rnaCreate(buf);
            break;
        case kRpcRnaDestroy:
            rnaDestroy(buf);
            break;
        case kRpcRnaInit: // f_1388
            psmReinit(m.r32(buf), m.r32(buf + 4u), m.r32(buf + 8u));
            dtxCallbacks(1u, L::kRnaChannel, kRnaRecv, kRnaSend);
            break;
        case kRpcUniCreate: // f_8F5C
            m.w32(buf, uniCreate(m.r32(buf), m.r32(buf + 4u), m.r32(buf + 8u)));
            break;
        case kRpcSjDestroy: // f_8F9C: through the ring's vtable (+0x0C)
            ringDestroy(m.r32(buf));
            break;
        default:
            decline("RPC handler not native", handler - m_base);
        }
    }
    return buf;
}

private:
static constexpr uint32_t kRpcSjxCreate = 0x954Cu, kRpcSjxDestroy = 0x960Cu, kRpcSjxInit = 0x9628u;
static constexpr uint32_t kRpcRnaCreate = 0x1238u, kRpcRnaDestroy = 0x1350u, kRpcRnaInit = 0x1388u;
static constexpr uint32_t kRpcUniCreate = 0x8F5Cu, kRpcSjDestroy = 0x8F9Cu;
static constexpr uint32_t kSjxRecv = 0x9360u, kSjxSend = 0x940Cu, kRnaRecv = 0x0EA0u, kRnaSend = 0x1078u; // DTX callbacks
static constexpr uint32_t kRbfDestroy = 0x6CD4u, kUniDestroy = 0x7F88u, kVtDestroy = 0x0Cu;                // vtable +0x0C
// PSM_Create's error messages (f_32B4 copies them)
static constexpr uint32_t kMsgPsmCore = 0xC920u, kMsgPsmChannels = 0xC954u, kMsgPsmSlot = 0xC988u, kMsgPsmBuffer = 0xC9B4u,
                          kMsgPsmBufferNull = 0xC9E0u, kMsgPsmRing = 0xCA08u;
// RCV_Destroy / RCV_SetInSj / RCV_SetOutSj
static constexpr uint32_t kMsgDestroyNull = 0xCF7Cu;
static constexpr uint32_t kMsgInSjRcv = 0xD068u, kMsgInSjNull = 0xD090u, kMsgInSjBusy = 0xD0B8u;
static constexpr uint32_t kMsgOutSjRcv = 0xD104u, kMsgOutSjNull = 0xD12Cu, kMsgOutSjBusy = 0xD154u;

// ---- DTX ----

// f_09D0(id, eewk, iopwk, wklen): open a channel (each check prints its message and returns 0)
uint32_t dtxOpen(uint32_t id, uint32_t eewk, uint32_t iopwk, uint32_t length)
{
    if ((eewk & 0x3Fu) != 0u || (iopwk & 0x1Fu) != 0u || (length & 0x3Fu) != 0u || id >= L::kDtx.count)
        return 0u;
    const uint32_t chan = at(L::kDtx.offset) + id * L::kDtx.stride;
    if (m.rs8(chan + L::Dtx::used) != 0u)
        return 0u;
    m.w32(chan + L::Dtx::payload, length - 0x40u);
    m.w32(chan + L::Dtx::buffer, iopwk);
    m.w32(chan + L::Dtx::seq, 0u);
    m.w32(chan + L::Dtx::length, length);
    m.w32(chan + L::Dtx::peer, eewk);
    m.w8(chan + L::Dtx::state, 1u);
    m.w32(chan + L::Dtx::header, iopwk + m.r32(chan + L::Dtx::payload));
    fillGuest(iopwk, 0u, length);
    m.w8(chan + L::Dtx::eeFlag, 1u);
    m.w8(chan + L::Dtx::used, 1u);
    return chan;
}
// f_9628 / the end of f_1388: f_0990(id) (the channel, used or not) kept in the module's global, its callbacks set
// (f_0B0C / f_0B18, arguments 0)
void dtxCallbacks(uint32_t id, uint32_t global, uint32_t recv, uint32_t send)
{
    const uint32_t chan = at(L::kDtx.offset) + id * L::kDtx.stride;
    m.w32(at(global), chan);
    m.w32(chan + L::Dtx::recv, at(recv));
    m.w32(chan + L::Dtx::recvArg, 0u);
    m.w32(chan + L::Dtx::send, at(send));
    m.w32(chan + L::Dtx::sendArg, 0u);
}

// ---- SJX ----

// f_954C: the first free entry takes the EE's ring pair; the reply its address (0 when all 32 are taken)
void sjxCreate(uint32_t buf)
{
    for (uint32_t i = 0; i < L::kSjx.count; ++i)
    {
        const uint32_t entry = at(L::kSjx.offset) + i * L::kSjx.stride;
        if (m.rs8(entry + L::Sjx::used) != 0u)
            continue;
        fillGuest(entry, 0u, L::kSjx.stride);
        m.w32(entry + L::Sjx::ring, m.r32(buf + 4u));
        m.w32(entry + L::Sjx::mirror, m.r32(buf));
        m.w32(entry + L::Sjx::line, m.r32(buf + 8u) == 1u ? 0u : 1u);
        m.w8(entry + L::Sjx::used, 1u);
        m.w32(entry + L::Sjx::eeObject, m.r32(buf + 12u));
        m.w32(buf, entry);
        return;
    }
    m.w32(buf, 0u);
}

// ---- IOPRNA ----

// f_1238 {channels, core, ring per channel}: the first free RNA and its PSM; the reply the RNA (0 when all 16 are
// taken). A PSM that cannot be made leaves the module in an endless loop (+0x1304): declined.
void rnaCreate(uint32_t buf)
{
    uint32_t rna = 0u;
    for (uint32_t i = 0; i < L::kRna.count && rna == 0u; ++i)
        if (const uint32_t r = at(L::kRna.offset) + i * L::kRna.stride; m.rs8(r + L::Rna::used) == 0u)
            rna = r;
    if (rna == 0u)
    {
        m.w32(buf, 0u);
        return;
    }
    fillGuest(rna, 0u, L::kRna.stride);
    const uint32_t channels = m.r32(buf);
    m.w32(rna + L::Rna::curCh, channels);
    m.w32(rna + L::Rna::maxCh, channels);
    const uint32_t core = m.r32(buf + 4u);
    for (uint32_t ch = 0; s32(ch) < s32(m.r32(rna + L::Rna::maxCh)); ++ch)
        m.w32(rna + L::Rna::input + ch * 4u, m.r32(buf + 8u + ch * 4u));
    // f_25E0 reads the rings through a pointer to the RNA's own words, one per channel (two at most: below)
    const uint32_t rings[2] = {m.r32(rna + L::Rna::input), m.r32(rna + L::Rna::input + 4u)};
    const uint32_t psm = psmCreate(core, m.r32(rna + L::Rna::maxCh), rings);
    m.w32(rna + L::Rna::psm, psm);
    if (psm == 0u)
        decline("PSM_Create failed (the module spins at +0x1304)");
    psmSetChannels(psm, m.r32(rna + L::Rna::curCh));
    psmSetRate(m.r32(rna + L::Rna::psm), m.r32(at(L::kBaseRate)));
    m.w8(rna + L::Rna::used, 1u);
    m.w32(buf, rna);
}

// f_1350 {rna}: its PSM destroyed, the RNA freed (not checked: an RNA of 0 reads and writes low IOP RAM, as the guest)
void rnaDestroy(uint32_t buf)
{
    const uint32_t rna = m.r32(buf);
    psmDestroy(m.r32(rna + L::Rna::psm));
    m.w32(rna + L::Rna::psm, 0u);
    m.w8(rna + L::Rna::used, 0u);
}

// ---- PSM ----

// f_32B4: the PSM error report: the message into the module's buffer, then the error callback if one is set
void psmError(uint32_t message)
{
    strncpyGuest(at(L::kPsmErrorText), at(message), 0xFFu);
    if (const uint32_t callback = m.r32(at(L::kPsmErrorCallback)); callback != 0u)
        decline("PSM error callback", callback - m_base);
}

// f_25E0 (PSM_Create): a PSM for `channels` channels on `core` with the given input rings, each channel with a PSMSLT (and its RCV), a temporary buffer and an SJRBF on that buffer;
// volume 255, the module's base rate. 0 on failure (what was made for earlier channels is not freed, as the guest).
uint32_t psmCreate(uint32_t core, uint32_t channels, const uint32_t (&rings)[2])
{
    if (core >= 2u)
    {
        psmError(kMsgPsmCore);
        return 0u;
    }
    if (s32(channels) < 0)
    {
        psmError(kMsgPsmChannels);
        return 0u;
    }
    if (s32(channels) > 2) // the PSM has two words per channel field; f_2F08's volume array holds two
        decline("PSM over 2 channels", channels);
    lock(kPsmNest, kPsmResult, kPsmSaved);
    uint32_t psm = 0u;
    for (uint32_t i = 0; i < L::kPsm.count && psm == 0u; ++i) // f_2570
        if (const uint32_t p = at(L::kPsm.offset) + i * L::kPsm.stride; m.rs8(p + L::Psm::used) == 0u)
            psm = p;
    if (psm == 0u)
    {
        unlock(kPsmNest, kPsmResult, kPsmSaved);
        return 0u;
    }
    for (uint32_t ch = 0; s32(ch) < s32(channels); ++ch)
    {
        uint32_t failed = 0u;
        const uint32_t slot = slotCreate();
        m.w32(psm + L::Psm::slot + ch * 4u, slot);
        if (slot == 0u)
            failed = kMsgPsmSlot;
        uint32_t entry = 0u, buffer = 0u;
        if (failed == 0u)
        {
            entry = bufferTake();
            m.w32(psm + L::Psm::buffer + ch * 4u, entry);
            if (entry == 0u)
                failed = kMsgPsmBuffer;
        }
        if (failed == 0u)
        {
            buffer = m.r32(entry + L::Tbuf::address); // f_6854
            m.w32(psm + L::Psm::bufferAddress + ch * 4u, buffer);
            if (buffer == 0u)
                failed = kMsgPsmBufferNull;
        }
        uint32_t ring = 0u;
        if (failed == 0u)
        {
            ring = rbfCreate(buffer, 0x400u, 0u);
            m.w32(psm + L::Psm::output + ch * 4u, ring);
            if (ring == 0u)
                failed = kMsgPsmRing;
        }
        if (failed != 0u)
        {
            psmError(failed);
            psmDestroy(psm);
            unlock(kPsmNest, kPsmResult, kPsmSaved);
            return 0u;
        }
        (void)numData(ring, kFree); // through its vtable (+0x24); the result goes to f_1810, which does nothing
        slotSetOutput(m.r32(psm + L::Psm::slot + ch * 4u), m.r32(psm + L::Psm::output + ch * 4u));
        const uint32_t input = rings[ch];
        m.w32(psm + L::Psm::input + ch * 4u, input);
        slotSetInput(m.r32(psm + L::Psm::slot + ch * 4u), input);
    }
    m.w8(psm + L::Psm::maxCh, channels);
    m.w32(psm + L::Psm::core, u32(-1));
    m.w32(psm + L::Psm::mixSlot, u32(-1));
    m.w32(psm + L::Psm::mixSlot + 4u, u32(-1));
    psmCreateCore(psm, core);
    psmSetStmType(psm, 0u);
    psmSetChannels(psm, m.rs8(psm + L::Psm::maxCh));
    for (uint32_t ch = 0; s32(ch) < s32(m.rs8(psm + L::Psm::maxCh)); ++ch)
        psmSetGain(psm, ch, 0xFFu);
    psmSetRate(psm, m.r32(at(L::kBaseRate)));
    m.w8(psm + L::Psm::started, 0u);
    m.w8(psm + L::Psm::used, 1u);
    unlock(kPsmNest, kPsmResult, kPsmSaved);
    return psm;
}

// f_2F08 as PSM_Create calls it (no old core): each channel's ring into the core's mixer, then f_2C3C with the
// guest's volume array, which there holds stale stack words. PSM_Create then sets every channel's volume to 255 (and
// so the same slots' gains), so whatever stood there leaves no trace, as long as every channel took a mixer slot; a
// refused slot (no mixer for the core) leaves core -1 and the stale gains in place: declined.
void psmCreateCore(uint32_t psm, uint32_t core)
{
    m.w32(psm + L::Psm::core, core);
    for (uint32_t ch = 0; s32(ch) < s32(m.rs8(psm + L::Psm::maxCh)); ++ch)
    {
        const uint32_t mixSlot = psm + L::Psm::mixSlot + ch * 4u;
        m.w32(mixSlot, mixAddRing(m.r32(at(L::kMixByCore) + (core << 2)), m.r32(psm + L::Psm::output + ch * 4u)));
        if (s32(m.r32(mixSlot)) < 0)
            decline("PSM_Create: a mixer refused the ring (stale volumes stay)", ch);
        psmSetGain(psm, ch, 0u); // the stale volume's stand-in: overwritten before the PSM is handed out
    }
}

// f_2810 (PSM_Destroy): stopped, each channel's PSMSLT, mixer slot, SJRBF (through its vtable) and buffer freed, cleared
void psmDestroy(uint32_t psm)
{
    if (psm == 0u)
        return;
    lock(kPsmNest, kPsmResult, kPsmSaved);
    psmStop(psm);
    for (uint32_t ch = 0; s32(ch) < s32(m.rs8(psm + L::Psm::maxCh)); ++ch)
    {
        if (const uint32_t slot = m.r32(psm + L::Psm::slot + ch * 4u); slot != 0u)
            slotDestroy(slot);
        // core -1 reads the word before the core table (+0xDC04), as the guest does
        mixRemoveSlot(m.r32(at(L::kMixByCore) + (m.r32(psm + L::Psm::core) << 2)), m.r32(psm + L::Psm::mixSlot + ch * 4u));
        if (const uint32_t ring = m.r32(psm + L::Psm::output + ch * 4u); ring != 0u)
            ringDestroy(ring);
        if (const uint32_t buffer = m.r32(psm + L::Psm::buffer + ch * 4u); buffer != 0u)
            m.w32(buffer + L::Tbuf::taken, 0u); // f_6840
    }
    fillGuest(psm, 0u, L::kPsm.stride); // f_25BC
    unlock(kPsmNest, kPsmResult, kPsmSaved);
}

// f_1F44(count, buffer, size): the temporary buffers set up again, every used PSM destroyed and made again with its
// core, channel count and rings (its new address is not handed back: the RNAs keep the old one, as the guest)
void psmReinit(uint32_t count, uint32_t buffer, uint32_t size)
{
    m.w32(at(L::kBufferCount), count);
    m.w32(at(L::kBufferBase), buffer);
    m.w32(at(L::kBufferSize), size);
    // f_678C: entry i's address = buffer + i * 0x400 (count is not bounded by the table: the guest writes on)
    if (s32(count) > 0 && buffer != 0u && s32(size) > 0)
        for (uint32_t i = 0; s32(i) < s32(count); ++i)
            m.w32(at(L::kBuffers.offset) + i * L::kBuffers.stride + L::Tbuf::address, buffer + i * 0x400u);
    for (uint32_t i = 0; i < L::kPsm.count; ++i)
    {
        const uint32_t psm = at(L::kPsm.offset) + i * L::kPsm.stride;
        if (m.rs8(psm + L::Psm::used) != 1u)
            continue;
        // f_1F44 keeps the two input rings in a stack array and the channel count as a signed byte
        const uint32_t rings[2] = {m.r32(psm + L::Psm::input), m.r32(psm + L::Psm::input + 4u)};
        const uint32_t core = m.r32(psm + L::Psm::core), channels = m.rs8(psm + L::Psm::maxCh);
        psmDestroy(psm);
        (void)psmCreate(core, channels, rings);
    }
}

// f_67D4: the first temporary buffer not taken that has an address, now taken; 0 when none
uint32_t bufferTake()
{
    for (uint32_t i = 0; i < L::kBuffers.count; ++i)
    {
        const uint32_t entry = at(L::kBuffers.offset) + i * L::kBuffers.stride;
        if (m.r32(entry + L::Tbuf::taken) == 0u && m.r32(entry + L::Tbuf::address) != 0u)
        {
            m.w32(entry + L::Tbuf::taken, 1u);
            return entry;
        }
    }
    return 0u;
}

// ---- PSMSLT / RCV ----

// f_6488 (PSMSLT_Create): the first free slot with a new RCV (output rate, most, least, input rate: the base rate)
uint32_t slotCreate()
{
    uint32_t slot = 0u;
    for (uint32_t i = 0; i < kSlotCount && slot == 0u; ++i) // f_6414
        if (const uint32_t s = at(kSlots) + i * kSlotSize; m.rs8(s + Slot::used) == 0u)
            slot = s;
    if (slot == 0u)
        return 0u;
    uint32_t rcv = 0u;
    for (uint32_t i = 0; i < L::kRcv.count && rcv == 0u; ++i) // f_9818
        if (const uint32_t r = at(L::kRcv.offset) + i * L::kRcv.stride; m.r32(r + Rcv::used) == 0u)
            rcv = r;
    if (rcv != 0u)
    {
        m.w32(rcv + Rcv::used, 1u);
        m.w32(rcv + Rcv::inRate, kDefaultRate);
        m.w32(rcv + Rcv::outRate, kDefaultRate);
        m.w32(rcv + Rcv::most, 0x7FFFFFFFu);
    }
    m.w32(slot + Slot::rcv, rcv);
    if (rcv == 0u)
    {
        slotClear(slot);
        return 0u;
    }
    rcvSetOutRate(m.r32(slot + Slot::rcv), m.r32(at(L::kBaseRate)));
    rcvSetMost(m.r32(slot + Slot::rcv), 0x200u);
    rcvSetLeast(m.r32(slot + Slot::rcv), 0x20u);
    slotSetRate(slot, m.r32(at(L::kBaseRate)));
    m.w32(slot + Slot::totalIn, 0u);
    m.w32(slot + kSlotCount0, 0u);
    m.w32(slot + Slot::totalOut, 0u);
    m.w32(slot + kSlotCount1, 0u);
    m.w8(slot + Slot::started, 0u);
    m.w8(slot + Slot::used, 1u);
    return slot;
}
// f_6460
void slotClear(uint32_t slot)
{
    m.w8(slot + Slot::used, 0u);
    fillGuest(slot, 0u, kSlotSize);
}
// f_6534 (PSMSLT_Destroy): stopped if started, its RCV destroyed (f_9894), cleared
void slotDestroy(uint32_t slot)
{
    slotStop(slot);
    const uint32_t rcv = m.r32(slot + Slot::rcv);
    if (rcv == 0u)
        rcvError(kMsgDestroyNull);
    else
    {
        if (m.r32(rcv + Rcv::used) == 1u)
            rcvStop(rcv);
        fillGuest(rcv, 0u, L::kRcv.stride);
        m.w32(rcv + Rcv::used, 0u);
    }
    slotClear(slot);
}
// f_6584 / f_65CC: a channel's input / output ring, to its RCV (f_9D68 / f_9DF4: refused while converting) and to the slot
void slotSetInput(uint32_t slot, uint32_t ring)
{
    if (slot == 0u || ring == 0u)
        return;
    rcvSetRing(m.r32(slot + Slot::rcv), ring, Rcv::input, kMsgInSjRcv, kMsgInSjNull, kMsgInSjBusy);
    m.w32(slot + Slot::input, ring);
}
void slotSetOutput(uint32_t slot, uint32_t ring)
{
    if (slot == 0u || ring == 0u)
        return;
    rcvSetRing(m.r32(slot + Slot::rcv), ring, Rcv::output, kMsgOutSjRcv, kMsgOutSjNull, kMsgOutSjBusy);
    m.w32(slot + Slot::output, ring);
}
void rcvSetRing(uint32_t rcv, uint32_t ring, uint32_t field, uint32_t msgRcv, uint32_t msgRing, uint32_t msgBusy)
{
    if (rcv == 0u)
        rcvError(msgRcv);
    else if (ring == 0u)
        rcvError(msgRing);
    else if (rcvStatus(rcv) == 1u)
        rcvError(msgBusy);
    else
        m.w32(rcv + field, ring);
}

// ---- rings ----

// f_6BC8 (SJRBF_Create, under the SJ lock): the first free SJRBF on `buffer`, reset (f_6F1C); 0 when all 128 are taken
uint32_t rbfCreate(uint32_t buffer, uint32_t size, uint32_t extra)
{
    lock(kSjNest, kSjResult, kSjSaved);
    uint32_t obj = 0u;
    for (uint32_t i = 0; i < L::kRbf.count && obj == 0u; ++i)
        if (const uint32_t o = at(L::kRbf.offset) + i * L::kRbf.stride; m.r32(o + Rbf::valid) == 0u)
            obj = o;
    if (obj != 0u)
    {
        m.w32(obj + Rbf::valid, 1u);
        m.w32(obj + Rbf::vtable, at(L::kRbfVtable));
        m.w32(obj + L::Rbf::name, at(L::kRbfName));
        m.w32(obj + Rbf::buffer, buffer);
        m.w32(obj + Rbf::size, size);
        m.w32(obj + Rbf::extra, extra);
        m.w32(obj + Rbf::errorCallback, at(L::kRbfErrorCallback));
        m.w32(obj + Rbf::errorArg, obj);
        // f_6F1C (the checks it makes cannot fail here)
        m.w32(obj + Rbf::data, 0u);
        m.w32(obj + Rbf::writePos, 0u);
        m.w32(obj + Rbf::readPos, 0u);
        m.w32(obj + Rbf::takenFree, 0u);
        m.w32(obj + Rbf::putFree, 0u);
        m.w32(obj + Rbf::takenData, 0u);
        m.w32(obj + Rbf::putData, 0u);
        m.w32(obj + Rbf::free, m.r32(obj + Rbf::size));
    }
    unlock(kSjNest, kSjResult, kSjSaved);
    return obj;
}

// f_7E68 (SJUNI_Create, under the SJ lock): the first free SJUNI over a node pool of `bytes` (16 per node), reset
// (f_81D0: the nodes chained into the free list, the lines empty); 0 when all 64 are taken
uint32_t uniCreate(uint32_t merge, uint32_t pool, uint32_t bytes)
{
    lock(kSjNest, kSjResult, kSjSaved);
    uint32_t obj = 0u;
    for (uint32_t i = 0; i < L::kUni.count && obj == 0u; ++i)
        if (const uint32_t o = at(L::kUni.offset) + i * L::kUni.stride; m.rs8(o + Uni::valid) == 0u)
            obj = o;
    if (obj != 0u)
    {
        m.w8(obj + Uni::valid, 1u);
        m.w32(obj + Uni::vtable, at(L::kUniVtable));
        m.w8(obj + Uni::merge, merge);
        m.w32(obj + L::Uni::name, at(L::kUniName));
        m.w32(obj + Uni::pool, pool);
        m.w32(obj + Uni::nodes, u32((s32(bytes) >= 0 ? s32(bytes) : s32(bytes + 15u)) >> 4));
        m.w32(obj + Uni::errorCallback, at(L::kUniErrorCallback));
        m.w32(obj + Uni::errorArg, obj);
        m.w32(obj + Uni::freeNodes, pool);
        uint32_t i = 0u;
        for (; s32(i) < s32(m.r32(obj + Uni::nodes) - 1u); ++i)
        {
            const uint32_t node = pool + i * 16u;
            m.w32(node + UniNode::next, pool + (i + 1u) * 16u);
            m.w32(node + UniNode::addr, 0u);
            m.w32(node + UniNode::len, 0u);
        }
        const uint32_t last = pool + i * 16u;
        m.w32(last + UniNode::next, 0u);
        m.w32(last + UniNode::addr, 0u);
        m.w32(last + UniNode::len, 0u);
        for (uint32_t line = 0; line < 4u; ++line)
            m.w32(obj + Uni::lines + line * 4u, 0u);
    }
    unlock(kSjNest, kSjResult, kSjSaved);
    return obj;
}

// a ring's Destroy through its vtable (+0x0C): SJRBF f_6CD4 or SJUNI f_7F88 (under the SJ lock: cleared; a null or
// freed ring makes the guest print and spin: declined)
void ringDestroy(uint32_t ring)
{
    const uint32_t fn = target(ring, kVtDestroy);
    if (fn != kRbfDestroy && fn != kUniDestroy)
        decline("Destroy target", fn);
    lock(kSjNest, kSjResult, kSjSaved);
    if (fn == kRbfDestroy)
    {
        if (m.r32(ring + Rbf::valid) == 0u)
            decline("SJRBF_Destroy on a freed ring (f_6A88 spins)");
        fillGuest(ring, 0u, L::kRbf.stride);
        m.w32(ring + Rbf::valid, 0u);
    }
    else
    {
        if (m.rs8(ring + Uni::valid) == 0u)
            decline("SJUNI_Destroy on a freed ring (f_7D28 spins)");
        fillGuest(ring, 0u, L::kUni.stride);
        m.w8(ring + Uni::valid, 0u);
    }
    unlock(kSjNest, kSjResult, kSjSaved);
}

