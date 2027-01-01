/*
gl_vr_cof.c - keeps Cry of Fear's own client.dll renderer working in stereo VR
Cry of Fear VR project.
Copyright (C) 2026 contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Why this file exists (from the client.dll decompile, see the reverse-engineering notes):

client.dll is a complete custom renderer. Once per game frame it "arms" a one-shot gate
(sub_1005FE90 -> dword_104CDD64 = 1, and sub_1005F3A0 -> dword_104CDD60 = 1). The first
HUD_DrawNormalTriangles call, or the first studio model drawn, runs the gated pass
(sub_1005FF50) and disarms it again. The gated pass is the DLL's world renderer (lighting, bump
maps) and its sky cube. In VR the engine draws the scene once per eye (and once for the scope),
so only the first picture got the DLL's pass: the other eye got the plain engine world.
That is the "black in one eye", "sky only in one eye / follows one eye" and flicker.

Three more things in the same pass depend on the game's single view:
  * the sky entity list (dword_104CE078) is emptied by the first pass,
  * the sky cube is centred on the game's view origin (qword_105595CC), not on the eye,
    so with the eyes 3 units apart the 10 unit sky cube is seen from the wrong place,
  * the DLL culls world surfaces against its own 4 plane frustum, built once per frame from the
    game's view angles and fov_x with a 4:3 shape (sub_10084C30), not from the headset. Everything
    outside that narrow pyramid is simply not drawn by the DLL.

So before every render pass this file puts the DLL's per-frame state back, hands it the real
eye origin and the real eye frustum. Nothing in the DLL file is changed on disk. Every address is
checked against code bytes first; if client.dll is not the build the notes were made from, nothing
is touched and vr_cof_status says why.
*/
#include "gl_local.h"
#include "gl_vr.h"

typedef char vr_cof_plane_size_check[( sizeof( mplane_t ) == 20 ) ? 1 : -1];

static CVAR_DEFINE_AUTO( vr_cof_rearm, "1", FCVAR_ARCHIVE, "1 = give the game's client.dll renderer (world lighting, sky) its per-frame pass again for every eye and scope picture" );
static CVAR_DEFINE_AUTO( vr_cof_frustum, "1", FCVAR_ARCHIVE, "1 = replace the client.dll culling frustum with the real eye frustum (stops surfaces at the edge of the view being skipped)" );
static CVAR_DEFINE_AUTO( vr_cof_eyeangles, "1", FCVAR_ARCHIVE, "1 = give the client.dll the view angles of the eye being drawn (your head), not just the game's own. Its water reflections and effects are built from them" );
static CVAR_DEFINE_AUTO( vr_cof_eyeorigin, "1", FCVAR_ARCHIVE, "1 = centre the client.dll sky on the eye being drawn instead of the game's view origin" );
static CVAR_DEFINE_AUTO( vr_cof_depth, "0.8", 0, "far end of the depth range the world is drawn in while the game's client.dll is attached (it keeps 0.8 to 1.0 for its sky). 1 = off" );
static CVAR_DEFINE_AUTO( vr_cof_watersize, "1", FCVAR_ARCHIVE, "1 = tell the game's water effect the size of the eye picture (it copies the screen from the bottom left corner at the window size). Experimental" );
static CVAR_DEFINE_AUTO( vr_hide_death_arm, "1", FCVAR_ARCHIVE, "1 = the arm that falls flat on the game over screen is not drawn" );
static CVAR_DEFINE_AUTO( vr_light_life, "1", FCVAR_ARCHIVE, "lights of the game that live longer than this many seconds are map lights and are not moved to your hand (0 = move all)" );
static CVAR_DEFINE_AUTO( vr_light_white, "1", FCVAR_ARCHIVE, "1 = the phone and flashlight always shine white (the game tints them yellow, green or red depending on what the beam hits)" );
static CVAR_DEFINE_AUTO( vr_dual_dbg, "0", 0, "1 = print when the game changes the dual wield mode (finds why the left weapon vanishes at doors)" );
static CVAR_DEFINE_AUTO( vr_dual_grace, "4", FCVAR_ARCHIVE, "seconds the left weapon of a dual wield stays drawn when the game hides it for a moment (using a door)" );
static CVAR_DEFINE_AUTO( vr_dual_idle_list, "v_p345=idletest+v_glock=idle1+v_switchblade=p2idle+v_branch=idle_onehand", FCVAR_ARCHIVE, "the idle animation the game uses for each weapon in the left hand (learned while you play): weapon=animation+weapon=animation" );
static CVAR_DEFINE_AUTO( vr_cof_watercomp, "1", FCVAR_ARCHIVE, "the game's own water reflection is a copy of the picture shifted 'up' on the screen. 1 = shift towards the real up of the world (stable when you tilt your head), -1 = the other way round, 0 = shift along the screen like the flat game" );
static CVAR_DEFINE_AUTO( vr_cof_waterscale, "0.5", FCVAR_ARCHIVE, "how far the game's water reflection is shifted (1 = like the flat game)" );
static CVAR_DEFINE_AUTO( vr_cof_waterworld, "1", FCVAR_ARCHIVE, "1 = the game's water reflection samples, for every water pixel, the world point a fixed height straight above it (needs the new cgshaders/water_fp.cg), so it stays put in the world however you move your head. 0 = the plain screen shift" );
static CVAR_DEFINE_AUTO( vr_cof_waterheight, "24", FCVAR_ARCHIVE, "water close to you shows the point this many world units straight above it (the dock, the boat), with vr_cof_waterworld 1" );
static CVAR_DEFINE_AUTO( vr_cof_watermirror, "250", FCVAR_ARCHIVE, "water further away than this many world units is a true mirror of the world (the far shore, the sky); between this and twice this it blends from the close look" );
static CVAR_DEFINE_AUTO( vr_cof_waterripple, "0.02", FCVAR_ARCHIVE, "how much the ripples wobble the reflection (size of the picture, with vr_cof_waterworld 1)" );
static CVAR_DEFINE_AUTO( vr_cof_prepass, "0", 0, "1 = still honour vr_eye_prepass while the client.dll re-arm is working (normally not needed)" );

#if defined( _WIN32 )
#include <windows.h>

// addresses from the decompile (image base 0x10000000)
#define COF_BASE		0x10000000u
#define COF_RVA( a )		(( a ) - COF_BASE )

#define COF_FN_FRAMESTART	0x1005FE90u	// ++visframe; skydone = 0; arm = 1; call frame walk
#define COF_FN_GATEPASS		0x1005FF50u	// if( arm ) { ...pass...; skycount = 0; arm = 0; }
#define COF_ARM			0x104CDD64u	// one-shot gate
#define COF_INNER		0x104CDD60u	// inner gate of the world pass (set by the frame walk)
#define COF_SKYDONE		0x104CDD70u	// sky already handled this frame
#define COF_VISFRAME		0x104CDD44u
#define COF_SKYCOUNT		0x104CE078u	// number of sky entities waiting to be drawn
#define COF_VIEWORG		0x105595CCu	// float[3] view origin used by the sky and glows
#define COF_FRUSTUM		0x104CDDD8u	// 4 * mplane_t (20 bytes each)
#define COF_DLIGHTS		0x104CC550u	// 32 lights of 31 floats (sub_1005C0F0)
#define COF_DLIGHT_KEY		0x104CC574u
#define COF_FN_DLIGHTALLOC	0x1005C0F0u
#define COF_SECONDARY		0x10556B48u	// HUD_DrawNormalTriangles draws the secondary view models (goggles, dual weapon...) when this is set
#define COF_LADDERCAM		0x10542BC0u	// pointer to the camera entity the game has set with its ViewEntity message (0 = none; the ladder climb is one)
#define COF_CURWEAPON		0x1018D578u	// pointer to the weapon of the player; its id (at +156) 15 = the left weapon is drawn mirrored
#define COF_DUAL_NAME		0x10545870u	// char[64] model of the weapon in the left hand (DualWield message)
#define COF_DUAL_MODE		0x105458B0u	// 3 = a weapon model
#define COF_VANGLES		0x1055962Cu	// 3 floats: view pitch (down positive), yaw, roll
#define COF_SLOT_NAMES	0x1018D024u	// the hotkey slots: three names of 128 bytes ("weapon_switchblade"...), written by the QSlotUpdate message
#define COF_ENT_A		0x10550E90u	// origin[3] then angles[3] of the entity the secondary weapon is drawn from (cl_entity_t.origin / angles)
#define COF_ENT_B		0x10550608u	// the same in its curstate (origin[3], angles[3])
#define COF_VORIGIN		0x10559638u	// 3 floats: view origin the secondary view models are drawn at
#define COF_FN_SECONDARY	0x1008C7E0u
#define COF_FN_WATER		0x10086D10u	// the water pass: scene copy, noise on the water quads, shader pass over the screen
#define COF_WATER_OFFSET	0x101511C0u	// float[4] TexOffset of water_fp.cg: shift = xy * noise.r + zw * noise.g, stock value 0 0.05 0 0.05
#define COF_WATER_OBJ		0x10545078u	// the water object: float +12 and +16 are the size of its textures (powers of two)
#define COF_SCREENSZ		0x1018F430u	// int width, height the water effect copies from the screen

static struct
{
	HMODULE		hmod;
	qboolean	ok;
	char		why[160];
	uintptr_t	base;
	uint32_t	imagebase, imagesize;
	char		dump[100];
	volatile int	*arm, *inner, *skydone, *skycount;
	float		*vieworg;
	mplane_t	*frustum;
	float		*dlights;	// 32 * 31 floats
	int		*scrsize;
	float		*waterofs;
	const float	*waterobj;
	float		water_orig[4];
	qboolean	water_ok, water_patched;
	qboolean	waterw_on, waterw_failed;	// the per pixel water data texture: it holds data of a pass / could not be made
	float		waterw_z, waterw_h;		// last water plane height and eye height above it (status)
	float		water_dir[2];
	volatile int	*secondary;
	char		*dualname;
	int		*dualmode;
	int		**curweapon;
	float		*vangles, *vorigin;
	float		*ent_a, *ent_b;
	char		*slots;
	qboolean	ent_ok;
	float		s_vo[3], s_va[3];
	int		hid_secondary;
	qboolean	dual_ok;
	int		s_scr[2];
	qboolean	scr_ok;
	qboolean	water_wr;		// the water object can be written (its ready flag)
	qboolean	scr_patched;
	int		want_sz[2];		// the size the water effect is to be told (set per pass, used only around the game's transparent pass)
	qboolean	want_valid;
	qboolean	big_failed;
	int		big_rebuilds;
	int		big_told_w;
	qboolean	lights_ok;

