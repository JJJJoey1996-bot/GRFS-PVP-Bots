#pragma once

#include <cstdint>

namespace Game {

/// Verified RVAs inside AICLASS_PC_F.dll (v1.8, preferred image base 0x10000000).
namespace AiRva {
    inline constexpr uintptr_t kAiNetworkManagerPtr       = 0x770FFC;
    inline constexpr uintptr_t kProjectileManagerPtr    = 0x77100C;
    inline constexpr uintptr_t kAiSpawningPosManagerPtr = 0x771014;
    inline constexpr uintptr_t kDeployLocMgrPtr         = 0x771018; // Deployment location markers for cMenuRespawn / TacMap
    inline constexpr uintptr_t kAiTeamMateManagerPtr    = 0x77101C;
    inline constexpr uintptr_t kAdversarialManagerPtr   = 0x771034;
    inline constexpr uintptr_t kNonMissionTriggerCount  = 0x770DAC; // uint32_t count of active AI_NonMissionAreaKillTrigger*
    inline constexpr uintptr_t kFactionManagerPtr       = 0x7710A8;
    inline constexpr uintptr_t kInputManagerPtr         = 0x7710D0;
    inline constexpr uintptr_t kNetRulesManagerPtr      = 0x7710EC;
    inline constexpr uintptr_t kNmeManagerPtr           = 0x7710F4;
    inline constexpr uintptr_t kScoreboardManagerPtr    = 0x771118;
    inline constexpr uintptr_t kEntityManagerPtr        = 0x7711E8;
    inline constexpr uintptr_t kIntelElementFamilyPtr   = 0x771258;
    inline constexpr uintptr_t kMenusSingletonPtr       = 0x7712C0; // Menus root ptr (verified in AICLASS_PC_F.dll)
    inline constexpr uintptr_t kAiApiTablePtr           = 0x75CC04;
    inline constexpr uintptr_t kYetiEnginePtr           = 0x76DD34;
    inline constexpr uintptr_t kNetPlayerBankIdx        = 0x728E1C;
    inline constexpr uintptr_t kWeaponBankIdxByte       = 0x728E10;
    inline constexpr uintptr_t kStaticWeaponTable       = 0x7288D0; // 7 categories x 16 uint32_t weapon elem IDs (stride 0x40)
    inline constexpr uintptr_t kDefaultLoadoutTablePtr  = 0x771000;
    inline constexpr uintptr_t kSingleton7710FC         = 0x7710FC;
    inline constexpr uintptr_t kCoverManagerPtr         = 0x7713A4; // Singleton<cCoverManager>::s_Singleton (0x10625FF5 / 0x10558158)
    inline constexpr uintptr_t kSensorGrenadeVtableRva  = 0x69E428; // Sensor grenade pulse entity
    inline constexpr uintptr_t kIntelHandleMsg5B        = 0x298E30; // void __usercall(eax=IntelElement*, edx=const uint8_t* msg7), ret

