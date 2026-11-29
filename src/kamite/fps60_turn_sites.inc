// Generated Oct 31 (session script tt.py over SLUS_215.03): the calls of cGameObj_SetTgtTurn (0x2A7498) whose f12 is
// a product with the caller's +0x5A8 (lwc1 0x5A8 then mul.s f12 with it within 10 instructions). frame_patches.cpp
// tgtTurnRate. Nov 6 (census of all 214 callers, T1's Elvis case): + 12 the window missed, the rate loaded further back
// or in the delay slot of the branch into an else block (0x216678, 0x218A48, 0x2194A4, 0x22B588, 0x22B690, 0x22DB30,
// 0x22E1EC, 0x22E984, 0x22EC14, 0x22EFF4, 0x22F99C, 0x244A60). Sorted (binary_search).
constexpr uint32_t kTgtTurnRateSites[] = {
    guestAddress(0x2119E0u), guestAddress(0x212584u), guestAddress(0x213428u), guestAddress(0x213B34u), guestAddress(0x21416Cu), guestAddress(0x214C1Cu), guestAddress(0x21527Cu), guestAddress(0x215E00u), guestAddress(0x215EB4u), guestAddress(0x216164u),
    guestAddress(0x2163ACu), guestAddress(0x216678u), guestAddress(0x216838u), guestAddress(0x21691Cu), guestAddress(0x2176FCu), guestAddress(0x2178B8u), guestAddress(0x21828Cu), guestAddress(0x2186E0u), guestAddress(0x218704u), guestAddress(0x218A24u),
    guestAddress(0x218A48u), guestAddress(0x219480u), guestAddress(0x2194A4u), guestAddress(0x2195E0u), guestAddress(0x219800u), guestAddress(0x219938u), guestAddress(0x219AE0u), guestAddress(0x219DC4u), guestAddress(0x21A4A4u), guestAddress(0x222E2Cu),
    guestAddress(0x2230ACu), guestAddress(0x22329Cu), guestAddress(0x223580u), guestAddress(0x223A98u), guestAddress(0x223FE0u), guestAddress(0x22432Cu), guestAddress(0x2245E4u), guestAddress(0x2246BCu), guestAddress(0x224C4Cu), guestAddress(0x224E10u),
    guestAddress(0x225214u), guestAddress(0x225554u), guestAddress(0x2259B4u), guestAddress(0x225A78u), guestAddress(0x225CA4u), guestAddress(0x22604Cu), guestAddress(0x226394u), guestAddress(0x2265D8u), guestAddress(0x2268F0u), guestAddress(0x22779Cu),
    guestAddress(0x227838u), guestAddress(0x227B14u), guestAddress(0x227ED4u), guestAddress(0x228148u), guestAddress(0x22842Cu), guestAddress(0x228598u), guestAddress(0x228B88u), guestAddress(0x228D68u), guestAddress(0x228FE4u), guestAddress(0x2291B8u),
    guestAddress(0x2293E8u), guestAddress(0x229670u), guestAddress(0x229C6Cu), guestAddress(0x229DE4u), guestAddress(0x229F20u), guestAddress(0x22A2FCu), guestAddress(0x22AE74u), guestAddress(0x22B458u), guestAddress(0x22B588u), guestAddress(0x22B690u),
    guestAddress(0x22B93Cu), guestAddress(0x22BAB4u), guestAddress(0x22BB64u), guestAddress(0x22BEF4u), guestAddress(0x22C018u), guestAddress(0x22C10Cu), guestAddress(0x22C2F0u), guestAddress(0x22C57Cu), guestAddress(0x22C68Cu), guestAddress(0x22C74Cu),
    guestAddress(0x22CD58u), guestAddress(0x22CE64u), guestAddress(0x22CF30u), guestAddress(0x22DA8Cu), guestAddress(0x22DB0Cu), guestAddress(0x22DB30u), guestAddress(0x22DD5Cu), guestAddress(0x22DE80u), guestAddress(0x22E144u), guestAddress(0x22E1C8u),
    guestAddress(0x22E1ECu), guestAddress(0x22E7D4u), guestAddress(0x22E960u), guestAddress(0x22E984u), guestAddress(0x22EB64u), guestAddress(0x22EC14u), guestAddress(0x22EC44u), guestAddress(0x22EE94u), guestAddress(0x22EFF4u), guestAddress(0x22F140u),
    guestAddress(0x22F358u), guestAddress(0x22F7ECu), guestAddress(0x22F978u), guestAddress(0x22F99Cu), guestAddress(0x22FA74u), guestAddress(0x231058u), guestAddress(0x231094u), guestAddress(0x231404u), guestAddress(0x231548u), guestAddress(0x231814u),
    guestAddress(0x233CB8u), guestAddress(0x234254u), guestAddress(0x23446Cu), guestAddress(0x234594u), guestAddress(0x2346E4u), guestAddress(0x2347E4u), guestAddress(0x2348D0u), guestAddress(0x234BACu), guestAddress(0x23575Cu), guestAddress(0x239C2Cu),
    guestAddress(0x239F68u), guestAddress(0x23B338u), guestAddress(0x23B8E4u), guestAddress(0x23C3A0u), guestAddress(0x23C49Cu), guestAddress(0x23C560u), guestAddress(0x23D190u), guestAddress(0x23D28Cu), guestAddress(0x23D350u), guestAddress(0x23DBC8u),
    guestAddress(0x23ED9Cu), guestAddress(0x242294u), guestAddress(0x242448u), guestAddress(0x2425C0u), guestAddress(0x242CA0u), guestAddress(0x243108u), guestAddress(0x2431D4u), guestAddress(0x2434D8u), guestAddress(0x243604u), guestAddress(0x2436F4u),
    guestAddress(0x2437B4u), guestAddress(0x2438D0u), guestAddress(0x243A70u), guestAddress(0x243B58u), guestAddress(0x243C14u), guestAddress(0x243D1Cu), guestAddress(0x243E10u), guestAddress(0x243ED0u), guestAddress(0x244058u), guestAddress(0x244124u),
    guestAddress(0x244308u), guestAddress(0x244854u), guestAddress(0x244A60u), guestAddress(0x245774u), guestAddress(0x245B00u), guestAddress(0x245D78u), guestAddress(0x24617Cu), guestAddress(0x246300u), guestAddress(0x246470u), guestAddress(0x24813Cu),
    guestAddress(0x2484ACu), guestAddress(0x2486BCu), guestAddress(0x248A64u), guestAddress(0x248C74u), guestAddress(0x248E94u), guestAddress(0x24B558u), guestAddress(0x24CCBCu), guestAddress(0x24D9F0u), guestAddress(0x24E25Cu), guestAddress(0x24EFC4u),
    guestAddress(0x24F4F0u), guestAddress(0x2549F0u), guestAddress(0x2555BCu), guestAddress(0x255E64u), guestAddress(0x25621Cu), guestAddress(0x256594u), guestAddress(0x25914Cu), guestAddress(0x2594E0u), guestAddress(0x25A28Cu), guestAddress(0x277900u),
    guestAddress(0x2779B8u), guestAddress(0x277BB8u), guestAddress(0x278B34u), guestAddress(0x278FB0u), guestAddress(0x279124u), guestAddress(0x286238u), guestAddress(0x28635Cu), guestAddress(0x2863FCu), guestAddress(0x286518u), guestAddress(0x2865ACu),
    guestAddress(0x287BB4u), guestAddress(0x288754u), guestAddress(0x28A888u), guestAddress(0x28E4C0u)
};
// Objects that turn with f12 = cEmManage_GetSpeedRate (0.5 at 60, like the enemies' rate) x a step (Nov 6): the bullets
// cOmbe (func_001B93E8: the homing subtypes 0x1 / 0xB / 0x1C and 0x1B9814's; Elvis' ring of fire) and func_001CD9C0 /
// func_001CE068 (+0x67C x the rate). Not in cEmManage's list: no gate.
constexpr uint32_t kTgtTurnObjectSites[] = {guestAddress(0x1B9814u), guestAddress(0x1B99A4u), guestAddress(0x1B9B60u), guestAddress(0x1BA1A8u), guestAddress(0x1CDCA8u), guestAddress(0x1CE2F8u)};