	qboolean	in_frame;
	int		s_arm, s_inner, s_skydone, s_skycount;
	float		s_org[3];

	int		frames, passes, skipped;
	int		last_pass_arm, last_pass_inner;
} cof;

static qboolean COF_Readable( const void *p, size_t len, qboolean write )
{
	MEMORY_BASIC_INFORMATION mbi;
	const byte *cur = (const byte *)p, *end = cur + len;

	while( cur < end )
	{
		DWORD ok = write ? ( PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY )
				 : ( PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY );

		if( !VirtualQuery( cur, &mbi, sizeof( mbi )) || mbi.State != MEM_COMMIT )
			return false;
		if( !( mbi.Protect & ok ) || ( mbi.Protect & PAGE_GUARD ))
			return false;
		cur = (const byte *)mbi.BaseAddress + mbi.RegionSize;
	}
	return true;
}

// does the code at "fn" (len bytes) contain the 32 bit absolute address of every given variable?
// The loader applies relocations, so a correct build holds base + rva in the instruction bytes.
static qboolean COF_CodeRefs( uintptr_t base, unsigned fn, int len, const unsigned *vars, int nvars )
{
	const byte *code = (const byte *)( base + COF_RVA( fn ));
	int v, i;

	if( !COF_Readable( code, len, false ))
		return false;

	for( v = 0; v < nvars; v++ )
	{
		uint32_t want = (uint32_t)( base + COF_RVA( vars[v] ));
		qboolean found = false;

		for( i = 0; i + 4 <= len && !found; i++ )
		{
			uint32_t got;

			memcpy( &got, code + i, sizeof( got ));
			if( got == want )
				found = true;
		}

		if( !found )
			return false;
	}
	return true;
}

static void COF_Dump( uintptr_t base, unsigned fn )
{
	const byte *code = (const byte *)( base + COF_RVA( fn ));
	int i;

	cof.dump[0] = 0;
	if( !COF_Readable( code, 24, false ))
		return;

	for( i = 0; i < 24; i++ )
		Q_snprintf( cof.dump + i * 3, sizeof( cof.dump ) - i * 3, "%02X ", code[i] );
}

static void COF_Fail( const char *why )
{
	Q_strncpy( cof.why, why, sizeof( cof.why ));
	cof.ok = false;
}

/*
===============
The client's shader leak

On every map (and every HUD reset) client.dll makes a new Cg context and loads its water shaders into it. It never destroys a
context or a program (and compiles each one twice), so all of them stay until the game runs out of address space. Only the water
object holds these programs, and it fetches new ones right after the new context is made: so the previous context can go. Its
import of cgCreateContext is pointed at a function here that does that. Nothing on disk is changed.
===============
*/
#define COF_FN_MAPRESET		0x1006FE00u	// makes the new context and loads the water again
#define COF_CG_MANAGER		0x10545050u	// its first member is the context

typedef void *(__cdecl *cof_cgcreate_t)( void );
typedef void (__cdecl *cof_cgdestroy_t)( void * );

static cof_cgcreate_t cof_cg_create;
static cof_cgdestroy_t cof_cg_destroy;
static void *cof_cg_context;	// the one the client uses now

static void *__cdecl COF_CgCreateContext( void )
{
	void *old = cof_cg_context;

	cof_cg_context = cof_cg_create();

	if( old && old != cof_cg_context )
	{
		cof_cg_destroy( old );
		gEngfuncs.Con_Reportf( "VR: freed the shaders of the previous map\n" );
	}

	return cof_cg_context;
}

void VR_CofFixLeaks( void )
{
	static const unsigned manager_vars[] = { COF_CG_MANAGER };
	HMODULE client = GetModuleHandleA( "client.dll" );
	HMODULE cg = GetModuleHandleA( "cg.dll" );
	const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)client;
	const IMAGE_NT_HEADERS *nt;
	const IMAGE_IMPORT_DESCRIPTOR *imp;
	uintptr_t base = (uintptr_t)client;
	FARPROC create, destroy;
	DWORD rva, protect;

	if( !client || !cg || !COF_Readable( dos, sizeof( *dos ), false ) || dos->e_magic != IMAGE_DOS_SIGNATURE )
		return;

	create = GetProcAddress( cg, "cgCreateContext" );
	destroy = GetProcAddress( cg, "cgDestroyContext" );
	nt = (const IMAGE_NT_HEADERS *)( base + dos->e_lfanew );

	if( !create || !destroy || !COF_Readable( nt, sizeof( *nt ), false ) || nt->Signature != IMAGE_NT_SIGNATURE )
		return;

	// only for the client.dll this was read from
	if( !COF_CodeRefs( base, COF_FN_MAPRESET, 0x1900, manager_vars, 1 ))
		return;

	rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;

	for( imp = (const IMAGE_IMPORT_DESCRIPTOR *)( base + rva ); rva && imp->Name; imp++ )
	{
		IMAGE_THUNK_DATA *thunk = (IMAGE_THUNK_DATA *)( base + imp->FirstThunk );

		for( ; thunk->u1.Function; thunk++ )
		{
			void *const *context = (void *const *)( base + COF_RVA( COF_CG_MANAGER ));

			if( (uintptr_t)thunk->u1.Function != (uintptr_t)create )
				continue;	// (also once it is ours)

			if( !VirtualProtect( &thunk->u1.Function, sizeof( thunk->u1.Function ), PAGE_READWRITE, &protect ))
				return;

			// a freshly loaded client: take over the context it may have made already
			cof_cg_create = (cof_cgcreate_t)create;
			cof_cg_destroy = (cof_cgdestroy_t)destroy;
			cof_cg_context = COF_Readable( context, sizeof( *context ), false ) ? *context : NULL;
			thunk->u1.Function = (uintptr_t)COF_CgCreateContext;
			VirtualProtect( &thunk->u1.Function, sizeof( thunk->u1.Function ), protect, &protect );
			gEngfuncs.Con_Printf( "VR: the client's shader leak is closed\n" );
			return;
		}
	}
}

static void COF_Resolve( void )
{
	HMODULE h = GetModuleHandleA( "client.dll" );
	const byte *pe;
	uint32_t lfanew, imagebase, imagesize;
	uintptr_t base;
	static const unsigned frame_vars[] = { COF_ARM, COF_SKYDONE, COF_VISFRAME };
	static const unsigned gate_vars[] = { COF_ARM, COF_SKYCOUNT };

	if( h == cof.hmod && ( cof.ok || cof.why[0] ))
		return;

	memset( &cof, 0, sizeof( cof ));
	cof.hmod = h;

	if( !h )
	{
		COF_Fail( "client.dll is not loaded (is this the Cry of Fear folder?)" );
		return;
	}

	base = (uintptr_t)h;
	if( !COF_Readable( (const void *)base, 0x400, false ))
	{
		COF_Fail( "cannot read the client.dll header" );
		return;
	}

	pe = (const byte *)base;
	if( pe[0] != 'M' || pe[1] != 'Z' )
	{
		COF_Fail( "client.dll has no DOS header" );
		return;
	}

	memcpy( &lfanew, pe + 0x3C, 4 );
	if( lfanew > 0x300 || memcmp( pe + lfanew, "PE\0\0", 4 ) || pe[lfanew + 24] != 0x0B || pe[lfanew + 25] != 0x01 )
	{
		COF_Fail( "client.dll is not a 32 bit image" );	// the engine must be the 32 bit build as well
		return;
	}

	memcpy( &imagebase, pe + lfanew + 24 + 28, 4 );
	memcpy( &imagesize, pe + lfanew + 24 + 56, 4 );
	cof.imagebase = imagebase;
	cof.imagesize = imagesize;

	// the header values are only reported: the code byte check below is what decides
	if( !COF_CodeRefs( base, COF_FN_FRAMESTART, 0x40, frame_vars, 3 ))
	{
		COF_Dump( base, COF_FN_FRAMESTART );
		COF_Fail( "frame start function not found where expected (different client.dll build?)" );
		return;
	}

	if( !COF_CodeRefs( base, COF_FN_GATEPASS, 0xA0, gate_vars, 2 ))
	{
		COF_Dump( base, COF_FN_GATEPASS );
		COF_Fail( "gate pass function not found where expected (different client.dll build?)" );
		return;
	}

	cof.base = base;
	cof.arm = (volatile int *)( base + COF_RVA( COF_ARM ));
	cof.inner = (volatile int *)( base + COF_RVA( COF_INNER ));
	cof.skydone = (volatile int *)( base + COF_RVA( COF_SKYDONE ));
	cof.skycount = (volatile int *)( base + COF_RVA( COF_SKYCOUNT ));
	cof.vieworg = (float *)( base + COF_RVA( COF_VIEWORG ));
	cof.frustum = (mplane_t *)( base + COF_RVA( COF_FRUSTUM ));

	if( !COF_Readable( (const void *)cof.arm, 4, true ) || !COF_Readable( (const void *)cof.inner, 4, true )
		|| !COF_Readable( (const void *)cof.skydone, 4, true ) || !COF_Readable( (const void *)cof.skycount, 4, true )
		|| !COF_Readable( cof.vieworg, 12, true ) || !COF_Readable( cof.frustum, sizeof( mplane_t ) * 4, true ))
	{
		COF_Fail( "client.dll data is not writable where expected" );
		return;
	}

	{
		static const unsigned dl_vars[] = { COF_DLIGHTS, COF_DLIGHT_KEY };

		cof.dlights = (float *)( base + COF_RVA( COF_DLIGHTS ));
		cof.lights_ok = COF_CodeRefs( base, COF_FN_DLIGHTALLOC, 0x90, dl_vars, 2 ) && COF_Readable( cof.dlights, 32 * 31 * 4, true );
	}

	{
		static const unsigned dual_vars[] = { COF_DUAL_MODE, COF_VORIGIN };

		cof.secondary = (volatile int *)( base + COF_RVA( COF_SECONDARY ));
		cof.dualname = (char *)( base + COF_RVA( COF_DUAL_NAME ));
		cof.dualmode = (int *)( base + COF_RVA( COF_DUAL_MODE ));
		cof.curweapon = (int **)( base + COF_RVA( COF_CURWEAPON ));
		cof.vangles = (float *)( base + COF_RVA( COF_VANGLES ));
		cof.vorigin = (float *)( base + COF_RVA( COF_VORIGIN ));
		{
			static const unsigned ent_vars[] = { COF_ENT_A, COF_ENT_B };

			cof.slots = (char *)( base + COF_RVA( COF_SLOT_NAMES ));
			cof.ent_a = (float *)( base + COF_RVA( COF_ENT_A ));
			cof.ent_b = (float *)( base + COF_RVA( COF_ENT_B ));
			cof.ent_ok = COF_CodeRefs( base, COF_FN_SECONDARY, 0x1000, ent_vars, 2 )
				&& COF_Readable( cof.ent_a, 24, true ) && COF_Readable( cof.ent_b, 24, true );
		}

		cof.dual_ok = COF_CodeRefs( base, COF_FN_SECONDARY, 0x900, dual_vars, 2 )
			&& COF_Readable( cof.dualname, 64, false ) && COF_Readable( cof.dualmode, 4, false )
			&& COF_Readable( cof.vangles, 12, true ) && COF_Readable( cof.vorigin, 12, true ) && COF_Readable( (void *)cof.secondary, 4, true );
	}

	cof.scrsize = (int *)( base + COF_RVA( COF_SCREENSZ ));
	cof.scr_ok = COF_Readable( cof.scrsize, 8, true );

	// the water shift constant. It sits in read only data, so it is only touched after its code and its value were checked
	{
		static const unsigned water_vars[] = { COF_WATER_OFFSET };
		static const uint32_t water_stock[4] = { 0x00000000u, 0x3D4CCCCDu, 0x00000000u, 0x3D4CCCCDu };

		cof.waterofs = (float *)( base + COF_RVA( COF_WATER_OFFSET ));
		cof.waterobj = (const float *)( base + COF_RVA( COF_WATER_OBJ ));
		cof.water_wr = COF_Readable( cof.waterobj, 32, true );
		cof.water_ok = false;

		if( COF_CodeRefs( base, COF_FN_WATER, 0x800, water_vars, 1 ) && COF_Readable( cof.waterofs, 16, false ) && !memcmp( cof.waterofs, water_stock, 16 ))
		{
			DWORD old = 0;

			if( VirtualProtect( cof.waterofs, 16, PAGE_EXECUTE_READWRITE, &old ))
			{
				memcpy( cof.water_orig, cof.waterofs, sizeof( cof.water_orig ));
				cof.water_ok = true;
			}
		}
	}

	cof.ok = true;
	Q_strncpy( cof.why, "ok", sizeof( cof.why ));
	gEngfuncs.Con_Printf( "VR: client.dll renderer found at %p, per-eye re-arm is available (vr_cof_status)\n", (void *)base );
}

