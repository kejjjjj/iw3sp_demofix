// iw3sp_demofix: fixes demo playback in the Call of Duty 4 singleplayer exe (iw3sp.exe)
//
// the demo code that saves and restores entity models (DObjs) only works on development builds
// that load assets from loose files; on a normal install every demo with characters in it crashes.
// load this like any other .asi (or inject it); all patches are applied when the dll is loaded.

#include <Windows.h>

#include <cstdint>
#include <cstring>

namespace
{

// ----------------------------------------------------------------------------------------------
// CL_ReadDemoDObjModel (0x43D810)
// ----------------------------------------------------------------------------------------------

// when a model part has no bone name (always the case for the root part) the game sets ecx = NULL
// and then runs an inlined strlen on it. replaces "mov eax, ecx; lea edi, [eax+1]" at 0x43D8AD
__declspec(naked) void CL_ReadDemoDObjModel_BoneName()
{
	constexpr static auto strlen_loop = 0x43D8B2;
	constexpr static auto after_lookup = 0x43D8C7;
	__asm
	{
		test ecx, ecx;
		jz no_bone;

		// original instructions
		mov eax, ecx;
		lea edi, [eax + 1];
		jmp strlen_loop;

	no_bone:
		// skip the string lookup: push the two arguments it would have taken
		// (cleaned up by the "add esp, 14h" after the next call) and use boneName 0
		push 0;
		push 0;
		xor eax, eax;
		jmp after_lookup;
	}
}

bool __cdecl UseFastFile()
{
	// dvar_s* useFastFile; current.enabled is at offset 12
	const auto useFastFile = *reinterpret_cast<const std::uint8_t* const*>(0xF8CFC4);
	return useFastFile && useFastFile[12];
}

// the game only searches the cache of models loaded from loose files, which is empty with
// fastfiles, so every model came back NULL. the game's own model registration (0x46ACC0) uses
// DB_FindXAssetHeader(ASSET_TYPE_XMODEL, name) when useFastFile is set.
// replaces the call at 0x43D869. eax = name hash, edi = model name, stack: asset type
__declspec(naked) void CL_FindDemoXModel()
{
	constexpr static auto Hunk_FindDataForFile = 0x5801B0;
	constexpr static auto DB_FindXAssetHeader = 0x45AD10;
	__asm
	{
		push eax;                 // hash, for the loose file lookup
		call UseFastFile;
		test al, al;
		pop eax;
		jz loose_files;

		push edi;                 // name
		push 3;                   // ASSET_TYPE_XMODEL
		call DB_FindXAssetHeader;
		add esp, 8;
		retn;

	loose_files:
		jmp Hunk_FindDataForFile;
	}
}

// ----------------------------------------------------------------------------------------------
// CL_ReadDemoDObj (0x43DC00)
// ----------------------------------------------------------------------------------------------

struct DemoDObjModel
{
	void* model; // XModel*, NULL when the model named in the demo couldn't be found
	unsigned short boneName;
	bool ignoreCollision;
};
static_assert(sizeof(DemoDObjModel) == 8);

// drops the parts whose model couldn't be found; returns the new part count,
// or 0 when the root part is missing (the other parts attach to its bones)
int __cdecl FilterDemoDObjModels(DemoDObjModel* models, int count)
{
	count &= 0xFFFF;

	if (count <= 0 || !models[0].model)
		return 0;

	int kept = 0;
	for (int i = 0; i < count; i++) {
		if (models[i].model)
			models[kept++] = models[i];
	}

	return kept;
}

// replaces the Com_ServerDObjCreate call at 0x43DCCB
// eax = entnum, stack: models, count, tree (cleaned up by the caller)
__declspec(naked) void CL_ServerDObjCreate()
{
	constexpr static auto Com_ServerDObjCreate = 0x535F90;
	__asm
	{
		push eax;                   // entnum
		push dword ptr [esp + 12];  // count
		push dword ptr [esp + 12];  // models
		call FilterDemoDObjModels;
		add esp, 8;

		test eax, eax;
		jz skip;

		mov [esp + 12], eax;        // filtered count
		pop eax;
		jmp Com_ServerDObjCreate;   // returns the dobj straight to CL_ReadDemoDObj

	skip:
		pop eax;
		xor eax, eax;               // no dobj for this entity
		retn;
	}
}

// replaces the XAnimLoadAnimTree call at 0x43DCD9, which reads through the dobj
// eax = memfile, edi = dobj
__declspec(naked) void CL_XAnimLoadAnimTree()
{
	constexpr static auto XAnimLoadAnimTree = 0x5A78F0;
	__asm
	{
		test edi, edi;
		jz skip;
		jmp XAnimLoadAnimTree;

	skip:
		retn;
	}
}

// ----------------------------------------------------------------------------------------------
// CG_UpdateViewWeaponAnim (0x433BB0)
// ----------------------------------------------------------------------------------------------

// the game animates weaponInfo[weapon].viewModelDObj without checking it, but CG_RegisterWeapon only
// creates that DObj when the weapon has both a gun and a hand model, which isn't always the case for
// the weapon in a demo's player state (crash at 0x430A28). replaces the calls at 0x42F1E2 and 0x42F8B2
void __cdecl CG_UpdateViewWeaponAnim()
{
	constexpr std::uintptr_t predictedPlayerState = 0x714BA8;
	constexpr std::uintptr_t weaponInfo = 0x6F7C88; // weaponInfo_s[], 72 bytes each, viewModelDObj first

	// BG_GetViewmodelWeaponIndex, same as the game does at 0x433BB9
	const int weapon = (*reinterpret_cast<const std::uint8_t*>(predictedPlayerState + 0x10) & 2)
		? *reinterpret_cast<const int*>(predictedPlayerState + 0xBC)
		: *reinterpret_cast<const int*>(predictedPlayerState + 0xC4);

	if (weapon > 0) {
		reinterpret_cast<void(__cdecl*)(int)>(0x430FF0)(weapon); // CG_RegisterWeapon

		if (!*reinterpret_cast<void* const*>(weaponInfo + 72 * weapon))
			return;
	}

	reinterpret_cast<void(__cdecl*)()>(0x433BB0)();
}

// ----------------------------------------------------------------------------------------------
// patching
// ----------------------------------------------------------------------------------------------

struct Patch
{
	std::uintptr_t address;
	std::uint8_t original[5]; // what must be there before patching (guards against other exe versions)
	std::uint8_t opcode;      // 0xE8 call / 0xE9 jmp
	const void* target;
};

const Patch patches[] =
{
	{ 0x43D8AD, { 0x8B, 0xC1, 0x8D, 0x78, 0x01 }, 0xE9, CL_ReadDemoDObjModel_BoneName },
	{ 0x43D869, { 0xE8, 0x42, 0x29, 0x14, 0x00 }, 0xE8, CL_FindDemoXModel },
	{ 0x43DCCB, { 0xE8, 0xC0, 0x82, 0x0F, 0x00 }, 0xE8, CL_ServerDObjCreate },
	{ 0x43DCD9, { 0xE8, 0x12, 0x9C, 0x16, 0x00 }, 0xE8, CL_XAnimLoadAnimTree },
	{ 0x42F1E2, { 0xE8, 0xC9, 0x49, 0x00, 0x00 }, 0xE8, CG_UpdateViewWeaponAnim },
	{ 0x42F8B2, { 0xE8, 0xF9, 0x42, 0x00, 0x00 }, 0xE8, CG_UpdateViewWeaponAnim },
};

void WriteBranch(const Patch& patch)
{
	std::uint8_t bytes[5] = { patch.opcode };
	const auto rel = static_cast<std::int32_t>(reinterpret_cast<std::uintptr_t>(patch.target) - (patch.address + 5));
	std::memcpy(&bytes[1], &rel, sizeof(rel));

	const auto dst = reinterpret_cast<void*>(patch.address);

	DWORD oldProtect{};
	VirtualProtect(dst, sizeof(bytes), PAGE_EXECUTE_READWRITE, &oldProtect);
	std::memcpy(dst, bytes, sizeof(bytes));
	VirtualProtect(dst, sizeof(bytes), oldProtect, &oldProtect);
	FlushInstructionCache(GetCurrentProcess(), dst, sizeof(bytes));
}

void ApplyPatches()
{
	if (!GetModuleHandleA("iw3sp.exe")) {
		OutputDebugStringA("iw3sp_demofix: not running inside iw3sp.exe, nothing patched\n");
		return;
	}

	for (const auto& patch : patches) {
		if (std::memcmp(reinterpret_cast<const void*>(patch.address), patch.original, sizeof(patch.original))) {
			OutputDebugStringA("iw3sp_demofix: unexpected game code (different exe version?), nothing patched\n");
			return;
		}
	}

	for (const auto& patch : patches)
		WriteBranch(patch);

	OutputDebugStringA("iw3sp_demofix: demo playback patches applied\n");
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH) {
		DisableThreadLibraryCalls(hModule);
		HMODULE pinned{};
		if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
			reinterpret_cast<LPCSTR>(&DllMain), &pinned)) {
			OutputDebugStringA("iw3sp_demofix: couldn't pin the dll, nothing patched\n");
			return TRUE;
		}

		ApplyPatches();
	}

	return TRUE;
}