    inline constexpr uintptr_t kPlayerVtableRva         = 0x67F6F8;
    inline constexpr uintptr_t kPlayerVf18SlotOff       = 0x48;    // vf[18]
    inline constexpr uintptr_t kPlayerVf18              = 0x1C18A0;
    inline constexpr uintptr_t kPlayerVf19SlotOff       = 0x4C;    // vf[19]
    inline constexpr uintptr_t kPlayerVf19              = 0x1C42D0; // AI_EntityPlayer::UpdateRemote
    inline constexpr uintptr_t kPlayerPostNetSerializeSlotOff = 0x94; // vt[+0x94]
    inline constexpr uintptr_t kPlayerPostNetSerialize  = 0x149670; // AI_EntityHuman::OnPostNetSerialize
    inline constexpr uintptr_t kPlayerCcUpdateSlotOff   = 0x3EC;    // vt[+0x3EC]
    inline constexpr uintptr_t kPlayerCcUpdate          = 0x1546C0; // AI_EntityHuman::UpdateCharacterController
    inline constexpr uintptr_t kPlayerActionSyncSlotOff = 0x408;    // vt[+0x408]
    inline constexpr uintptr_t kPlayerActionSync        = 0x1D3540; // AI_EntityPlayer::SyncActions -> 0x1014FB60
    inline constexpr uintptr_t kMarkNetVarDirty         = 0x19FC10; // void __usercall(eax=NetVar*)
    inline constexpr uintptr_t kHumanUpdateLocal        = 0x150FB0; // void __thiscall(AI_EntityHuman*)
    inline constexpr uintptr_t kPlayerUpdateSensorOutline = 0x1D2EA0; // void __usercall(esi=AI_EntityPlayer*), 0 stack args, ret
    inline constexpr uintptr_t kPlayerSub2A78Update     = 0x298610; // void __usercall(eax=ent+0x2A78, float dt), ret 0x4
    inline constexpr uintptr_t kPlayerSub247CUpdate     = 0x286360; // void __usercall(eax=ent+0x247C, float dt), ret 0x4
    inline constexpr uintptr_t kPlayerGetPosOff         = 0x070;   // +0x0041C0: float* __thiscall(float* out3, u32 zero)
    inline constexpr uintptr_t kPlayerGetDirOff         = 0x078;   // +0x0041F0: float* __thiscall(float* out3, u32 zero)
    inline constexpr uintptr_t kPlayerGetActiveWeaponOff= 0x0F8;   // +0x15D640: void* __thiscall()
    inline constexpr uintptr_t kPlayerGetBonePosOff     = 0x110;   // +0x15C7A0: void __thiscall(float* out3, u32 boneId)
    inline constexpr uintptr_t kPlayerVisUpdateOff      = 0x15C;   // vt[+0x15C]: void __thiscall()
    inline constexpr uintptr_t kPlayerStopMoveOff       = 0x1F4;   // +0x157170: void __thiscall()
    inline constexpr uintptr_t kPlayerSetMoveDirOff     = 0x1FC;   // +0x157180: void __thiscall(const float* dir3, float speed01, u32 bFlag)
    inline constexpr uintptr_t kPlayerMovePostOff       = 0x200;   // vt[+0x200]: void __thiscall()
    inline constexpr uintptr_t kPlayerSetAimEntityOff   = 0x214;   // +0x158E40: u8 __thiscall(u32 handle, u32 boneId, float speed, u32 flags)
    inline constexpr uintptr_t kPlayerSetAimPosOff      = 0x21C;   // +0x158550: u8 __thiscall(float x, float y, float z, float speed, u32 flags)
    inline constexpr uintptr_t kPlayerSetAimAnglesOff   = 0x220;   // +0x158110: void __thiscall(float yaw, float pitch, u32 flags)
    inline constexpr uintptr_t kPlayerSetAimModeOff     = 0x248;   // +0x1C3F00: void __thiscall(u32 aimMode) (0=hip, 1=ADS, 2=irons)
    inline constexpr uintptr_t kPlayerGetGrenadeHandleOff = 0x298; // vt[+0x298]: uint16_t* __thiscall(uint16_t* outHandle)
    inline constexpr uintptr_t kPlayerSetMoveParamsOff  = 0x2B4;   // +0x15C730: void __thiscall(float speed01, float yawRad, float f528, float f52c, u32 b530)
    inline constexpr uintptr_t kHumanStopConflictingActions = 0x07F0E0; // void __usercall(eax=AI_EntityHuman*), ret
    inline constexpr uintptr_t kPlayerWeaponSwapWrapper = 0x159500;// void __usercall(eax=ent, u32 bUseH, u32 h, u32 bFlag) [ret 0xC]
    inline constexpr uintptr_t kPlayerGetThrowMode      = 0x15D700;// uint32_t __usercall(eax=ent), ret
    inline constexpr uintptr_t kPlayerStartReload       = 0x16B3E0;// void* __stdcall(void* entity) -> starts Action 0x09 (Reload)
    inline constexpr uintptr_t kPlayerStartWeaponSwap0B = 0x16BAD0;// void* __stdcall(void* entity) -> starts Action 0x0B (WeaponSwap)
    inline constexpr uintptr_t kPlayerStartGadgetPrep49 = 0x16C5B0;// void* __stdcall(void* entity) -> starts Action 0x49 (GadgetPrep)
    inline constexpr uintptr_t kPlayerStartGadgetDeploy4A = 0x16C700;// void* __stdcall(void* entity) -> starts Action 0x4A (GadgetDeploy)
    inline constexpr uintptr_t kPlayerStartMelee53      = 0x182F40;// void* __stdcall(void* entity) -> starts Action 0x53 (Melee)
    inline constexpr uintptr_t kAct12ConfigureThrow     = 0x39A8D0;// void __usercall(eax=act12, ecx=grenType, u16 handle) [ret 0x4]
    inline constexpr uintptr_t kPlayerStartThrowGrenade12 = 0x39C5F0;// void* __stdcall(void* entity) -> starts Action 0x12 (ThrowGrenade)
    inline constexpr uintptr_t kThrownEntityVtableRva   = 0x694E50;// AI_EntityThrown (type_id 16/17/26)
    inline constexpr uintptr_t kPlayerUpdateLocomotion  = 0x162410; // void __stdcall(void* entity) -> cPlayerLocomotionCtrl::vt[+0x20]
    inline constexpr uintptr_t kPlayerSetCrouch         = 0x156DD0; // void __thiscall(bool enable, u32 a, bool checkLocal) [ret 0xC]
    inline constexpr uintptr_t kPlayerSyncPostureBits   = 0x15CB50; // void __usercall(eax=AI_EntityHuman*), 0 stack args, ret
    // v0.16: Native AI_EntityHuman cover entry/exit/alignment/posture methods
    inline constexpr uintptr_t kHumanSetCoverPosture    = 0x156AF0; // void __thiscall(void* ent, u32 enable, u32 checkLocal) [ret 0x8]
    inline constexpr uintptr_t kHumanEnterCover         = 0x15C280; // void __thiscall(void* ent, const float* coverNormal3, u32 bFacingRight, u32 coverHeightEnum) [ret 0xC]
    inline constexpr uintptr_t kHumanLeaveCover         = 0x15C340; // void __thiscall(void* ent) [ret]
    inline constexpr uintptr_t kHumanSetCurrentCoverHt  = 0x15C650; // void __usercall(eax=ent*, edi=coverHeightEnum, stack u32 bFacingRight) [ret 0x4]
    inline constexpr uintptr_t kHumanAlignToCoverNormal = 0x1613D0; // void __usercall(eax=ent*), 0 stack args, ret
    inline constexpr uintptr_t kPlayerStartCoverAction87= 0x3952F0; // void* __stdcall(void* ent), ret 0x4 (activates pool[60] Action 0x87)
    inline constexpr uintptr_t kPlayerStopCoverAction87 = 0x1E4220; // void* __usercall(eax=void* ent), 0 stack args, ret
    inline constexpr uintptr_t kPlayerStartCoverAction22= 0x3951F0; // void* __stdcall(void* ent), ret 0x4 (called at 0x103852C5)
    inline constexpr uintptr_t kPlayerStartCoverAction23= 0x3950F0; // void* __stdcall(void* ent), ret 0x4 (called at 0x103852D2)
    inline constexpr uintptr_t kPlayerStartCoverAction3A= 0x395670; // void* __stdcall(void* ent), ret 0x4 (called at 0x103916F8)
    inline constexpr uintptr_t kPlayerStartCoverAction3D= 0x3953F0; // void* __stdcall(void* ent), ret 0x4 (called at 0x1038BAD2)
    inline constexpr uintptr_t kPlayerStartCoverActionA0= 0x395570; // void* __stdcall(void* ent), ret 0x4 (called at 0x1038F26A)
    inline constexpr uintptr_t kAct23SetAnimId             = 0x37D7A0; // void __usercall(eax=act23, ecx=animId), ret
    inline constexpr uintptr_t kAct23SetCoverFlags         = 0x1E18E0; // void __usercall(eax=act23, cx=target68C), ret
    inline constexpr uintptr_t kAct23SetTargetPos          = 0x37D950; // void __thiscall(void* act23, float x, float y, float z), ret 0xC
    inline constexpr uintptr_t kAct23SetTargetDir          = 0x37D7E0; // void __thiscall(void* act23, float dx, float dy, float dz), ret 0xC
    inline constexpr uintptr_t kCoverSwapFastEntryGestures = 0x76D3F0; // uint32_t[3] l_CoverSwapFastEntryGesture
    inline constexpr uintptr_t kCoverFastEntryGestures     = 0x76D3FC; // uint32_t[9] l_CoverFastEntryGesture
    inline constexpr uintptr_t kCoverEntryGestures         = 0x76D420; // uint32_t[3] l_CoverEntryGesture
    inline constexpr uintptr_t kPlayerLoadoutSlotOff    = 0x3B0;   // vt[+0x3B0], slot +0x67FAA8
    inline constexpr uintptr_t kPlayerPrepareLoadout    = 0x1D1420; // uint8_t __thiscall(this)

    inline constexpr uintptr_t kWeaponGetMaxAmmoOff     = 0x084;   // u16 __thiscall(u32 zero)
    inline constexpr uintptr_t kWeaponTriggerOff        = 0x090;   // +0x10C790: u8 __thiscall(u32 pullTrigger, const void* fireParams)
    inline constexpr uintptr_t kWeaponSpawnBulletOff    = 0x094;   // +0x10FFC0: void __thiscall(void* wpn) -> AI_ProjectileManager::SpawnBullet
    inline constexpr uintptr_t kNetPlayerVtableRva      = 0x6815E8;
    inline constexpr uintptr_t kNetPlayerVf18SlotOff    = 0x48;    // vf[18]
    inline constexpr uintptr_t kNetPlayerVf18           = 0x1F1310;
    inline constexpr uintptr_t kAiNetMgrVtable          = 0x63EB38;
    inline constexpr uintptr_t kAiNetTickSlotOff        = 0x38;    // vf[14]
    inline constexpr uintptr_t kAiNetTick               = 0x03C3A0;
    inline constexpr uintptr_t kNativePickPvpSpawnPos   = 0x052C90; // void* __cdecl(void* optSquadLeaderOrNull, uint32_t team)
    inline constexpr uintptr_t kDamageStateVtableRva    = 0x6C0C68;
    inline constexpr uintptr_t kDamageStateOnDmgOff     = 0x44;    // slot +0x6C0CAC
    inline constexpr uintptr_t kDamageStateOnDamage     = 0x39D820;
    inline constexpr uintptr_t kNetRulesOnPlayerJoined  = 0x093020;
    inline constexpr uintptr_t kGetPlayerNameRetRva     = 0x0925B7; // return addr after ApiTable[+0x308C] in 0x100925A0
    inline constexpr uintptr_t kScoreboardAddPlayer     = 0x0B7460;
    inline constexpr uintptr_t kScoreboardSyncToUi      = 0x0B7460; // __stdcall(scoreMgr, peerId)
    inline constexpr uintptr_t kEnablePingHostKicker         = 0x72690C; // uint32_t in .data (0 disables 0x1008DF30 PingHostKicker)
    inline constexpr uintptr_t kMaxIdleTime                  = 0x7268E0; // uint32_t in .data (0 disables Adversarial AutoKick)
    inline constexpr uintptr_t kInitialEmptyTeamAllowedTime  = 0x716B64; // uint32_t seconds (default 5; raised to 120s while Bots deploy to prevent instant empty-team forfeit)