qboolean VR_CofActive( void )
{
	COF_Resolve();
	return cof.ok && vr_cof_rearm.value != 0.0f;
}

static struct
{
	qboolean	valid, omni, phone;
	vec3_t		start, dir, spot;
} hl;

void VR_CofSetHandLight( qboolean valid, qboolean omni, qboolean phone, const float *start, const float *dir, const float *spot )
{
	hl.valid = valid && start && dir && spot;
	hl.omni = omni;
	hl.phone = phone;

	if( hl.valid )
	{
		VectorCopy( start, hl.start );
		VectorCopy( dir, hl.dir );
		VectorCopy( spot, hl.spot );
	}
}

// The game makes its own lights for a held phone, flashlight, flare or lantern (sub_10065260): a spotlight with a
// texture (flashlight2.tga) and small point lights, all at the player's body. Each is an entry in the DLL's
// light array (31 floats: origin 0-2, color 4-5, radius 3, ratio 6, die time 7, key 9, angles 10-12,
// texture name at byte 60). Move them to the hand, and aim the spotlight where the hand points.
static void COF_Relight( void )
{
	int i;
	float now = gp_cl ? (float)gp_cl->time : 0.0f;

	if( !cof.lights_ok || !hl.valid )
		return;

	for( i = 0; i < 32; i++ )
	{
		float *l = cof.dlights + i * 31;
		const char *tex = (const char *)( l + 15 );
		qboolean spot = Q_stristr( tex, "flashlight" ) != NULL;

		if( l[7] < now || l[3] <= 0.0f )
			continue;

		// the game's own lights for a held item are made again every frame, so they only live a moment. A light that lives
		// long is one of the map (candles, lamps, alarms) and is left alone: it used to be pulled into the beam, which
		// showed up as intense yellow and red flashes near the phone
		if( vr_light_life.value > 0.0f && l[7] - now > vr_light_life.value )
			continue;

		// the game leaves the phone's light on when you put the phone away. Nothing of it shines then: the spotlight
		// (gfx/flashlight.tga, the weapons' tacklights use flashlight2.tga) and the small lights around you
		if( !hl.phone && ( l[3] == 60.0f && !tex[0] || ( spot && Q_stristr( tex, "flashlight.tga" ))))
		{
			l[7] = 0.0f;
			l[3] = 0.0f;
			continue;
		}

		// The game makes several lights for a held phone or flashlight depending on what its beams hit, each with its own tint
		// (0.92 0.92 0.51 is a yellow one). Their colour is the three floats 4, 5 and 6. The phone and flashlight shine white:
		// the same brightness, no tint
		if( !hl.omni && vr_light_white.value && ( spot || l[3] == 60.0f || l[3] == 700.0f ))
		{
			float m = Q_max( l[4], Q_max( l[5], l[6] ));

			if( m > 0.01f )
				l[4] = l[5] = l[6] = m;
		}

		if( spot )
		{
			// phone, flashlight and weapon tacklights: their spotlight texture is gfx/flashlight.tga or flashlight2.tga
			VectorCopy( hl.start, l );
			l[10] = -asin( bound( -1.0f, hl.dir[2], 1.0f )) * ( 180.0f / M_PI_F );	// pitch, positive looks down
			l[11] = atan2( hl.dir[1], hl.dir[0] ) * ( 180.0f / M_PI_F );
			l[12] = 0.0f;
		}
		else if( !tex[0] )
		{
			// the glow of a held flare or lantern: the game puts it at the body, move it to the hand
			if( hl.omni )
			{
				vec3_t d;

				VectorSubtract( l, cof.s_org, d );
				if( DotProduct( d, d ) < 200.0f * 200.0f )
					VectorCopy( hl.start, l );
			}
			else if( l[3] == 60.0f )	// small point lights where a beam lands
			{
				VectorCopy( hl.spot, l );
			}
		}
	}
}

static void VR_CofLightDump_f( void )
{
	int i, n = 0;
	float now = gp_cl ? (float)gp_cl->time : 0.0f;

	COF_Resolve();

	if( !cof.ok || !cof.lights_ok )
	{
		gEngfuncs.Con_Printf( "light array not available\n" );
		return;
	}

	for( i = 0; i < 32; i++ )
	{
		const float *l = cof.dlights + i * 31;

		if( l[7] < now || l[3] <= 0.0f )
			continue;

		n++;
		gEngfuncs.Con_Printf( "light %d: origin %.0f %.0f %.0f radius %.0f color %.2f %.2f %.2f angles %.0f %.0f life %.2f key %.0f texture '%s'\n", i, l[0], l[1], l[2], l[3], l[4], l[5], l[6], l[10], l[11], l[7] - now, l[9], (const char *)( l + 15 ));
	}

	gEngfuncs.Con_Printf( "%d active lights, hand light %s\n", n, hl.valid ? ( hl.omni ? "omni" : "spot" ) : "none" );
}

// once per game frame, before the first picture. client.dll has run its frame start by now.
void VR_CofBeginFrame( void )
{
	cof.in_frame = false;

	if( !VR_CofActive())
		return;

	// nothing armed: the frame start did not run (menu, loading, custom renderer off). Leave it alone.
	if( !*cof.arm && !*cof.inner )
	{
		cof.skipped++;
		return;
	}

	cof.s_arm = *cof.arm;
	cof.s_inner = *cof.inner;
	cof.s_skydone = *cof.skydone;
	cof.s_skycount = *cof.skycount;
	memcpy( cof.s_org, cof.vieworg, sizeof( cof.s_org ));
	if( cof.dual_ok )
	{
		memcpy( cof.s_vo, cof.vorigin, sizeof( cof.s_vo ));
		memcpy( cof.s_va, cof.vangles, sizeof( cof.s_va ));
	}
	if( cof.scr_ok )
	{
		cof.s_scr[0] = cof.scrsize[0];
		cof.s_scr[1] = cof.scrsize[1];
	}

	cof.in_frame = true;
	cof.frames++;
}

// The game's water is not a mirror. It copies the finished picture, paints the ripple texture (noise.tga) on the water
// quads, and then draws every water pixel again with the colour it finds a little way "up" the screen:
//   shift = TexOffset.xy * noise.r + TexOffset.zw * noise.g     (stock TexOffset = 0 0.05 0 0.05, so straight up the screen)
// That is fine for a camera that never rolls. A tilted head makes "up the screen" point sideways in the world, so the
// reflection swims. Here the same shift (same length, same ripples) is pointed at the real up of the world instead.
static void COF_WaterShift( const float *eyeangles )
{
	vec3_t f, r, u, tmp;
	float sx, sy, len, texw, texh, k;

	if( !cof.water_ok )
		return;

	if( !eyeangles || vr_cof_watercomp.value == 0.0f )
	{
		if( cof.water_patched )	// back to the stock value
		{
			memcpy( cof.waterofs, cof.water_orig, sizeof( cof.water_orig ));
			cof.water_patched = false;
		}
		return;
	}

	AngleVectors( eyeangles, f, r, u );
	sx = r[2];	// where the world's up (0 0 1) lands on the screen: along the screen's right ...
	sy = u[2];	// ... and along the screen's up
	len = sqrt( sx * sx + sy * sy );

	if( len < 0.25f )	// looking nearly straight up or down: only the roll tells where up is
	{
		VectorSet( tmp, 0.0f, eyeangles[YAW], eyeangles[ROLL] );
		AngleVectors( tmp, f, r, u );
		sx = r[2];
		sy = u[2];
		len = sqrt( sx * sx + sy * sy );
	}

	if( len < 0.01f )
	{
		sx = 0.0f;
		sy = 1.0f;
	}
	else
	{
		sx /= len;
		sy /= len;
	}

	if( vr_cof_watercomp.value < 0.0f )
		sx = -sx;

	// the shift is measured in the water textures' own units, which are a power of two bigger than the picture
	texw = cof.waterobj[3];
	texh = cof.waterobj[4];

	if( !( texw >= 16.0f && texw <= 16384.0f && texh >= 16.0f && texh <= 16384.0f ))
		texw = texh = 1.0f;

	k = 0.05f * bound( 0.0f, vr_cof_waterscale.value, 4.0f );

	// the same length in pixels in both directions
	cof.water_dir[0] = k * sx * texh / texw;
	cof.water_dir[1] = k * sy;

	cof.waterofs[0] = cof.water_dir[0];
	cof.waterofs[1] = cof.water_dir[1];
	cof.waterofs[2] = cof.water_dir[0];
	cof.waterofs[3] = cof.water_dir[1];
	cof.water_patched = true;
}

// Make the three screen-sized textures of the water effect (the copy of the picture, the black and white mask, the refraction
// picture: ids at +20, +24 and +32 of its object, size in floats at +12 and +16) as big as the picture needs. The game makes them
// with plain GL calls, so this is the same thing, without waiting for its own set-up code to run again.
static qboolean COF_GrowWaterTextures( int w, int h )
{
	GLuint *obj = (GLuint *)(uintptr_t)cof.waterobj;
	float *fobj = (float *)(uintptr_t)cof.waterobj;
	const int slots[3] = { 5, 6, 8 };
	float nw = 2.0f, nh = 2.0f;
	GLint prev = 0;
	GLenum err;
	int i;

	while( nw < w ) nw *= 2.0f;
	while( nh < h ) nh *= 2.0f;

	if( nw > 8192.0f || nh > 8192.0f )
		return false;

	for( i = 0; i < 3; i++ )
		if( obj[slots[i]] == 0 )
			return false;

	while( pglGetError( ));	// (nothing of the game's is blamed on this)
	pglGetIntegerv( GL_TEXTURE_BINDING_2D, &prev );

	for( i = 0; i < 3; i++ )
	{
		pglBindTexture( GL_TEXTURE_2D, obj[slots[i]] );
		pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGB, (int)nw, (int)nh, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL );
	}

	pglBindTexture( GL_TEXTURE_2D, prev );
	err = pglGetError();

	if( err != GL_NO_ERROR )
	{
		gEngfuncs.Con_Printf( S_ERROR "VR: the game's screen effect textures could not be made %.0fx%.0f (GL error 0x%X)\n", nw, nh, err );
		return false;
	}

	fobj[3] = nw;
	fobj[4] = nh;
	return true;
}

// The game's screen effects (the water: three copies of the picture and a shader pass over it) copy the picture from the bottom
// left corner of the bound buffer, w * h pixels, with w and h its own idea of the screen size, which is the window (1440). The
// 3D picture of an eye can be bigger than the window (r_scene_scale: the picture is drawn at the resolution of the headset). Then
// the copy only got the bottom left 1440 pixels of it, blown up over the whole picture. That was the zoom that grew with the
// resolution. The copy has to be as big as the picture, and the textures it is copied into have to be that big too: they are
// made once, when the effect is first used, as the next power of two above the screen size. So while a picture bigger than the
// window is drawn, the game is told that its screen is that big, and if its textures are smaller it is made to build them again.
// (The screen size is put back after every picture, see VR_CofAfterPass: the HUD lays itself out from it)
static void COF_FitScreenSize( int w, int h )
{
	volatile byte *ready = (volatile byte *)(uintptr_t)cof.waterobj + 9;
	float texw = 0.0f, texh = 0.0f;
	qboolean built = false;

	if( cof.water_wr )
	{
		texw = cof.waterobj[3];
		texh = cof.waterobj[4];
		built = *ready != 0 && texw >= 16.0f && texw <= 16384.0f && texh >= 16.0f && texh <= 16384.0f;
	}

	// a picture that is not bigger than the window: like always
	if( w <= cof.s_scr[0] && h <= cof.s_scr[1] )
	{
		cof.scrsize[0] = w;
		cof.scrsize[1] = h;
		cof.scr_patched = true;
		return;
	}

	// the effect can only be told a bigger size when its textures can follow
	if( cof.big_failed || !cof.water_wr || w > 8192 || h > 8192 )
	{
		cof.scrsize[0] = Q_min( w, cof.s_scr[0] );
		cof.scrsize[1] = Q_min( h, cof.s_scr[1] );
		cof.scr_patched = true;
		return;
	}

	cof.scrsize[0] = w;
	cof.scrsize[1] = h;
	cof.scr_patched = true;

	if( !built )
		return;	// not made yet (or the effect is off): it is made, at this size, when it is first used

	if( texw >= w && texh >= h )
	{
		if( cof.big_told_w != w )
		{
			cof.big_told_w = w;
			gEngfuncs.Con_Printf( "VR: the game's screen effects work at the full %dx%d of the picture (their textures are %.0fx%.0f)\n", w, h, texw, texh );
		}

		return;
	}

	// built for the window: make them as big as the picture
	if( !COF_GrowWaterTextures( w, h ))
	{
		cof.big_failed = true;
		gEngfuncs.Con_Printf( S_ERROR "VR: the game's screen effects would not grow to %dx%d (textures stay %.0fx%.0f): they are kept at the window's size, the picture may look zoomed\n", w, h, texw, texh );
		cof.scrsize[0] = Q_min( w, cof.s_scr[0] );
		cof.scrsize[1] = Q_min( h, cof.s_scr[1] );
		return;
	}

	cof.big_told_w = w;
	gEngfuncs.Con_Printf( "VR: the game's screen effects were grown from %.0fx%.0f to %.0fx%.0f for the %dx%d picture\n", texw, texh, cof.waterobj[3], cof.waterobj[4], w, h );
}

// The game's water shader (cgshaders/water_fp.cg) normally looks up the finished picture a fixed distance "up the screen" from
// every water pixel. A fixed distance on the screen is a different height in the world depending on how far away the water
// pixel is and where you look, so the reflection slid around with your head. The new shader works from the direction of the
// view ray instead: far water is a true mirror (it shows the world in the direction of the ray mirrored about the water, which is
// the same direction in the world wherever you stand and however you turn), water close to you shows the point a fixed height
// straight above it. It needs the view for that: it is handed over in the texture the shader has on unit 1 ("Identity", which
// the old shader never used), four RGBA float texels:
//   0: z of the view's forward, right and up axis, marker (7777 = valid)
//   1: tangent of the view ray at the screen's left edge and its change per texture u, same for the bottom edge and v
//   2: height of the close reflection, eye height above the water, 1 / (change per u), 1 / (change per v)
//   3: ripple size, distance where the mirror starts, size of the picture in u and v
// Anything missing (old shader, no water, eye under the water) leaves the marker at 0 and the shader does the old screen shift.
#define COF_GL_RGBA32F		0x8814
#define COF_GL_TEXTURE_WIDTH	0x1000
#define COF_WDATA_TEXELS	4

static void COF_WaterUpload( const float *params16 )
{
	GLuint id;
	GLint old = 0, wdt = 0;
	float zero[16] = { 0 };
	const float *data = params16 ? params16 : zero;

	if( cof.waterw_failed || !cof.waterobj || !COF_Readable( cof.waterobj, 48, false ))
		return;

	id = ((const GLuint *)cof.waterobj)[9];	// the "identity" texture the game made for the shader's unit 1

	if( !id || !pglIsTexture( id ))
		return;

	pglGetError();	// forget older errors
	pglGetIntegerv( GL_TEXTURE_BINDING_2D, &old );
	pglBindTexture( GL_TEXTURE_2D, id );
	pglGetTexLevelParameteriv( GL_TEXTURE_2D, 0, COF_GL_TEXTURE_WIDTH, &wdt );

	if( wdt != COF_WDATA_TEXELS )
	{
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		pglTexImage2D( GL_TEXTURE_2D, 0, COF_GL_RGBA32F, COF_WDATA_TEXELS, 1, 0, GL_RGBA, GL_FLOAT, data );
	}
	else pglTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, COF_WDATA_TEXELS, 1, GL_RGBA, GL_FLOAT, data );

	pglBindTexture( GL_TEXTURE_2D, old );

	if( pglGetError() != GL_NO_ERROR )
	{
		cof.waterw_failed = true;
		cof.waterw_on = false;
		gEngfuncs.Con_Printf( "VR: the per pixel water data texture could not be made (float textures?), the plain water shift is used\n" );
		return;
	}

	cof.waterw_on = ( params16 != NULL );
}