    // v0.15: GAO unspawn/destroy & Entity handle lookup
    inline constexpr uintptr_t kLookupEntityByHandlePtr = 0x059D10; // void* __cdecl(const uint16_t* pHandle)
    inline constexpr uintptr_t kDestroyGao              = 0x09E610; // void __usercall(esi=void* pGao), 0 stack args, ret
    inline constexpr uintptr_t kReleaseGaoHandleByPtr   = 0x09E710; // void __usercall(eax=cGaoHandleMgr*, stack void* pGao) ret 4

    // v0.15: Character appearance banks & runtime spec tables
    inline constexpr uintptr_t kCharacterHeadsBankByte        = 0x728E48; // u8, BanksIndex\CharacterHeads
    inline constexpr uintptr_t kCharacterPacksBankByte        = 0x728E4C; // u8, BanksIndex\CharacterPacks
    inline constexpr uintptr_t kCharacterHeadSpecTablePtr     = 0x7712E0; // st_CharacterHeadSpec*
    inline constexpr uintptr_t kCharacterHeadVariantTablePtr  = 0x7712E4; // st_CharacterHeadVariantSpec*
    inline constexpr uintptr_t kCharacterBodySpecTablePtr     = 0x7712E8; // st_CharacterBodySpec*

    // v0.15: Dropped weapon vtables (AI_EntityPickUpWeapon / AI_NetDroppedWeapon)
    inline constexpr uintptr_t kDroppedWeaponBaseVtable       = 0x695E68;
    inline constexpr uintptr_t kDroppedWeaponNetVtable1       = 0x696080;
    inline constexpr uintptr_t kDroppedWeaponNetVtable2       = 0x696298;
    inline constexpr uintptr_t kDroppedWeaponNetVtable3       = 0x6964B0;

    // v0.21 / v0.22: RB NavProfile, Conflict Objective Entities & Native Terminal Interaction
    inline constexpr uintptr_t kNavPathInitProfile            = 0x2B20E0; // void __usercall(eax=params5F0, ecx=profileId) ret 0
    inline constexpr uintptr_t kPlayerSetUsableObjHandle      = 0x1D9990; // void __usercall(eax=ent, ecx=const u16* pHandle) ret 0
    inline constexpr uintptr_t kPlayerStartUseObjAction46     = 0x39A730; // void* __stdcall(void* ent) ret 4
    inline constexpr uintptr_t kPlayerStopUseObjAction46      = 0x399830; // void* __usercall(eax=ent) ret 0
    inline constexpr uintptr_t kUseObjActionSetTarget         = 0x4D1B20; // void __usercall(eax=act46, ecx=const u16* pHandle) ret 0
    inline constexpr uintptr_t kUsableObjSendComplete37       = 0x39A830; // void* __stdcall(void* usableObj) ret 4
    inline constexpr uintptr_t kUsableObjFindObjective        = 0x497F70; // void* __stdcall(void* usableObj, void* playerEnt) ret 8
    inline constexpr uintptr_t kUsableObjCommitUseCompleted   = 0x497720; // void __stdcall(void* usableObj, void* netPlayer) ret 8
    inline constexpr uintptr_t kGameModeOnObjectiveHacked     = 0x057740; // void __stdcall(void* objEnt, void* netPlayer) ret 8
    inline constexpr uintptr_t kNetVarU16Set                  = 0x173E80; // void __usercall(eax=netVarPtr, stack const u16* pVal) ret 4
    inline constexpr uintptr_t kObjectiveBaseVtableRva        = 0x687118; // AI_EntityObjectiveBase
    inline constexpr uintptr_t kGameTypeObjVtableRva          = 0x6D7200; // AI_EntityGameTypeObject / AI_UsableObject
    inline constexpr uintptr_t kGameModeConflictVtable        = 0x6DF9E8; // cGameModeConflict

    // v0.24: Native NavMesh Crossing (Vault Action 0x10 & JumpDown/Cross Action 0x11)
    inline constexpr uintptr_t kComputeCrossingFromNav   = 0x198A60; // void __usercall(eax=outType*, edi=outSteepleId*, esi=outEndPos3*, stack[0x5C])
    inline constexpr uintptr_t kPlayerStartVaultAct10    = 0x376EB0; // void* __stdcall(void* ent) ret 4
    inline constexpr uintptr_t kPlayerStartCrossAct11    = 0x377030; // void* __stdcall(void* ent) ret 4
    inline constexpr uintptr_t kActSetCrossSubAnim       = 0x4C57B0; // void __usercall(eax=act, cx=subAnim) ret 0
    inline constexpr uintptr_t kActSetCrossEndPos        = 0x4CBBE0; // void __thiscall(void* act, float x, float y, float z) ret 0xC
    inline constexpr uintptr_t kAct11SetAnchor           = 0x36CD40; // void __thiscall(void* act, float x, float y, float z) ret 0xC
    inline constexpr uintptr_t kAct11SetDir              = 0x36CDE0; // void __thiscall(void* act, float x, float y, float z) ret 0xC
    inline constexpr uintptr_t kAct10SetAnchor           = 0x36CFE0; // void __thiscall(void* act, float x, float y, float z) ret 0xC
    inline constexpr uintptr_t kAct10SetDir              = 0x36D080; // void __thiscall(void* act, float x, float y, float z) ret 0xC
    inline constexpr uintptr_t kActionCrossingVtableRva  = 0x6719B0; // cActionCrossing (Action 0x11)
    inline constexpr uintptr_t kActionVaultVtableRva     = 0x672348; // cActionVault (Action 0x10)
    inline constexpr uintptr_t kActionLadderVtableRva    = 0x6762C0; // cActionUseLadder (Action 0x2D, ent+0x3990)

    // v0.25: Native NavMesh Ladder Climbing (Action 0x2D, cActionUseLadder at ent+0x3990)
    inline constexpr uintptr_t kFindNearestLadder        = 0x36DF70; // void* __cdecl(float x, float y, float z, uint32_t* outIsTop)
    inline constexpr uintptr_t kLadderRefResolve         = 0x36E0B0; // void* __thiscall(void* ladderRef) -> AI_Ladder*
    inline constexpr uintptr_t kPlayerStartLadderAct2D   = 0x376D30; // void* __stdcall(void* ent) ret 4
    inline constexpr uintptr_t kLadderComputeStartPos    = 0x4875C0; // float* __usercall(edi=AI_Ladder*, esi=float outPos3[3], stack u32 isTop) ret 4
    inline constexpr uintptr_t kAct2DSetStartPos         = 0x36CE80; // void __thiscall(void* act2D, float x, float y, float z) ret 0xC
    inline constexpr uintptr_t kAct2DSetDir              = 0x36CF10; // void __thiscall(void* act2D, float dx, float dy, float dz) ret 0xC
    inline constexpr uintptr_t kAct2DSetNumRungs         = 0x36CFA0; // void __usercall(eax=act2D, cl=uint8_t numRungs) ret 0
    inline constexpr uintptr_t kPlayerSetLadderGaoKey    = 0x02FA00; // void __usercall(ecx=ent+0x2078, eax=const uint32_t* pKey) ret 0