// after R_SetupGL of every picture: hand the water shader this picture's view
void VR_CofWaterParams( void )
{
	vec3_t f, r, u;
	float tl, tr_, tb, tt, texw, texh, rx, ry, eh, wz, best = 1e30f, d[16];
	const cl_entity_t *e;
	qboolean found = false;
	unsigned int i, n;

	if( !cof.in_frame || !cof.ok || !cof.water_ok || vr_cof_waterworld.value == 0.0f || cof.waterw_failed )
		return;

	if( !cof.want_valid || cof.want_sz[0] <= 0 || cof.want_sz[1] <= 0 || !cof.waterobj || !COF_Readable( cof.waterobj, 48, false ))
		goto none;

	texw = cof.waterobj[3];
	texh = cof.waterobj[4];

	if( !( texw >= 16.0f && texw <= 16384.0f && texh >= 16.0f && texh <= 16384.0f ))
		goto none;

	// the water the game draws: entities with skin -3, a flat rectangle just above the top of their box (see the water pass)
	n = tr.max_entities < 1024 ? tr.max_entities : 1024;

	for( i = 0; tr.entities && i < n; i++ )
	{
		float dx, dy, score;

		e = &tr.entities[i];

		if( e->curstate.skin != (short)0xFFFD )
			continue;

		if( !( e->curstate.maxs[0] > e->curstate.mins[0] && e->curstate.maxs[1] > e->curstate.mins[1] ))
			continue;

		wz = e->curstate.maxs[2] + 1.0f;

		if( wz > RI.rvp.vieworigin[2] - 1.0f )	// the eye is not above this water
			continue;

		dx = Q_max( Q_max( e->curstate.mins[0] - RI.rvp.vieworigin[0], RI.rvp.vieworigin[0] - e->curstate.maxs[0] ), 0.0f );
		dy = Q_max( Q_max( e->curstate.mins[1] - RI.rvp.vieworigin[1], RI.rvp.vieworigin[1] - e->curstate.maxs[1] ), 0.0f );
		score = dx * dx + dy * dy + ( RI.rvp.vieworigin[2] - wz ) * 0.001f;

		if( score < best )
		{
			best = score;
			cof.waterw_z = wz;
			found = true;
		}
	}

	if( !found )
		goto none;

	eh = RI.rvp.vieworigin[2] - cof.waterw_z;
	cof.waterw_h = eh;

	if( eh < 2.0f )
		goto none;

	// the picture's view rays: forward + X * right + Y * up, X and Y from the eye's frustum (the one the projection is made from)
	AngleVectors( RI.rvp.viewangles, f, r, u );

	if( !VR_GetEyeFrustum( &tl, &tr_, &tt, &tb ))
	{
		tr_ = tan( RI.rvp.fov_x * M_PI_F / 360.0f );
		tl = -tr_;
		tt = tan( RI.rvp.fov_y * M_PI_F / 360.0f );
		tb = -tt;
	}

	rx = (float)cof.want_sz[0] / texw;	// the picture covers 0..rx, 0..ry of the water textures
	ry = (float)cof.want_sz[1] / texh;

	if( rx <= 0.0f || ry <= 0.0f || tr_ - tl < 0.01f || tt - tb < 0.01f )
		goto none;

	d[0] = f[2];	d[1] = r[2];	d[2] = u[2];	d[3] = 7777.0f;
	d[4] = tl;	d[5] = ( tr_ - tl ) / rx;
	d[6] = tb;	d[7] = ( tt - tb ) / ry;
	d[8] = bound( 0.0f, vr_cof_waterheight.value, 200.0f );
	d[9] = eh;
	d[10] = 1.0f / d[5];
	d[11] = 1.0f / d[7];
	d[12] = bound( 0.0f, vr_cof_waterripple.value, 0.2f );
	d[13] = bound( 20.0f, vr_cof_watermirror.value, 5000.0f );
	d[14] = rx;
	d[15] = ry;

	COF_WaterUpload( d );
	return;

none:
	if( cof.waterw_on )	// the shader must not go on using the last picture's numbers
		COF_WaterUpload( NULL );
}

// around the game's transparent pass (pfnDrawTransparentTriangles): the water effect lives in it and wants the size of the picture
void VR_CofScreenBegin( void )
{
	if( cof.in_frame && cof.scr_ok && cof.want_valid && cof.s_scr[0] > 0 )
	{
		cof.scrsize[0] = cof.want_sz[0];
		cof.scrsize[1] = cof.want_sz[1];
		cof.scr_patched = true;
	}
}

void VR_CofScreenEnd( void )
{
	if( cof.in_frame && cof.scr_ok && cof.s_scr[0] > 0 )
	{
		cof.scrsize[0] = cof.s_scr[0];
		cof.scrsize[1] = cof.s_scr[1];
	}
}

// after every R_RenderScene of a VR frame: the game's screen size is the window's again for everything that is not a 3D picture
void VR_CofAfterPass( void )
{
	if( cof.in_frame && cof.scr_ok && cof.scr_patched && cof.s_scr[0] > 0 )
	{
		cof.scrsize[0] = cof.s_scr[0];
		cof.scrsize[1] = cof.s_scr[1];
	}

	cof.scr_patched = false;
}

// before every R_RenderScene of a VR frame, after the engine built RI.frustum
void VR_CofBeforePass( const void *frustum_planes, const float *eyeorigin, const float *eyeangles )
{
	const mplane_t *planes = (const mplane_t *)frustum_planes;

	if( !cof.in_frame || !cof.ok )
		return;

	// arm the one-shot gate again, with exactly what the frame start left behind
	*cof.arm = cof.s_arm;
	*cof.inner = cof.s_inner;
	*cof.skydone = cof.s_skydone;
	*cof.skycount = cof.s_skycount;

	if( vr_cof_eyeorigin.value != 0.0f && eyeorigin )
		memcpy( cof.vieworg, eyeorigin, sizeof( float ) * 3 );

	if( cof.dual_ok && vr_cof_eyeangles.value != 0.0f )
	{
		if( eyeorigin )
			memcpy( cof.vorigin, eyeorigin, sizeof( float ) * 3 );

		if( eyeangles )
			memcpy( cof.vangles, eyeangles, sizeof( float ) * 3 );
	}

	if( vr_cof_frustum.value != 0.0f && planes )
		memcpy( cof.frustum, planes, sizeof( mplane_t ) * 4 );	// left, right, bottom, top: the engine and the DLL both use inward normals

	COF_Relight();
	COF_WaterShift( eyeangles );

	// the game's screen effects copy the picture from the bottom left corner of what is bound, at the size of the game's
	// screen. The size is made the size of the picture that is being drawn (see COF_FitScreenSize)
	if( cof.scr_ok && vr_cof_watersize.value != 0.0f && cof.s_scr[0] > 0 && cof.s_scr[1] > 0 )
	{
		int w = 0, h = 0;

		// the size of the buffer the 3D picture is drawn into: the scene buffer (r_scene_scale), or the window. (VR_GetPassSize is
		// only the eyes' own buffers' size, which is 0 when the picture is drawn into the scene buffer, as it is by default)
		GL_GetSceneTargetSize( &w, &h );

		if( w > 0 && h > 0 )
		{
			COF_FitScreenSize( w, h );

			// not told to the game yet: only the game's transparent pass (where the water effect is) is told, see VR_CofScreenBegin.
			// Its other code that reads the screen size (the lights, the HUD) goes on seeing the window's
			cof.want_sz[0] = cof.scrsize[0];
			cof.want_sz[1] = cof.scrsize[1];
			cof.want_valid = true;
			cof.scrsize[0] = cof.s_scr[0];
			cof.scrsize[1] = cof.s_scr[1];
		}
	}

	cof.last_pass_arm = *cof.arm;
	cof.last_pass_inner = *cof.inner;
	cof.passes++;
}

qboolean VR_CofFrameArmed( void )
{
	return cof.in_frame;
}

void VR_CofEndFrame( void )
{
	if( cof.in_frame && cof.ok && vr_cof_eyeorigin.value != 0.0f )
		memcpy( cof.vieworg, cof.s_org, sizeof( cof.s_org ));

	if( cof.in_frame && cof.ok && cof.dual_ok && vr_cof_eyeangles.value != 0.0f )
	{
		memcpy( cof.vorigin, cof.s_vo, sizeof( cof.s_vo ));
		memcpy( cof.vangles, cof.s_va, sizeof( cof.s_va ));
	}

	if( cof.waterw_on )	// the flat game (and the next frame's first picture) must not see this frame's numbers
		COF_WaterUpload( NULL );

	if( cof.water_patched )
	{
		memcpy( cof.waterofs, cof.water_orig, sizeof( cof.water_orig ));
		cof.water_patched = false;
	}

	if( cof.in_frame && cof.scr_ok && cof.s_scr[0] > 0 )
	{
		cof.scrsize[0] = cof.s_scr[0];
		cof.scrsize[1] = cof.s_scr[1];
	}

	cof.in_frame = false;
}

static void VR_CofStatus_f( void )
{
	COF_Resolve();

	gEngfuncs.Con_Printf( "client.dll renderer hook: %s\n", cof.why[0] ? cof.why : "not checked yet" );
	if( cof.hmod )
		gEngfuncs.Con_Printf( "  module %p, header image base 0x%08X, image size 0x%X\n", (void *)cof.hmod, cof.imagebase, cof.imagesize );
	if( !cof.ok )
	{
		if( cof.dump[0] )
			gEngfuncs.Con_Printf( "  first bytes of the function the notes expected: %s\n", cof.dump );
		return;
	}

	gEngfuncs.Con_Printf( "  dual weapon hook: %s\n", cof.dual_ok ? "found" : "NOT found" );
	gEngfuncs.Con_Printf( "  water shift hook: %s, last direction on screen %.3f %.3f\n", cof.water_ok ? "found" : "NOT found (different client.dll build)", cof.water_dir[0], cof.water_dir[1] );
	gEngfuncs.Con_Printf( "  base %p, re-arm %s, frustum %s, eye origin %s\n", (void *)cof.base,
		vr_cof_rearm.value ? "on" : "off", vr_cof_frustum.value ? "on" : "off", vr_cof_eyeorigin.value ? "on" : "off" );
	gEngfuncs.Con_Printf( "  frames armed %d, passes re-armed %d, frames skipped (nothing armed) %d\n", cof.frames, cof.passes, cof.skipped );
	gEngfuncs.Con_Printf( "  now: arm %d, inner %d, sky entities waiting %d, last snapshot arm %d inner %d skyentities %d\n",
		*cof.arm, *cof.inner, *cof.skycount, cof.s_arm, cof.s_inner, cof.s_skycount );
	gEngfuncs.Con_Printf( "  screen effect size: patch %s, writable object %s, window size %d x %d, the game's screen size now %d x %d\n",
		cof.scr_ok ? "possible" : "NOT possible", cof.water_wr ? "yes" : "NO", cof.s_scr[0], cof.s_scr[1], cof.scr_ok ? cof.scrsize[0] : 0, cof.scr_ok ? cof.scrsize[1] : 0 );
	gEngfuncs.Con_Printf( "  water in the world (vr_cof_waterworld): %s, view data given to the shader this frame: %s%s, last water height %.1f, eye above it %.1f\n",
		vr_cof_waterworld.value ? "on" : "off", cof.waterw_on ? "yes" : "no", cof.waterw_failed ? " (the data texture could not be made)" : "", cof.waterw_z, cof.waterw_h );
	if( cof.water_wr )
		gEngfuncs.Con_Printf( "  screen effect textures: %.0f x %.0f, ready flag %d, grown by me %s, gave up %s\n", cof.waterobj[3], cof.waterobj[4],
			(int)*((const byte *)cof.waterobj + 9), cof.big_told_w ? "yes" : "no", cof.big_failed ? "YES" : "no" );
	if( cof.frames == 0 && cof.skipped > 10 )
		gEngfuncs.Con_Printf( "  the DLL never arms its pass before our picture is drawn: send me this line\n" );
}

#else

qboolean VR_CofActive( void ) { return false; }
void VR_CofBeginFrame( void ) { }
qboolean VR_CofFrameArmed( void ) { return false; }
void VR_CofBeforePass( const void *frustum_planes, const float *eyeorigin, const float *eyeangles ) { }
void VR_CofEndFrame( void ) { }
void VR_CofAfterPass( void ) { }
void VR_CofWaterParams( void ) { }
void VR_CofFixLeaks( void ) { }
void VR_CofScreenBegin( void ) { }
void VR_CofScreenEnd( void ) { }
void VR_CofSetHandLight( qboolean valid, qboolean omni, qboolean phone, const float *start, const float *dir, const float *spot ) { }

static void VR_CofStatus_f( void )
{
	gEngfuncs.Con_Printf( "client.dll renderer hook: Windows only\n" );
}

static void VR_CofLightDump_f( void ) { }

#endif

// The DLL splits the depth buffer: world 0.0-0.8, sky entities 0.8-0.9, sky cube 0.9-1.0
// (glDepthRange calls in sub_1005F3A0 / sub_10063780). The stock engine draws the world over the whole
// 0-1 range, so every world surface farther than about 40 units is "behind" the sky cube and hidden by it.
// That is the radius around you in which textures show. Drawing the engine's world in 0-0.8 as well fixes it.
float VR_CofDepthMax( void )
{
	float v = vr_cof_depth.value;

#if defined( _WIN32 )
	COF_Resolve();
	if( !cof.ok )
		return 1.0f;
#else
	return 1.0f;
#endif
	return ( v > 0.1f && v < 1.0f ) ? v : 1.0f;
}

// while the game draws its own normal triangles in an eye pass, its secondary view (the dual weapon, always in front of the
// body and turning with the mouse) must not be drawn: the copy that follows your left hand is drawn by VR_CofDrawDual
void VR_CofHideSecondary( qboolean hide )
{
#if defined( _WIN32 )
	// mode 2 is the arm that falls over when you die: not shown in VR (vr_hide_death_arm)
	if( !cof.ok || !cof.dual_ok || ( *cof.dualmode != 3 && !( *cof.dualmode == 2 && vr_hide_death_arm.value )))
	{
		cof.hid_secondary = -1;
		return;
	}

	if( hide )
	{
		cof.hid_secondary = *cof.secondary;
		*cof.secondary = 0;
	}
	else if( cof.hid_secondary >= 0 )
	{
		*cof.secondary = cof.hid_secondary;
		cof.hid_secondary = -1;
	}
#endif
}

qboolean VR_CofHideDeathArm( void )
{
#if defined( _WIN32 )
	return cof.ok && cof.dual_ok && vr_hide_death_arm.value && *cof.dualmode == 2;
#else
	return false;
#endif
}

// the weapon in the left hand of a dual wield: the game draws it itself, in its "secondary view" (see COF_SECONDARY)
static qboolean COF_DualModelInner( char *out, int size )
{
#if defined( _WIN32 )
	COF_Resolve();

	// the game hides the left weapon for a moment while a door is used; it stays drawn through that short time
	static double last_seen;
	static char last_name[64];
	// the real clock: the game's own time restarts when a door loads the next part of the map
	double now = gp_host ? gp_host->realtime : 0.0;
	static int last_mode = -99;
	int server_state = -1;

	if( !cof.ok || !cof.dual_ok )
		return false;


	// The game itself knows whether a dual wield is going (the weapon in the player's hand is "weapon_dualweapon": the engine
	// publishes that as vr_in_dual_srv, 1 = yes). It is only used to say YES where the guess below says no (a slow change of
	// weapons made the guess give up on a dual wield that was really going), never to say no: the guess alone decided that
	// until now, and it works for the stale messages after a save is loaded
	{
		static cvar_t *srv;

		if( !srv )
			srv = gEngfuncs.pfnGetCvarPointer( "vr_in_dual_srv" );

		server_state = ( srv && srv->value > 0.5f ) ? 1 : (( srv && srv->value > -0.5f ) ? 0 : -1 );
	}

	if( vr_dual_dbg.value && *cof.dualmode != last_mode )
		gEngfuncs.Con_Printf( "VR dual: the game's dual wield mode is now %d, left weapon '%s', the game itself says dual wield: %s\n", *cof.dualmode, cof.dualname, server_state > 0 ? "yes" : ( server_state == 0 ? "no" : "not known" ));

	last_mode = *cof.dualmode;

	// a weapon held with two hands leaves no hand for another weapon. After a save was loaded the game can still say "dual
	// wield" with a shotgun in the right hand: that is ignored here, so the universal left hand is back at once
	// After a save was loaded the game can keep saying "dual wield" when the weapon in the right hand is changed (it is only
	// cleared properly when you dual wield again). The pair of weapons is remembered when a dual wield is first seen: if the
	// right hand then holds something else, the left weapon is not shown, and the right trigger shoots again
	{
		static char pair_left[64], pair_right[64];
		static double pair_since;
		static qboolean pair_ok;

		if( *cof.dualmode == 3 && Q_strlen( cof.dualname ) >= 2 )
		{
			const char *rw = VR_CurrentWeaponModel();

			if( !pair_ok || Q_stricmp( pair_left, cof.dualname ))
			{
				Q_strncpy( pair_left, cof.dualname, sizeof( pair_left ));
				Q_strncpy( pair_right, rw, sizeof( pair_right ));
				pair_since = now;
				pair_ok = true;
			}
			else if( now - pair_since < 1.5 )
				Q_strncpy( pair_right, rw, sizeof( pair_right ));	// the game is still putting its weapons in the hands
			else if( rw[0] && pair_right[0] && Q_stricmp( pair_right, rw ) && server_state != 1 )
				return false;
		}
		else
			pair_ok = false;
	}

	if( *cof.dualmode == 3 && Q_strlen( cof.dualname ) >= 2 && !VR_ReloadWeaponTwoHanded( ))
	{
		Q_strncpy( last_name, cof.dualname, sizeof( last_name ));
		last_seen = now;
		Q_strncpy( out, cof.dualname, size );
		return true;
	}

	return false;
#else
	return false;
#endif
}

// Is the scripted ladder climb of the game running? Its camera entity (the game's own ViewEntity message, cleared by "finishladder") plays
// a ladder_climb animation; the climb goes up or down with the forward or back button, which the player is frozen for
// for vr_debug_move: what the game's ladder camera entity is
void VR_CofLadderInfo( char *out, size_t size )
{
	out[0] = 0;
#if defined( _WIN32 )
	{
		cl_entity_t * const *slot;
		const cl_entity_t *e;

		if( !cof.ok )
			return;

		slot = ( cl_entity_t * const * )( cof.base + COF_RVA( COF_LADDERCAM ));

		if( !COF_Readable( slot, sizeof( *slot ), false ) || !*slot )
			return;

		e = *slot;

		if( !COF_Readable( e, sizeof( cl_entity_t ), false ))
			return;

		Q_snprintf( out, size, "camera entity %d '%s' at %.0f %.0f %.0f, effects 0x%x, rendermode %d, renderamt %d, scale %.2f, framerate %.2f",
			e->index, e->model ? e->model->name : "(no model)", e->origin[0], e->origin[1], e->origin[2], e->curstate.effects,
			e->curstate.rendermode, e->curstate.renderamt, e->curstate.scale, e->curstate.framerate );
	}
#endif
}

qboolean VR_CofLadderActive( char *anim, size_t size )
{
#if defined( _WIN32 )
	cl_entity_t * const *slot;
	const cl_entity_t *e;
	studiohdr_t *hdr;
	mstudioseqdesc_t *sd;
	int seq;

	if( anim && size ) anim[0] = 0;

	if( !cof.ok )
		return false;

	slot = ( cl_entity_t * const * )( cof.base + COF_RVA( COF_LADDERCAM ));

	if( !COF_Readable( slot, sizeof( *slot ), false ) || !*slot )
		return false;

	e = *slot;

	if( !COF_Readable( e, sizeof( cl_entity_t ), false ) || !e->model || e->model->type != mod_studio )
		return false;

	hdr = (studiohdr_t *)gEngfuncs.Mod_Extradata( mod_studio, e->model );
	seq = e->curstate.sequence;

	if( !hdr || seq < 0 || seq >= hdr->numseq )
		return false;

	sd = (mstudioseqdesc_t *)((byte *)hdr + hdr->seqindex );

	if( anim && size )
		Q_strncpy( anim, sd[seq].label, size );

	return Q_stristr( sd[seq].label, "climb" ) != NULL;
#else
	return false;
#endif
}

// the game says it is a dual wield (whatever the mod makes of it)
qboolean VR_CofDualRaw( void )
{
#if defined( _WIN32 )
	return cof.ok && cof.dual_ok && *cof.dualmode == 3;
#else
	return false;
#endif
}

static qboolean cof_dual_dump;

static void VR_DualStatus_f( void )
{
	cof_dual_dump = true;
}