    // Native health kill & non-mission / spawn-protection kill zones (verified in AICLASS_PC_F.dll)
    inline constexpr uintptr_t kHealthCompTakeDamage       = 0x00A100; // void __usercall(esi = ent+0x124, stack float dmg) ret 4 (dmg=-1.0f kills)
    inline constexpr uintptr_t kIsPosInNonMissionKillZone  = 0x0F7B10; // uint8_t __usercall(ebx = const float* pos3, stack uint32_t team) cdecl
    inline constexpr uintptr_t kQueueEvent0xB2OutOfArea    = 0x0F8540; // void* __usercall(eax = AI_EntityPlayer*) ret 0
    inline constexpr uintptr_t kOutOfAreaKillTimerFloat    = 0x7240F0; // float Adversarial\SpawnCamping\OutOfAreaKillTimer (default 10.0f)
    inline constexpr uintptr_t kSpawnGroupSetActive        = 0x26A780; // void __thiscall(void* grp, uint32_t bActive) ret 4
} // namespace AiRva

/// AI_EntityPlayer offsets
namespace PlayerOff {
    inline constexpr uintptr_t kTeam             = 0x88;   // uint32_t, read by GetTeam (vt+0xBC)
    inline constexpr uintptr_t kDeltaTime           = 0x74;   // float
    inline constexpr uintptr_t kHealthCompOffset = 0x124;  // embedded cHealthComponent (+0x4C flags, +0x54 curHp)
    inline constexpr uintptr_t kHealth1          = 0x16C;
    inline constexpr uintptr_t kHealthFlags      = 0x170;  // uint16_t (cHealthComponent+0x4C: bit 1=ALIVE, bit 2=INVINCIBLE)
    inline constexpr uintptr_t kHealth2          = 0x178;  // float, live current HP (cHealthComponent+0x54)
    inline constexpr uintptr_t kHealth3          = 0x17C;  // float, max/base HP (cHealthComponent+0x58)
    inline constexpr uintptr_t kAllegiance          = 0x1C4;  // uint8_t: 0=self, 1=ally, 2=enemy
    inline constexpr uintptr_t kDetectedFlag        = 0x1C5;  // uint8_t, checked by vt[+0x15C] at 0x101C1734
    inline constexpr uintptr_t kMoveCapabilityFlags   = 0x210;  // uint32_t: bit 0x200000 checked by SetMoveDirection
    inline constexpr uintptr_t kCharCtrlFlags         = 0x384;  // uint32_t (bit0=remote/kinematic lock, bit5=ch23 frozen, bit6=physics active)
    inline constexpr uintptr_t kCharCtrlSlot          = 0x38C;  // uint8_t  (CharacterController slot index)
    inline constexpr uintptr_t kCoverLocoModeByte     = 0x392;  // uint8_t  (bit 0=Free, bit 1=InCover)
    inline constexpr uintptr_t kRootMotionWeight      = 0x41C;  // float[3] (1,1,1 during Action 0x86 walk)
    inline constexpr uintptr_t kMoveVelOverride       = 0x428;  // float[3]
    inline constexpr uintptr_t kDesiredFacingYaw      = 0x440;  // float (rad)
    inline constexpr uintptr_t kDesiredFacingEnable   = 0x444;  // uint8_t
    inline constexpr uintptr_t kAimParamsBase         = 0x450;  // float[4]
    inline constexpr uintptr_t kMoveSpeed01           = 0x520;  // float [0..1]
    inline constexpr uintptr_t kMoveYawRad            = 0x534;  // float (rad)
    inline constexpr uintptr_t kLocomotionCtrlPtr     = 0x53C;  // void*
    inline constexpr uintptr_t kCoverFlagsCurr        = 0x67C;  // uint16_t (NetVar at +0x670: bit0=InCover, bit1=Right, bit2=Low, bit3=High)
    inline constexpr uintptr_t kCoverFlagsTarget      = 0x68C;  // uint16_t (NetVar at +0x680)
    inline constexpr uintptr_t kCoverNormalVec        = 0x69C;  // float[3] (NetVar at +0x690: outward wall normal)
    inline constexpr uintptr_t kActionPoolCount       = 0x1FD4; // uint32_t
    inline constexpr uintptr_t kActiveActionCount     = 0x1FE4; // uint32_t
    inline constexpr uintptr_t kActiveActionVecData   = 0x1FEC; // uintptr_t* (array of active Action*)
    // Posture mask bits (kPostureCapMask / kPostureDesiredMask -> vt[+0x3F8] jump table 0x1015E900):
    //   0x01=Walk(FreeBaseMove), 0x02=Crouch, 0x08=SafeZoneJog, 0x100=ADS, 0x400=Crouch/CoverADS,
    //   0x800=Prone, 0x4000=Rush(cActionPlayerRush), 0x8000=CoverSwap(cActionCoverSwap)
    inline constexpr uintptr_t kPostureCapMask        = 0x2230; // uint32_t (bit 0x100 = ADS, bit 0x02 = Crouch)
    inline constexpr uintptr_t kPostureCapMask2       = 0x2234; // uint32_t (low cover pose bits: 0x01=Idle, 0x20=BlindFire, 0x100=AdsPeek)
    inline constexpr uintptr_t kPostureCapMask3       = 0x2238; // uint32_t (high cover pose bits: 0x01=Idle, 0x100=BlindFire, 0x1000=AdsPeek)
    inline constexpr uintptr_t kPostureDesiredMask    = 0x2258; // uint32_t (0x01/0x02/0x100/0x400/0x800/0x4000/0x8000)
    inline constexpr uintptr_t kPostureDesiredMask2   = 0x225C; // uint32_t (low cover sub-state mask)
    inline constexpr uintptr_t kPostureDesiredMask3   = 0x2260; // uint32_t (high cover sub-state mask)
    inline constexpr uintptr_t kPostureAppliedMask    = 0x226C; // uint32_t (synced shadow mask)
    inline constexpr uintptr_t kPostureAppliedMask2   = 0x2270; // uint32_t (synced low cover shadow mask)
    inline constexpr uintptr_t kPostureAppliedMask3   = 0x2274; // uint32_t (synced high cover shadow mask)
    inline constexpr uintptr_t kPostureState2280       = 0x2280; // uint8_t
    inline constexpr uintptr_t kPostureLockByte       = 0x2281; // uint8_t
    inline constexpr uintptr_t kCoverHeightByte2299    = 0x2299; // uint8_t (written at 0x1015CFB5, passed to SetCurrentCoverHeight at 0x1038C1A9)
    inline constexpr uintptr_t kCoverSubByte229C       = 0x229C; // uint8_t
    inline constexpr uintptr_t kRemotePhysicsGateByte = 0x229E; // uint8_t (bit 0x01 only read at +0x154C58 to freeze remote CharCtrl)
    inline constexpr uintptr_t kLocoRemoteFrozenFlag  = 0x22BC; // uint8_t
    inline constexpr uintptr_t kWeaponMgrPtr          = 0x22F8; // weapon inventory manager*
    inline constexpr uintptr_t kActiveWeaponSlot      = 0x22FC; // uint32_t (0=primary, 1=secondary, ...)
    inline constexpr uintptr_t kWeaponElem0           = 0x230C; // uint8_t primary weapon elem
    inline constexpr uintptr_t kWeaponElem1           = 0x230D; // uint8_t secondary weapon elem
    inline constexpr uintptr_t kWeaponElem2           = 0x230E; // uint8_t tertiary/gadget elem
    inline constexpr uintptr_t kWeaponBank            = 0x2319; // uint8_t weapon bank (0x2B)
    inline constexpr uintptr_t kAimMode               = 0x2328; // uint8_t (0=hip, 1=ADS, 2=irons)
    inline constexpr uintptr_t kCoverFlag3298         = 0x3298; // u8/u32 checked by ComputeCoverPostureIdx (0x101CF8B0)
    inline constexpr uintptr_t kMoveLockReq           = 0x23DA; // uint8_t
    inline constexpr uintptr_t kMoveLockApplied       = 0x23DB; // uint8_t
    inline constexpr uintptr_t kMoveLockExtra         = 0x23DC; // uint8_t
    inline constexpr uintptr_t kWeaponFsmState        = 0x25C0; // uint32_t (0->1->2->3->5->6->7)
    inline constexpr uintptr_t kIntelElement          = 0x2A78; // inline IntelElement (+0x00 u16 handle, +0x04 u32 flags: 0x1=T1, 0x2=T2, 0x80000=Outline, 0x100000=Detected)
    inline constexpr uintptr_t kIntelElementValid     = 0x2B08; // uint8_t (!= 0 when inline IntelElement is active)
    inline constexpr uintptr_t kUserId                = 0x33D4; // uint32_t, matched against cNetPlayer+0xB8
    inline constexpr uintptr_t kOutlineActiveFlag     = 0x33D9; // uint8_t, set by vt[+0x15C] at 0x101C1781
    inline constexpr uintptr_t kWeaponShootAction04Obj  = 0x09C4; // embedded Action 0x04 (vt+0x671478, active during cover aim/fire)
    inline constexpr uintptr_t kWeaponSwapAction0BObj   = 0x0A54; // embedded Action 0x0B (vt+0x671540, +0x0C state)
    inline constexpr uintptr_t kGadgetPrepAction49Obj   = 0x1A34; // embedded Action 0x49 (vt+0x6E0BB0, +0x0C state)
    inline constexpr uintptr_t kGadgetDeployAction4AObj = 0x1A6C; // embedded Action 0x4A (vt+0x6E0C10, +0x0C state)
    inline constexpr uintptr_t kVaultAction10Obj        = 0x1BD8; // embedded Action 0x10 (vt+0x672348, low-cover vault over)
    inline constexpr uintptr_t kActionNetVar            = 0x2000; // ActionList NetVar (+0x2010 count, +0x204C sent-delta count)
    inline constexpr uintptr_t kNetMoveVar              = 0x20B0; // NetMove NetVar (+0x0A flags, +0x0B varId)
    inline constexpr uintptr_t kLadderGaoKeyNetVar      = 0x2078; // NetVar<u32> ladder GAO key (+0x2084 read by Action 0x2D OnExit to unlock AI_Ladder+0x18)
    inline constexpr uintptr_t kCoverAction23Obj        = 0x3524; // embedded Action 0x23 (cActionCoverEnter, vt+0x680368, +0x0C state)
    inline constexpr uintptr_t kUseObjActionObj         = 0x382C; // embedded cActionUseObject (vt+0x6801B0)
    inline constexpr uintptr_t kUseObjTargetHandle      = 0x3874; // uint16_t (cActionUseObject+0x48 = target AI_UsableObject handle)
    inline constexpr uintptr_t kLadderAction2DObj       = 0x3990; // embedded cActionUseLadder (Action 0x2D, vt +0x6762C0)
    inline constexpr uintptr_t kMeleeAction53Obj        = 0x3ADC; // embedded Action 0x53 (vt+0x680548, +0x0C state)
    inline constexpr uintptr_t kThrowGrenadeAction12Obj = 0x3B6C; // embedded Action 0x12 (vt+0x680218, +0x0C state)
    inline constexpr uintptr_t kCoverAction87Obj        = 0x3F34; // embedded Action 0x87 (vt+0x6803D0, +0x0C state: 2=active, 3=inactive)
    inline constexpr uintptr_t kSensorOutlineActive   = 0x46E4; // uint8_t
    inline constexpr uintptr_t kSensorOutlineTimer    = 0x46E8; // float
    inline constexpr uintptr_t kNetPlayerPtr          = 0x46FC; // cNetPlayer*
    inline constexpr uintptr_t kLoadoutReadyFlag      = 0x48A5; // uint8_t
    inline constexpr uintptr_t kBodySpecId            = 0x108;  // uint32_t (0x14=Rifleman, 0x17=Scout, 0x1A=Engineer)
    inline constexpr uintptr_t kHeadVariantNetVar       = 0x4B6C; // NetVar<u8> (+0x0A flags, +0x0B varId, +0x0C cur, +0x0D lastSent)
    inline constexpr uintptr_t kHeadVariantId         = 0x4B78; // uint8_t, NetVar<u8> at +0x4B6C, consumed by 0x101D9D80
    inline constexpr uintptr_t kHeadElemNetVar          = 0x4B7C; // NetVar<u8> (+0x0A flags, +0x0B varId, +0x0C cur, +0x0D lastSent)
    inline constexpr uintptr_t kHeadElemIdx           = 0x4B88; // uint8_t, NetVar<u8> at +0x4B7C, consumed by 0x101D9C50 EquipCharacterHead
    inline constexpr uintptr_t kHeadAttachPtr         = 0x4B8C; // void*
} // namespace PlayerOff

/// cPlayerLocomotionCtrl offsets
namespace LocoOff {
    inline constexpr uintptr_t kChannel23Active = 0x1FC; // uint8_t
    inline constexpr uintptr_t kFlags228        = 0x228; // uint32_t
    inline constexpr uintptr_t kMoveMode        = 0x46D; // uint8_t
    inline constexpr uintptr_t kPosturePendingA = 0x4DA; // uint8_t
    inline constexpr uintptr_t kPostureReadyA   = 0x4DB; // uint8_t
    inline constexpr uintptr_t kPosturePendingC = 0x4DC; // uint8_t
    inline constexpr uintptr_t kPostureReadyC   = 0x4DD; // uint8_t
    inline constexpr uintptr_t kAnimDirty       = 0x540; // uint8_t
    inline constexpr uintptr_t kAnimId54C       = 0x54C; // uint32_t
    inline constexpr uintptr_t kAnimId554       = 0x554; // uint32_t
    inline constexpr uintptr_t kSkipStartFlag   = 0x574; // uint8_t
} // namespace LocoOff

/// cWeapon offsets
namespace WeaponOff {
    inline constexpr uintptr_t kOwnerHandle   = 0xA0;  // uint16_t
    inline constexpr uintptr_t kFireParams    = 0xF0;  // NativeFireParams (0x68 bytes)
    inline constexpr uintptr_t kReserveAmmo   = 0x17C; // uint16_t
    inline constexpr uintptr_t kMagAmmo       = 0x17E; // uint16_t
    inline constexpr uintptr_t kFireParamMode = 0x184; // uint32_t
    inline constexpr uintptr_t kMaxMagCapacity= 0x348; // uint32_t
    inline constexpr uintptr_t kFireParamF50  = 0x4E0; // float
    inline constexpr uintptr_t kFireParamB54  = 0x4E4; // uint8_t
} // namespace WeaponOff

/// cNetPlayer offsets
namespace NetPlayerOff {
    inline constexpr uintptr_t kBodyHandle        = 0x270; // uint16_t
    inline constexpr uintptr_t kBodyDestroyedFlag = 0x272; // uint8_t
    inline constexpr uintptr_t kLoadoutReady0     = 0x6F0;
    inline constexpr uintptr_t kLoadoutReady1     = 0x6F1;
    inline constexpr uintptr_t kLoadoutReady2     = 0x6F2;
} // namespace NetPlayerOff

/// AI_NetDroppedWeapon offsets
namespace DroppedWeaponOff {
    inline constexpr uintptr_t kOwnerHandle       = 0x57C; // uint16_t (NetVar<u16> at +0x570, set by 0x102A92A0)
} // namespace DroppedWeaponOff

/// Function pointer offsets inside EXE -> AICLASS AI API binding table ([AICLASS+0x75CC04]).
namespace ApiOff {
    inline constexpr uintptr_t kTableGetCount       = 0x0010; // uint32_t __cdecl(void* table)
    inline constexpr uintptr_t kTableGetEntry       = 0x0018; // void* __cdecl(void* table, uint32_t idx)
    inline constexpr uintptr_t kTableGetEntryById   = 0x001C; // void* __cdecl(void* table, uint32_t id)
    inline constexpr uintptr_t kGaoGetDir           = 0x0410; // void __cdecl(void* pGao, float outDir3[3])
    inline constexpr uintptr_t kDestroyGao          = 0x043C; // void __cdecl(void* pGao)
    inline constexpr uintptr_t kSpawnLocalGao       = 0x0504;
    inline constexpr uintptr_t kGaoGetKey           = 0x0544; // uint32_t __cdecl(void* pGao)
    inline constexpr uintptr_t kSetGaoAllegiance    = 0x0BD8;
    inline constexpr uintptr_t kGetLocalPeerId      = 0x0FB0;
    inline constexpr uintptr_t kSpawnReplicatedGao  = 0x1B04;
    inline constexpr uintptr_t kGetPlayerInfo2E80   = 0x2E80;
    inline constexpr uintptr_t kGetPlayerFlag2EB4   = 0x2EB4;
    inline constexpr uintptr_t kGetSessionIdxByUid  = 0x3074;
    inline constexpr uintptr_t kGetPlayerInfo3C     = 0x3080;
    inline constexpr uintptr_t kGetSessionCount     = 0x308C;
    inline constexpr uintptr_t kGetPlayerName       = 0x3090;
    inline constexpr uintptr_t kGetPlayerFlag30C8   = 0x30C8;
    inline constexpr uintptr_t kGetLocalPlayerCount = 0x30C4; // uint32_t __cdecl()
    inline constexpr uintptr_t kGetSlotsByPeer      = 0x30E0; // uint32_t __cdecl(uint32_t peerId, int32_t* outSlots, uint32_t flag)
    inline constexpr uintptr_t kGetUserIdByIdx      = 0x30D4;
    inline constexpr uintptr_t kGetPlayerFlag30F4   = 0x30F4;
    inline constexpr uintptr_t kAnimCheckFlag14DC   = 0x14DC; // u8 __cdecl(void* pGao, u32 flagId)
    inline constexpr uintptr_t kGaoGetAnimChannelProgress = 0x215C; // float __cdecl(void* pGao, u32 channel)
    inline constexpr uintptr_t kAnimGetChannel2160  = 0x2160; // int32_t __cdecl(void* pGao, u32 chId)
    inline constexpr uintptr_t kCoverFindNearest    = 0x259C; // u32 __cdecl(const float* pos3, float radius, u32 onlyHigh)
    inline constexpr uintptr_t kCoverIsValid        = 0x25C8; // u8 __cdecl(u32 coverId)
    inline constexpr uintptr_t kCoverListGetCount   = 0x1B80; // u32 __cdecl(u32 listHandle)
    inline constexpr uintptr_t kCoverListGetId      = 0x1B88; // u32 __cdecl(u32 listHandle, u32 idx)
    inline constexpr uintptr_t kCoverListIsValid    = 0x1BA8; // u8 __cdecl(u32 listHandle)
    inline constexpr uintptr_t kCoverListRelease    = 0x1BAC; // void __cdecl(u32 listHandle)
    inline constexpr uintptr_t kCoverFindInCylinder = 0x2B38; // u32 __cdecl(const float* cyl5, u32 maxCount, u32 zero, u32 one)
    inline constexpr uintptr_t kCoverGetInfoPrep    = 0x2B3C; // u32 __cdecl(u32 coverId) -> followed by EngineApi->vt[+0x30]()
    inline constexpr uintptr_t kNavPathFindRequest  = 0x2D14; // void* __cdecl(u32 navGraphZero, const float* start3, const float* end3, const void* params5F0, u32 sz5F0)
    inline constexpr uintptr_t kNavPathFindRelease  = 0x2D18; // void __cdecl(void* pathObj)
    inline constexpr uintptr_t kSetGaoTeam          = 0x3BCC;
} // namespace ApiOff

/// Engine API vtable offsets ([[AICLASS+0x76DD34]])
namespace EngineApiOff {
    inline constexpr uintptr_t kGetCoverInfoPtr = 0x30; // const void* __thiscall(engineApi)
    inline constexpr uintptr_t kFreeWStringSlot = 0x54; // __thiscall(engineApi, wchar_t* ptr)
} // namespace EngineApiOff

/// Verified VAs in Future Soldier DX11.exe (base 0x400000).
namespace Dx11Va {
    inline constexpr uintptr_t kPreferredBase           = 0x00400000;
    inline constexpr uintptr_t kRelManagerPtr           = 0x00FE9A74;
    inline constexpr uintptr_t kSimulatedInputVtable    = 0x00DA513C;
    inline constexpr uintptr_t kMoQueryRayCastVtable    = 0x00DE0CA0;
    inline constexpr uintptr_t kNavCoverObjectVtable    = 0x00DE0814;
    inline constexpr uintptr_t kTaskPathFindVtable      = 0x00DE05C8;
    inline constexpr uintptr_t kRsServerVtable          = 0x00D2F1D0;
    inline constexpr uintptr_t kNetServerLhhmVtable     = 0x00DDE9C4;
    inline constexpr uintptr_t kRayCastSubmit           = 0x009A19E0; // u32* __fastcall(const float* start, void* edx, u32* outHandle, const float* end, u32 f1, u32 f2, void* const* ignore, u32 ignoreCnt, float radius, u32 bFlag, u32 queueId) [ret 0x24]
    inline constexpr uintptr_t kRayCastFlush            = 0x006996B0; // void __cdecl(u32 queueId, u32 wait)
    inline constexpr uintptr_t kRayCastIsReady          = 0x006996D0; // u8 __cdecl(u32 handle)
    inline constexpr uintptr_t kRayCastGetHits          = 0x006996F0; // u8 __cdecl(u32 handle, void** outHits, u32* outCount)
    inline constexpr uintptr_t kDxutStatePtr            = 0x00FB6BC8; // DXUTState* (base 0x00400000)
    inline constexpr uintptr_t kNetModeObjPtr           = 0x00FE9A88; // Current NetMode/OnlineMode object*
    inline constexpr uintptr_t kOnlineModeVtable          = 0x00DDCDC4; // OnlineMode vtable while in public/custom lobby
    inline constexpr uintptr_t kOnlineModeUpdateSlotOff   = 0x10;       // vt[4] Update
    inline constexpr uintptr_t kOnlineModeUpdate          = 0x00A58B50; // void __thiscall(void*)
    inline constexpr uintptr_t kOnlineModeIsLocalSlotOff  = 0x5C;       // uint32_t __thiscall(void*, uint32_t slotIdx) [ret 0x4]
    inline constexpr uintptr_t kOnlineModeIsLocalSlot     = 0x00A53B00;
    inline constexpr uintptr_t kOnlineModeGetSlotsByPeerOff = 0x64;     // uint32_t __thiscall(void*, uint32_t peerId, int32_t* outSlots, uint32_t isSessionPeerId) [ret 0xC]
    inline constexpr uintptr_t kOnlineModeGetSlotsByPeer  = 0x00A54150;
    inline constexpr uintptr_t kOnlineModeElectHostSlotOff  = 0x10C;    // void __thiscall(void*) Match-host election
    inline constexpr uintptr_t kOnlineModeElectHost         = 0x00A56F10;
    inline constexpr uintptr_t kSessionRemoveSlotByIdx    = 0x00A56240; // void __stdcall(void* modeObj, uint32_t slotIdx)
    inline constexpr uintptr_t kRsServerSendToConn        = 0x005E1330; // void __thiscall(void* rsServer, uint32_t ch, uint32_t msgType, const void* data, uint32_t len, uint32_t connIdx)
    inline constexpr uintptr_t kEngineFreeWString         = 0x00B9EC20; // void __thiscall(void* engineApi, void* ptr)
    inline constexpr uintptr_t kLobbyGetterKnownAt        = 0x00B62400; // Signature anchor for OnlineMode lobby record
} // namespace Dx11Va

namespace OnlineLobbyOff {
    inline constexpr uintptr_t kInMatch                 = 0x04;
    inline constexpr uintptr_t kIsHost                  = 0x05;
    inline constexpr uintptr_t kSlotsBase               = 0x83C;
    inline constexpr uintptr_t kSlotStride              = 0x108;
    inline constexpr size_t    kMaxSessionSlots         = 16;
    inline constexpr uintptr_t kSessionPlayerCount      = 0x18BC;
    inline constexpr uintptr_t kRecord                  = 0x18C1;
    inline constexpr uintptr_t kRecordSize              = 0x1941;
    inline constexpr uint8_t   kRecordExpectedSize      = 0x68;
    inline constexpr uintptr_t kMaxPlayersCap           = 0x1978;
    inline constexpr uintptr_t kRsClientPtr             = 0x19A0;
    inline constexpr uintptr_t kRsServerPtr             = 0x19A4;
    inline constexpr uintptr_t kRsServerInactiveFlag    = 0x3504;
    inline constexpr uintptr_t kPeerToConnIdx           = 0x19AC;
    inline constexpr uintptr_t kConnectedPeerMask       = 0x19F0;
    inline constexpr uintptr_t kLocalPeerId             = 0x19F4;
    inline constexpr uintptr_t kFreeSlotsRemaining      = 0x1AA8;
    inline constexpr uintptr_t kSuppressSyncFlag        = 0x1AAC;
    inline constexpr uintptr_t kUiDirtyFlag             = 0x1AAD;
    inline constexpr uintptr_t kRosterChangedFlag       = 0x1AAE;
    inline constexpr uintptr_t kActiveRemotePeerMask    = 0x1AB4;
    inline constexpr uintptr_t kElectedMatchHostPeerId  = 0x1ACC; // uint8_t (0xFF = fallback to Session Host)
    inline constexpr uintptr_t kElectedMatchHostScore   = 0x1AD0; // uint32_t
    inline constexpr uintptr_t kRankedHostCount         = 0x1AD4; // uint32_t
    inline constexpr uintptr_t kRankedHostData          = 0x1AD8; // RankedHostEntry* (12 bytes each: { u8 peerId, u8 pad[3], u32 score, u32 unreach })
    inline constexpr uintptr_t kExcludeLocalHostFlag    = 0x1C5C; // uint8_t
    inline constexpr uintptr_t kDemoteHostOnTieFlag     = 0x1C5D; // uint8_t
    inline constexpr uintptr_t kNonHostScoreBonus       = 0x1C60; // uint32_t
    inline constexpr uintptr_t kRecStarted              = 0x23;
    inline constexpr uintptr_t kRecKind                 = 0x27; // 1=QuickMatch, 2/3=Custom, 5=SquadRoom
    inline constexpr uintptr_t kRecMinPlayers           = 0x28;
    inline constexpr uintptr_t kRecMaxPlayers           = 0x29;
} // namespace OnlineLobbyOff

namespace SessionSlotOff {
    inline constexpr uintptr_t kPeerId          = 0x00; // uint8_t
    inline constexpr uintptr_t kLocalSubIdx     = 0x01; // uint8_t (0=human host, 1..11=hosted lobby bots)
    inline constexpr uintptr_t kNameUtf8        = 0x02; // char[50]
    inline constexpr uintptr_t kNameLen         = 0x34; // uint8_t (max 0x31)
    inline constexpr uintptr_t kCustomData1     = 0x35; // uint8_t[64] (0x3C bytes)
    inline constexpr uintptr_t kCustomData1Len  = 0x75; // uint8_t
    inline constexpr uintptr_t kCustomData2     = 0x76; // uint8_t[16] (3 bytes: team, assignedTeam, pendingFlag)
    inline constexpr uintptr_t kCustomData2Len  = 0x86; // uint8_t
    inline constexpr uintptr_t kClanTagWide     = 0x8E; // uint8_t[8]
    inline constexpr uintptr_t kPlatformIdBlob  = 0x96; // uint8_t[64]
    inline constexpr uintptr_t kPlatformIdLen   = 0xD6; // uint8_t
    inline constexpr uintptr_t kUplayPid        = 0xD8; // uint32_t
    inline constexpr uintptr_t kPartyId         = 0xFA; // uint8_t
    inline constexpr uintptr_t kFlags           = 0x104; // uint8_t (bit 0x02 = isHostPlayer)
    inline constexpr uintptr_t kDirtySyncMask   = 0x105; // uint8_t (0xFF triggers SendPlayerSlot in Update)
} // namespace SessionSlotOff

namespace DxutOff {
    inline constexpr uintptr_t kD3D11Device             = 0x164; // ID3D11Device*
    inline constexpr uintptr_t kD3D11Context            = 0x168; // ID3D11DeviceContext*
    inline constexpr uintptr_t kDXGISwapChain           = 0x16C; // IDXGISwapChain*
    inline constexpr uintptr_t kHwndFocus               = 0x1A8; // HWND
} // namespace DxutOff

namespace MenusOff {
    inline constexpr uintptr_t kStateObj = 0x1A0;
    inline constexpr uintptr_t kScreen   = 0x1D54;
    inline constexpr uintptr_t kReason   = 0x2074;
} // namespace MenusOff

/// cEntityManager layout offsets (size 0xEE4)
namespace EntityMgrOff {
    inline constexpr uintptr_t kActiveVecCap    = 0x78;
    inline constexpr uintptr_t kActiveVecCount  = 0x7C;
    inline constexpr uintptr_t kActiveVecData   = 0x80;
    inline constexpr uintptr_t kHandleSlots     = 0xF8;   // 512 x cEntity*
    inline constexpr size_t    kHandleSlotCount = 512;
    inline constexpr uintptr_t kTypeVecsBase    = 0x90C;  // 91 x TypeVector (stride 0x10)
    inline constexpr size_t    kTypeVecCount    = 91;     // type_id 1..91 (0x5B)
    inline constexpr size_t    kTypeVecStride      = 0x10;
    inline constexpr size_t    kPlayerTypeId       = 8;  // AI_EntityPlayer
    inline constexpr size_t    kGameTypeObjTypeId  = 52; // AI_EntityGameTypeObject (vt +0x6D7200)
    inline constexpr size_t    kObjectiveTypeIdA   = 81; // AI_EntityObjectiveBase / Adversarial
    inline constexpr size_t    kObjectiveTypeIdB   = 83; // AI_EntityObjectiveBase / Adversarial
    inline constexpr uintptr_t kSpawnPosGroupCount = 0xD90; // uint32_t count of AI_PlayerSpawningPositionGroup*
    inline constexpr uintptr_t kSpawnPosGroupData  = 0xD94; // uintptr_t* array of AI_PlayerSpawningPositionGroup*
} // namespace EntityMgrOff

/// cEntity base layout offsets
namespace EntityOff {
    inline constexpr uintptr_t kVtable       = 0x00;
    inline constexpr uintptr_t kGao          = 0x14;
    inline constexpr uintptr_t kHandle       = 0x18; // u16
    inline constexpr uintptr_t kNetMsgVecCap = 0x1C; // u32
    inline constexpr uintptr_t kNetMsgVecCnt = 0x20; // u32
    inline constexpr uintptr_t kNetMsgVecData= 0x28; // uint8_t** (queued Synapse net msgs)
    inline constexpr uintptr_t kFlags        = 0x2C; // u8
} // namespace EntityOff

/// Sensor Grenade pulse entity offsets (vtRVA = +0x69E428)
namespace SensorOff {
    inline constexpr uintptr_t kOwnerHandle  = 0x20C; // uint16_t
    inline constexpr uintptr_t kScanRadius   = 0x230; // float
    inline constexpr uintptr_t kSpottedCount = 0x23C; // uint32_t
    inline constexpr uintptr_t kSpottedData  = 0x244; // uintptr_t (uint32_t* array of intel handles)
} // namespace SensorOff

/// cNetRulesManager layout offsets (size 0x3DC)
namespace NetRulesOff {
    inline constexpr uintptr_t kGameModePtr     = 0x08;
    inline constexpr uintptr_t kMatchTime       = 0x10; // float
    inline constexpr uintptr_t kMatchState      = 0x24; // u32
    inline constexpr uintptr_t kLocalTeam       = 0x38; // u32
    inline constexpr uintptr_t kSpawnSeq        = 0x1BC;
    inline constexpr uintptr_t kPlayerVecCap    = 0x1CC;
    inline constexpr uintptr_t kPlayerVecCount  = 0x1D0;
    inline constexpr uintptr_t kPlayerVecData   = 0x1D8; // cNetPlayer**
    inline constexpr uintptr_t kMaxIdleTimeVal  = 0x354; // int32_t, checked at 0x1008DC1F (<= 0 disables idle kick)
} // namespace NetRulesOff

/// AI_SpawningPosManager & AI_SpawningPos offsets (verified at 0x100519F0..0x10051AE0)
namespace SpawnPosOff {
    inline constexpr uintptr_t kMgrCount   = 0x04; // int32_t
    inline constexpr uintptr_t kMgrDataPtr = 0x0C; // AI_SpawningPos**
    inline constexpr uintptr_t kEnabled    = 0x18; // uint8_t (!= 0)
    inline constexpr uintptr_t kPos        = 0x1C; // float[3]
    inline constexpr uintptr_t kTeam       = 0xB4; // uint32_t (0=neutral, 1=Ghost, 2=Bodark)
} // namespace SpawnPosOff

/// AI_PlayerSpawningPositionGroup offsets (verified at 0x10269EF0..0x1026A9A5)
namespace SpawnGroupOff {
    inline constexpr uintptr_t kPos             = 0x8C;  // float[3] world position
    inline constexpr uintptr_t kActiveNetVal    = 0xF0;  // uint8_t live active NetVar value
    inline constexpr uintptr_t kTeamNetVal      = 0x100; // uint8_t live team NetVar value
    inline constexpr uintptr_t kDefaultActive   = 0x104; // uint8_t Default Active Status (0 for dynamic anti-spawn-camp groups)
    inline constexpr uintptr_t kTeamId          = 0x108; // uint32_t team (0=Both, 1=Ghost, 2=Bodark; swapped on side switch)
    inline constexpr uintptr_t kSpawningPosList = 0x110; // void*[20] child GAO pointers
    inline constexpr uintptr_t kInitialized     = 0x160; // uint8_t set to 1 once child GAOs resolved
} // namespace SpawnGroupOff

/// UI Deployment Location Marker list ([AICLASS+0x771018], verified at 0x104AD7C0 & 0x1051E4AE)
namespace DeployMarkerOff {
    inline constexpr uintptr_t kMgrCount    = 0x04; // uint32_t
    inline constexpr uintptr_t kMgrDataPtr  = 0x0C; // uintptr_t*
    inline constexpr uintptr_t kGroupGaoPtr = 0x88; // uintptr_t linked AI_PlayerSpawningPositionGroup GAO
    inline constexpr uintptr_t kMarkerType  = 0x90; // uint32_t
} // namespace DeployMarkerOff

/// Weapon catalog / default loadout table offsets ([AICLASS+0x771000])
namespace LoadoutMgrOff {
    inline constexpr uintptr_t kLoadedWpnCount     = 0x1C; // int32_t
    inline constexpr uintptr_t kLoadedWpnData      = 0x20; // uint32_t*
    inline constexpr uintptr_t kClassDefaultBase   = 0x6C; // primary (+0x6C), secondary (+0x70)
    inline constexpr uintptr_t kClassDefaultStride = 0x28;
} // namespace LoadoutMgrOff

/// AI_EntityObjectiveBase offsets (vt +0x687118)
namespace ObjectiveOff {
    inline constexpr uintptr_t kTeam               = 0x88;  // uint32_t (1=Ghost, 2=Bodark)
    inline constexpr uintptr_t kState              = 0x120; // uint32_t (0x101 = active)
    inline constexpr uintptr_t kTimerSec           = 0x1B8; // float (> 0 when active, -1.0f when inactive)
    inline constexpr uintptr_t kProgress           = 0x1CC; // uint32_t (0..100%)
    inline constexpr uintptr_t kHudProgressOwnerPtr = 0x1D4; // uintptr_t (non-null on authoritative site progress owner)
} // namespace ObjectiveOff

/// AI_EntityGameTypeObject / AI_UsableObject offsets (vt +0x6D7200)
namespace UsableObjOff {
    inline constexpr uintptr_t kState      = 0x164; // uint32_t (0x01=active, 0x02=team1CanUse, 0x04=team2CanUse, 0x08/0x10=sticky latches)
    inline constexpr uintptr_t kUserNetVar = 0x168; // NetVar<u16>
    inline constexpr uintptr_t kUserHandle = 0x174; // uint16_t (current interacting player handle)
    inline constexpr uintptr_t kFlags1D8   = 0x1D8; // uint32_t (bit 0 = usable enabled/present)
} // namespace UsableObjOff

/// cScoreboardStatsManager layout offsets
namespace ScoreboardOff {
    inline constexpr uintptr_t kSlotsBase   = 0x0C; // 16 x 0x38 B slots
    inline constexpr size_t    kSlotStride  = 0x38;
    inline constexpr size_t    kSlotCount   = 16;
} // namespace ScoreboardOff

/// AI_NetworkManager offsets ([AICLASS+0x770FFC])
namespace AiNetMgrOff {
    inline constexpr uintptr_t kFlags9E = 0x9E; // uint16_t: 0x04=SessionHost, 0x08=ElectedMatchHost, 0x10=IsOnline, 0x20=IsMatchHostAuthority
} // namespace AiNetMgrOff

struct EntityTypeVector {
    uint32_t capacity;
    uint32_t count;
    uint32_t dataPtr;
    uint32_t extra;
};
static_assert(sizeof(EntityTypeVector) == 16);

} // namespace Game