qboolean VR_CofDualModel( char *out, int size )
{
	qboolean result = COF_DualModelInner( out, size );

	if( cof_dual_dump )
	{
		cvar_t *srv = gEngfuncs.pfnGetCvarPointer( "vr_in_dual_srv" );
		const char *rw = VR_CurrentWeaponModel();

		cof_dual_dump = false;
#if defined( _WIN32 )
		gEngfuncs.Con_Printf( "VR dual status: the game says mode %d, left weapon '%s'; the game itself (server) says dual wield: %s; right hand: '%s'\n",
			cof.ok && cof.dual_ok ? *cof.dualmode : -1, cof.ok ? cof.dualname : "", !srv ? "not known" : ( srv->value > 0.5f ? "yes" : ( srv->value > -0.5f ? "no" : "not known" )),
			rw ? rw : "" );
#else
		gEngfuncs.Con_Printf( "VR dual status: only on Windows (right hand: '%s', the game itself says: %s)\n", rw ? rw : "", !srv ? "not known" : ( srv->value > 0.5f ? "yes" : "no" ));
#endif
		gEngfuncs.Con_Printf( "  the right weapon is held with two hands: %s; vr_dual %g, vr_dual_own %g, vr_dual_builtin %g\n",
			VR_ReloadWeaponTwoHanded() ? "yes" : "no", gEngfuncs.pfnGetCvarFloat( "vr_dual" ), gEngfuncs.pfnGetCvarFloat( "vr_dual_own" ), gEngfuncs.pfnGetCvarFloat( "vr_dual_builtin" ));
		gEngfuncs.Con_Printf( "  VR counts it as a dual wield: %s%s%s\n", result ? "YES, left weapon " : "no", result ? out : "", "" );
	}

	return result;
}

// what is in hotkey slot 1..3 (the weapon's name without the "weapon_"), empty when nothing
qboolean VR_CofSlotName( int slot, char *out, size_t size )
{
	out[0] = 0;
#if defined( _WIN32 )
	if( !cof.ok || !cof.slots || slot < 1 || slot > 3 )
		return false;

	if( !COF_Readable( cof.slots + ( slot - 1 ) * 128, 128, false ))
		return false;

	Q_strncpy( out, cof.slots + ( slot - 1 ) * 128, Q_min( size, (size_t)127 ));
	out[Q_min( size, (size_t)127 ) - 1] = 0;

	if( !Q_strnicmp( out, "weapon_", 7 ))
		memmove( out, out + 7, strlen( out + 7 ) + 1 );

	return out[0] != 0;
#else
	return false;
#endif
}


// only shooting plays on the left weapon of a dual wield. Idle, draw, melee, reload hold the first idle pose.
// (The weapon is a plain cl_entity_t inside client.dll, so its animation can be set right here before it is drawn.)
// "v_glock" from "models/weapons/glock/v_glock.mdl"
static void COF_ModelKey( const char *name, char *out, size_t size )
{
	const char *p = name, *q;
	char *dot;

	for( q = name; *q; q++ )
		if( *q == '/' || *q == '\\' ) p = q + 1;

	Q_strncpy( out, p, size );
	dot = Q_strrchr( out, '.' );

	if( dot ) *dot = 0;
}

// the remembered idle label of a weapon, or false
static qboolean COF_IdleLookup( const char *key, char *label, size_t size )
{
	const char *p = vr_dual_idle_list.string;
	size_t klen = Q_strlen( key );

	while( *p )
	{
		const char *end = Q_strchr( p, '+' );
		size_t len = end ? (size_t)( end - p ) : Q_strlen( p );

		if( len > klen + 1 && !Q_strnicmp( p, key, klen ) && p[klen] == '=' )
		{
			size_t n = Q_min( len - klen - 1, size - 1 );

			memcpy( label, p + klen + 1, n );
			label[n] = 0;
			return true;
		}

		if( !end ) break;
		p = end + 1;
	}

	return false;
}

static void COF_IdleRemember( const char *key, const char *label )
{
	char old[40], out[256], tok[96];
	const char *p = vr_dual_idle_list.string;

	if( COF_IdleLookup( key, old, sizeof( old )) && !Q_stricmp( old, label ))
		return;

	out[0] = 0;

	// the other weapons stay
	while( *p )
	{
		const char *end = Q_strchr( p, '+' );
		size_t len = end ? (size_t)( end - p ) : Q_strlen( p );
		size_t klen = Q_strlen( key );

		if( len && !( len > klen && !Q_strnicmp( p, key, klen ) && p[klen] == '=' ) && Q_strlen( out ) + len + 2 < sizeof( out ))
		{
			if( out[0] ) Q_strncat( out, "+", sizeof( out ));
			Q_strncpy( tok, p, Q_min( len + 1, sizeof( tok )));
			Q_strncat( out, tok, sizeof( out ));
		}

		if( !end ) break;
		p = end + 1;
	}

	if( Q_strlen( out ) + Q_strlen( key ) + Q_strlen( label ) + 3 < sizeof( out ))
	{
		if( out[0] ) Q_strncat( out, "+", sizeof( out ));
		Q_strncat( out, key, sizeof( out ));
		Q_strncat( out, "=", sizeof( out ));
		Q_strncat( out, label, sizeof( out ));
		gEngfuncs.Cvar_Set( "vr_dual_idle_list", out );
	}
}

// an idle that is a held pose, not a sprint or a fidget (sprint_idle is no idle)
static qboolean COF_TrueIdle( const char *label )
{
	return VR_IsIdleLabel( label ) && !Q_stristr( label, "sprint" ) && !Q_stristr( label, "fidget" );
}

static void COF_FreezeDualAnim( cl_entity_t *e, qboolean remap )
{
	// the idle the game itself uses for the left weapon, remembered per model
	static struct { const void *model; int idle; } known[8];
	static int known_next;
	static qboolean seen_action;
	studiohdr_t *hdr;
	mstudioseqdesc_t *sd;
	int i, seq = e->curstate.sequence, slot = -1, idle = -1;

	if( !e->model || e->model->type != mod_studio )
		return;

	hdr = (studiohdr_t *)gEngfuncs.Mod_Extradata( mod_studio, e->model );

	// the sleeve of this weapon's arm is taken out of the model, as the game draws it itself (see VR_HideModelMeshes)
	VR_HideModelMeshes( hdr );

	if( !hdr || seq < 0 || seq >= hdr->numseq )
		return;

	sd = (mstudioseqdesc_t *)((byte *)hdr + hdr->seqindex );

	for( i = 0; i < 8; i++ )
	{
		if( known[i].model == e->model )
		{
			slot = i;
			break;
		}
	}

	if( VR_DualAnimPlays( sd[seq].label ))
	{
		// an attack was seen: from now on the idle the game returns to is the real one for the left hand
		seen_action = true;

		// an earlier hold set the rate to 0; the shot must run
		if( e->curstate.framerate <= 0.0f )
			e->curstate.framerate = 1.0f;

		return;
	}

	// the game's own idle for the left weapon (a different pose than the right hand's: the switchblade is turned
	// blade down, for example) stays as it is, held on its first frame
	if( COF_TrueIdle( sd[seq].label ))
	{
		char key[48], label[40];

		COF_ModelKey( e->model->name, key, sizeof( key ));

		// Right after a save was loaded the game shows an idle that is not the one of the left hand (the knife is held the
		// way of the right hand until the first attack). The idle that was learned after a real attack wins over it
		if( remap && COF_IdleLookup( key, label, sizeof( label )) && Q_stricmp( label, sd[seq].label ))
		{
			for( i = 0; i < hdr->numseq; i++ )
			{
				if( !Q_stricmp( sd[i].label, label ) && COF_TrueIdle( sd[i].label ))
				{
					e->curstate.sequence = i;
					e->curstate.frame = 0.0f;
					e->curstate.framerate = 0.0f;
					return;
				}
			}
		}

		// an idle is only learned once an attack was seen, never from the first state after a load
		if( seen_action )
		{
			if( slot < 0 )
			{
				slot = known_next++ & 7;
				known[slot].model = e->model;
			}

			if( known[slot].idle != seq )
				COF_IdleRemember( key, sd[seq].label );

			known[slot].idle = seq;
		}

		if( vr_dual_dbg.value )
		{
			static double next_print;

			if( gp_host->realtime > next_print )
			{
				next_print = gp_host->realtime + 1.0;
				gEngfuncs.Con_Printf( "VR dual: left weapon '%s' plays '%s' (sequence %d, attack seen %s)\n", e->model->name, sd[seq].label, seq, seen_action ? "yes" : "no" );
			}
		}

		e->curstate.frame = 0.0f;
		e->curstate.framerate = 0.0f;
		return;
	}

	// anything else that is held (drawing, a swing, reloading) shows the game's idle at once, so the weapon is in its
	// place from the first frame: the one known from before, else the idle that looks like a dual one, else the first
	if( slot >= 0 )
		idle = known[slot].idle;

	// remembered from an earlier session
	if( idle < 0 )
	{
		char key[48], label[40];

		COF_ModelKey( e->model->name, key, sizeof( key ));

		if( COF_IdleLookup( key, label, sizeof( label )))
		{
			for( i = 0; i < hdr->numseq; i++ )
			{
				if( !Q_stricmp( sd[i].label, label ))
				{
					idle = i;
					break;
				}
			}
		}
	}

	if( idle < 0 )
	{
		for( i = 0; i < hdr->numseq; i++ )
		{
			if( !COF_TrueIdle( sd[i].label ))
				continue;

			if( Q_stristr( sd[i].label, "test" ) || Q_stristr( sd[i].label, "dual" ) || Q_stristr( sd[i].label, "left" ) || Q_stristr( sd[i].label, "onehand" ) || Q_stristr( sd[i].label, "p2" ))
			{
				idle = i;
				break;
			}

			if( idle < 0 )
				idle = i;
		}
	}

	if( idle < 0 )
		return;

	e->curstate.sequence = idle;
	e->curstate.frame = 0.0f;
	e->curstate.framerate = 0.0f;
}

// draw that weapon at the left hand. In this mode the game does NOT use the view origin and angles for it: the weapon is a
// whole entity inside client.dll, and its position comes from the game's own view calculation, once per frame. So the
// entity's origin and angles are written here, right before it is drawn, and put back afterwards
// The animation of the left weapon when this renderer draws it. An attack plays the way the game has it. Everything else is the
// idle of the LEFT hand, on its first frame, which is told here, never learned (and never written to the saved list): the built-in
// idle of the weapon, else the one in the saved list, else the one that looks like a dual one. Returns true while an attack plays
static qboolean COF_SelfAnim( cl_entity_t *e )
{
	static const struct { const char *key, *label; } defaults[] =
	{
		{ "v_p345", "idletest" }, { "v_glock", "idle1" }, { "v_switchblade", "p2idle" }, { "v_branch", "idle_onehand" },
	};
	studiohdr_t *hdr;
	mstudioseqdesc_t *sd;
	char key[48], label[40];
	int i, seq = e->curstate.sequence, idle = -1;

	if( !e->model || e->model->type != mod_studio )
		return false;

	hdr = (studiohdr_t *)gEngfuncs.Mod_Extradata( mod_studio, e->model );

	if( !hdr || hdr->numseq <= 0 )
		return false;

	sd = (mstudioseqdesc_t *)((byte *)hdr + hdr->seqindex );

	if( seq >= 0 && seq < hdr->numseq && VR_DualAnimPlays( sd[seq].label ))
	{
		// (an earlier hold set the rate to 0; the shot must run)
		if( e->curstate.framerate <= 0.0f )
			e->curstate.framerate = 1.0f;

		return true;
	}

	COF_ModelKey( e->model->name, key, sizeof( key ));

	for( i = 0; i < (int)( sizeof( defaults ) / sizeof( defaults[0] )); i++ )
	{
		if( !Q_stricmp( key, defaults[i].key ))
		{
			Q_strncpy( label, defaults[i].label, sizeof( label ));
			goto found_label;
		}
	}

	if( !COF_IdleLookup( key, label, sizeof( label )))
		label[0] = 0;

found_label:
	if( label[0] )
	{
		for( i = 0; i < hdr->numseq; i++ )
		{
			if( !Q_stricmp( sd[i].label, label ))
			{
				idle = i;
				break;
			}
		}
	}

	if( idle < 0 )
	{
		for( i = 0; i < hdr->numseq; i++ )
		{
			if( !COF_TrueIdle( sd[i].label ))
				continue;

			if( Q_stristr( sd[i].label, "test" ) || Q_stristr( sd[i].label, "dual" ) || Q_stristr( sd[i].label, "left" ) || Q_stristr( sd[i].label, "onehand" ) || Q_stristr( sd[i].label, "p2" ))
			{
				idle = i;
				break;
			}

			if( idle < 0 )
				idle = i;
		}
	}

	if( idle >= 0 )
		e->curstate.sequence = idle;

	e->curstate.frame = 0.0f;
	e->curstate.framerate = 0.0f;
	return false;
}

// The left weapon of a dual wield drawn by our own studio renderer (R_StudioDrawDualEntity). It is drawn from a COPY of the game's
// entity for it, which is never given back: the game's entity is not touched, so nothing fights over its animation, and the
// pose, the animation and the mirroring are decided here, in one place, every time
// the cap over the cut arm of the left weapon the game drew itself: the same entity, pose and animation as it used
void VR_CofDualCap( const float *origin, const float *pitch_yaw_roll, const char *modelname )
{
#if defined( _WIN32 )
	static cl_entity_t copy;
	cl_entity_t *game;
	model_t *dm;
	qboolean mirror = true;
	float forced = VR_DualMirrorForced();

	if( !cof.ok || !cof.dual_ok || !cof.ent_ok || *cof.dualmode != 3 )
		return;

	dm = gEngfuncs.Mod_ForName( modelname, false, true );

	if( !dm || dm->type != mod_studio )
		return;

	game = ( cl_entity_t * )((byte *)cof.ent_a - offsetof( cl_entity_t, origin ));

	if( !COF_Readable( game, sizeof( cl_entity_t ), false ))
		return;

	memcpy( &copy, game, sizeof( copy ));
	copy.model = dm;

	// the pose (the game does the same: the entity of the left weapon is put at the view origin, turned by the view angles)
	VectorCopy( origin, copy.origin );
	VectorCopy( origin, copy.curstate.origin );
	VectorCopy( origin, copy.prevstate.origin );
	copy.angles[0] = copy.curstate.angles[0] = copy.prevstate.angles[0] = -pitch_yaw_roll[0];
	copy.angles[1] = copy.curstate.angles[1] = copy.prevstate.angles[1] = pitch_yaw_roll[1];
	copy.angles[2] = copy.curstate.angles[2] = copy.prevstate.angles[2] = pitch_yaw_roll[2];

	// the animation: an attack plays as the game has it, everything else is the idle of the left hand (held on its first frame)
	COF_SelfAnim( &copy );

	// the game mirrors the left weapon only while the weapon of the player has the id 15 (see sub_1008C7E0 in client.dll)
	if( forced >= 0.0f )
		mirror = forced > 0.5f;
	else if( cof.curweapon && COF_Readable( cof.curweapon, sizeof( int * ), false ))
	{
		const byte *w = (const byte *)*cof.curweapon;

		mirror = w && COF_Readable( w + 156, 4, false ) && *(const int *)( w + 156 ) == 15;
	}

	R_VRDrawDualCap( &copy, mirror );
#endif
}

qboolean VR_CofDrawDualSelf( const float *origin, const float *pitch_yaw_roll, const char *modelname )
{
	qboolean drawn = false;
#if defined( _WIN32 )
	static cl_entity_t copy;
	cl_entity_t *game;
	model_t *dm;
	qboolean mirror = true, playing;
	float forced = VR_DualMirrorForced();

	if( !cof.ok || !cof.dual_ok || !cof.ent_ok || *cof.dualmode != 3 )
		return false;

	dm = gEngfuncs.Mod_ForName( modelname, false, true );

	if( !dm || dm->type != mod_studio )
		return false;

	game = ( cl_entity_t * )((byte *)cof.ent_a - offsetof( cl_entity_t, origin ));

	if( !COF_Readable( game, sizeof( cl_entity_t ), false ))
		return false;

	memcpy( &copy, game, sizeof( copy ));
	copy.model = dm;

	// the pose (the game does the same: the entity of the left weapon is put at the view origin, turned by the view angles)
	VectorCopy( origin, copy.origin );
	VectorCopy( origin, copy.curstate.origin );
	VectorCopy( origin, copy.prevstate.origin );
	copy.angles[0] = copy.curstate.angles[0] = copy.prevstate.angles[0] = -pitch_yaw_roll[0];
	copy.angles[1] = copy.curstate.angles[1] = copy.prevstate.angles[1] = pitch_yaw_roll[1];
	copy.angles[2] = copy.curstate.angles[2] = copy.prevstate.angles[2] = pitch_yaw_roll[2];

	// the animation: an attack plays as the game has it, everything else is the idle of the left hand (held on its first frame)
	playing = COF_SelfAnim( &copy );

	// the game mirrors the left weapon only while the weapon of the player has the id 15 (see sub_1008C7E0 in client.dll)
	if( forced >= 0.0f )
		mirror = forced > 0.5f;
	else if( cof.curweapon && COF_Readable( cof.curweapon, sizeof( int * ), false ))
	{
		const byte *w = (const byte *)*cof.curweapon;

		mirror = w && COF_Readable( w + 156, 4, false ) && *(const int *)( w + 156 ) == 15;
	}

	drawn = R_StudioDrawDualEntity( &copy, modelname, mirror, playing );
#endif
	return drawn;
}

qboolean VR_CofDrawDual( const float *origin, const float *pitch_yaw_roll )
{
	qboolean wrote = false;
#if defined( _WIN32 )
	float so[3], sa[3], ea[6], eb[6];
	int sflag;

	if( !cof.ok || !cof.dual_ok || *cof.dualmode != 3 )
		return false;

	memcpy( so, cof.vorigin, sizeof( so ));
	memcpy( sa, cof.vangles, sizeof( sa ));
	sflag = *cof.secondary;

	memcpy( cof.vorigin, origin, sizeof( so ));
	memcpy( cof.vangles, pitch_yaw_roll, sizeof( sa ));
	*cof.secondary = 1;

	if( cof.ent_ok )
	{
		float pose[6] = { origin[0], origin[1], origin[2], -pitch_yaw_roll[0], pitch_yaw_roll[1], pitch_yaw_roll[2] };

		memcpy( ea, cof.ent_a, sizeof( ea ));
		memcpy( eb, cof.ent_b, sizeof( eb ));
		memcpy( cof.ent_a, pose, sizeof( pose ));
		memcpy( cof.ent_b, pose, sizeof( pose ));
		wrote = true;

		COF_FreezeDualAnim(( cl_entity_t * )((byte *)cof.ent_a - offsetof( cl_entity_t, origin )), true );
	}

	gEngfuncs.pfnDrawNormalTriangles();

	if( wrote )
	{
		memcpy( cof.ent_a, ea, sizeof( ea ));
		memcpy( cof.ent_b, eb, sizeof( eb ));
	}

	*cof.secondary = sflag;
	memcpy( cof.vorigin, so, sizeof( so ));
	memcpy( cof.vangles, sa, sizeof( sa ));
#endif
	return wrote;
}

qboolean VR_CofKeepPrepass( void )
{
	return vr_cof_prepass.value != 0.0f;
}

void VR_CofInitCvars( void )
{
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_rearm );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_frustum );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_eyeorigin );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_eyeangles );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_prepass );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_watersize );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_idle_list );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_grace );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_dbg );
	gEngfuncs.Cmd_AddCommand( "vr_dual_status", VR_DualStatus_f, "print what the game and the mod think about the dual wield (use it while the left weapon is wrong)" );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_white );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_life );
	gEngfuncs.Cvar_RegisterVariable( &vr_hide_death_arm );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_watercomp );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_waterscale );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_waterworld );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_waterheight );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_watermirror );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_waterripple );
	gEngfuncs.Cvar_RegisterVariable( &vr_cof_depth );
	gEngfuncs.Cmd_AddCommand( "vr_light_dump", VR_CofLightDump_f, "list the game's active lights (to tune phone / flashlight / flare / lantern lights)" );
	gEngfuncs.Cmd_AddCommand( "vr_cof_status", VR_CofStatus_f, "show whether the game's client.dll renderer is being kept in step with the VR eyes" );
}

// how much of the process's address space is left: this is what runs out in a 32 bit game, not the memory of the PC
void VR_LogMemory( void )
{
#ifdef _WIN32
	MEMORYSTATUSEX m = { 0 };

	m.dwLength = sizeof( m );

	if( GlobalMemoryStatusEx( &m ))
		gEngfuncs.Con_Printf( "VR memory at map load: %u MB of %u MB address space free\n",
			(unsigned)( m.ullAvailVirtual >> 20 ), (unsigned)( m.ullTotalVirtual >> 20 ));
#endif
}
