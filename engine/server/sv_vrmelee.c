/*
sv_vrmelee.c - VR melee: apply the hit of a weapon collider to an entity of the game
Cry of Fear VR project.
Copyright (C) 2026 contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

The weapon colliders (ref/gl/gl_vr_melee.c) decide what was touched. This file makes the game hurt exactly that entity, the
same way the game's own melee code does it (CBasePlayer::MeleeHitThink*, see the decompile of hl.dll):

	ClearMultiDamage();
	pEntity->TraceAttack( pevPlayer, damage, direction, &tr, bits );	// virtual 24: blood, hit groups, hit sounds of breakables
	ApplyMultiDamage( pevPlayer, pevPlayer );				// pEntity->TakeDamage( pev, pev, amount, bits ), virtual 25

TraceAttack only collects the damage in the game's gMultiDamage (entity, amount, type). Clearing and applying it is done here
by reading and writing that structure, and calling TakeDamage of the entity, so no function of hl.dll is called by address:
only virtual functions of the entity itself, and one data structure whose place is checked against the image of the library
(inside a writable data section, the library's preferred base is the one the decompile was made from). When the check
fails, the hit is made with TakeDamage alone (no blood, no hit groups).
*/
#include "common.h"
#include "server.h"
#include "const.h"

#if XASH_WIN32 && XASH_X86

// the structure gMultiDamage of hl.dll: pEntity, amount, type (0x10231F34 in the decompile made at preferred base 0x10000000)
#define COF_PREFERRED_BASE		0x10000000u
#define COF_GMULTIDAMAGE_ADDR		0x10231F34u

// virtual functions of CBaseEntity in Cry of Fear (indexes found in the decompile: 20 Classify, 24 TraceAttack, 25 TakeDamage)
#define COF_VT_CLASSIFY			20
#define COF_VT_TRACEATTACK		24
#define COF_VT_TAKEDAMAGE		25

// a C++ member function (thiscall: this in ecx) called from C: __fastcall puts the first two arguments in ecx and edx, so the
// second one is a dummy
typedef int ( __fastcall *cof_classify_t )( void *self, void *edx );
typedef void ( __fastcall *cof_traceattack_t )( void *self, void *edx, entvars_t *pevAttacker, float flDamage, float dx, float dy, float dz, TraceResult *ptr, int bitsDamageType );
typedef int ( __fastcall *cof_takedamage_t )( void *self, void *edx, entvars_t *pevInflictor, entvars_t *pevAttacker, float flDamage, int bitsDamageType );

typedef struct
{
	void	*pEntity;
	float	amount;
	int	type;
} cof_multidamage_t;

static cof_multidamage_t *SV_VRMeleeFindMultiDamage( void )
{
	static cof_multidamage_t *cached;
	static qboolean checked;
	const byte *base;
	uint32_t nt, size_of_image, image_base, rva, nsec, opt_size, i;
	const byte *sec;
	qboolean ok = false;

	if( checked )
		return cached;

	checked = true;
	base = (const byte *)svgame.hInstance;

	if( !base )
		return NULL;

	// the image of the library: the DOS header says where the NT headers are
	if( base[0] != 'M' || base[1] != 'Z' )
		return NULL;

	nt = *(const uint32_t *)( base + 0x3C );

	if( nt < 0x40 || nt > 0x1000 || base[nt] != 'P' || base[nt + 1] != 'E' )
		return NULL;

	nsec = *(const uint16_t *)( base + nt + 6 );
	opt_size = *(const uint16_t *)( base + nt + 20 );

	if( opt_size < 60 || nsec == 0 || nsec > 96 )
		return NULL;

	image_base = *(const uint32_t *)( base + nt + 24 + 28 );
	size_of_image = *(const uint32_t *)( base + nt + 24 + 56 );

	// the decompile was made at this base: another one is another build of the library
	if( image_base != COF_PREFERRED_BASE )
		return NULL;

	rva = COF_GMULTIDAMAGE_ADDR - COF_PREFERRED_BASE;

	if( rva + sizeof( cof_multidamage_t ) > size_of_image )
		return NULL;

	sec = base + nt + 24 + opt_size;

	for( i = 0; i < nsec; i++, sec += 40 )
	{
		uint32_t vsize = *(const uint32_t *)( sec + 8 );
		uint32_t vaddr = *(const uint32_t *)( sec + 12 );
		uint32_t flags = *(const uint32_t *)( sec + 36 );

		// writable (0x80000000), not executable (0x20000000), initialised or not data
		if( rva >= vaddr && rva + sizeof( cof_multidamage_t ) <= vaddr + vsize && ( flags & 0x80000000u ) && !( flags & 0x20000000u ))
		{
			ok = true;
			break;
		}
	}

	if( !ok )
		return NULL;

	// whatever is in there now is cleared before every use, so it does not matter what it is
	cached = (cof_multidamage_t *)( base + rva );
	return cached;
}

static void **SV_VRMeleeVTable( edict_t *e )
{
	if( !e || !e->pvPrivateData )
		return NULL;

	return *(void ***)e->pvPrivateData;
}

#endif // XASH_WIN32 && XASH_X86

/*
=============
SV_VRMeleeHit

Hurts the entity a weapon collider hit. Returns
-1 = could not be done (no player, no game object, not supported)
 0 = the entity cannot be hurt
 1 = a creature was hurt (the body hit sound)
 2 = something else was hurt (a breakable...)
=============
*/
int SV_VRMeleeHit( int entnum, const vec3_t point, const vec3_t dir, float damage, int bits, qboolean effects )
{
#if XASH_WIN32 && XASH_X86
	edict_t *victim, *player;
	void **vt;
	TraceResult tr;
	vec3_t d, eye;
	int cls = 0, result = 2;
	cof_multidamage_t *md = NULL;

	if( sv.state != ss_active || svs.maxclients != 1 || entnum <= 1 || entnum >= svgame.numEntities || damage <= 0.0f )
		return -1;

	player = &svgame.edicts[1];
	victim = &svgame.edicts[entnum];

	if( !SV_IsValidEdict( player ) || !SV_IsValidEdict( victim ) || victim->free || !victim->pvPrivateData )
		return -1;

	if( FBitSet( victim->v.flags, FL_KILLME|FL_DORMANT ) || victim->v.takedamage == DAMAGE_NO )
		return 0;

	// a hit that comes from somewhere you cannot reach is no hit
	VectorAdd( player->v.origin, player->v.view_ofs, eye );
	VectorSubtract( point, eye, d );

	if( DotProduct( d, d ) > 260.0f * 260.0f )
		return -1;

	vt = SV_VRMeleeVTable( victim );

	if( !vt )
		return -1;

	VectorCopy( dir, d );

	if( VectorNormalizeLength( d ) < 0.5f )
	{
		VectorSubtract( victim->v.origin, point, d );
		VectorNormalize( d );
	}

	// what the game's own trace would have said: the entity, the point, and the part of the body that was hit
	memset( &tr, 0, sizeof( tr ));
	tr.flFraction = 0.0f;
	tr.pHit = victim;
	VectorCopy( point, tr.vecEndPos );
	VectorNegate( d, tr.vecPlaneNormal );

	{
		vec3_t start, end;
		trace_t t;

		VectorMA( point, -6.0f, d, start );
		VectorMA( point, 10.0f, d, end );
		t = SV_Move( start, vec3_origin, vec3_origin, end, MOVE_NORMAL, player, false );

		if( t.ent == victim && !t.startsolid )
		{
			tr.iHitgroup = t.hitgroup;
			tr.flFraction = t.fraction;
			VectorCopy( t.endpos, tr.vecEndPos );
			VectorCopy( t.plane.normal, tr.vecPlaneNormal );
			tr.flPlaneDist = t.plane.dist;
		}
	}

	// does the game count it as a creature? (class none and machine are not)
	cls = ((cof_classify_t)vt[COF_VT_CLASSIFY])( victim->pvPrivateData, NULL );
	result = ( cls != 0 && cls != 1 ) ? 1 : 2;

	if( effects )
		md = SV_VRMeleeFindMultiDamage();

	if( md )
	{
		// ClearMultiDamage, TraceAttack, ApplyMultiDamage: the way the game's melee does it
		md->pEntity = NULL;
		md->amount = 0.0f;
		md->type = 0;

		((cof_traceattack_t)vt[COF_VT_TRACEATTACK])( victim->pvPrivateData, NULL, &player->v, damage, d[0], d[1], d[2], &tr, bits );

		if( md->pEntity )
		{
			void *target = md->pEntity;
			void **mvt = *(void ***)target;
			float amount = md->amount;
			int type = md->type;

			md->pEntity = NULL;
			md->amount = 0.0f;
			md->type = 0;

			((cof_takedamage_t)mvt[COF_VT_TAKEDAMAGE])( target, NULL, &player->v, &player->v, amount, type );
		}
	}
	else
	{
		((cof_takedamage_t)vt[COF_VT_TAKEDAMAGE])( victim->pvPrivateData, NULL, &player->v, &player->v, damage, bits );
	}

	return result;
#else
	return -1;
#endif
}

/*
=============
SV_VRDualState

Does the game itself have a dual wield going? The client side only hears "DualWield" messages, and one can stay behind (after
a save is loaded, or after the inventory was used in an unusual order), so what the client says is not enough. The server
knows: a dual wield is a weapon of its own, "weapon_dualweapon", and it is the weapon in the player's hand.

Returns 1 = the weapon in the player's hand is the dual weapon, 0 = it is not, -1 = cannot be known (not this build of hl.dll,
no game running). The place of "the weapon in the player's hand" in the player object (index 2379 of the object, the same
one the game's own dual wield code uses) is only trusted for the build of hl.dll it was read from.
=============
*/
int SV_VRDualState( void )
{
#if XASH_WIN32 && XASH_X86
	static int identity = -1;	// -1 not checked, 0 other build, 1 the build the layout was read from
	edict_t *player, *ed;
	entvars_t *pev;
	void *active;
	const char *name;

	if( sv.state != ss_active || svs.maxclients != 1 )
		return -1;

	if( identity < 0 )
	{
		const byte *base = (const byte *)svgame.hInstance;
		uint32_t nt;

		identity = 0;

		if( base && base[0] == 'M' && base[1] == 'Z' )
		{
			nt = *(const uint32_t *)( base + 0x3C );

			if( nt >= 0x40 && nt < 0x1000 && base[nt] == 'P' && base[nt + 1] == 'E' )
			{
				uint32_t stamp = *(const uint32_t *)( base + nt + 8 );
				uint32_t image = *(const uint32_t *)( base + nt + 24 + 56 );
				uint32_t ibase = *(const uint32_t *)( base + nt + 24 + 28 );

				// the hl.dll of Cry of Fear 1.4 (the decompile the layout comes from)
				if( stamp == 0x5F9C9EBAu && image == 0x263000u && ibase == 0x10000000u )
					identity = 1;
			}
		}

		if( !identity )
			Con_Printf( S_WARN "VR: hl.dll is not the build this mod knows, the dual wield is read from the client's messages only\n" );
	}

	if( identity != 1 )
		return -1;

	player = &svgame.edicts[1];

	if( !SV_IsValidEdict( player ) || !player->pvPrivateData )
		return -1;

	// CBasePlayer::m_pActiveItem
	active = *(void **)((byte *)player->pvPrivateData + 2379 * 4 );

	if( !active )
		return 0;

	// CBaseEntity: virtual table, then the entvars. It has to be the entvars of a real entity of the game that owns this object
	pev = *(entvars_t **)((byte *)active + 4 );

	if( !pev )
		return -1;

	ed = pev->pContainingEntity;

	if( !ed || ed < svgame.edicts || ed >= svgame.edicts + svgame.numEntities || &ed->v != pev || ed->pvPrivateData != active )
		return -1;

	name = SV_GetString( pev->classname );
	return !Q_strcmp( name, "weapon_dualweapon" ) ? 1 : 0;
#else
	return -1;
#endif
}

/*
=================
The dual wield (weapon_dualweapon) keeps the two pistols' rounds on the player (offsets 1500 left, 1504 right) and their kinds on the
weapon (516 left, 512 right: 3 Glock, 7 P345, 19 VP70). Read from the hl.dll of Cry of Fear 1.4, only used on exactly that build
(SV_VRDualState checks it). side 0 = left, 1 = right
=================
*/
#define CDW_TYPE( w, side )	(*(int *)((w) + ((side) ? 512 : 516 )))
#define CDW_CLIP( p, side )	(*(int *)((p) + ((side) ? 1504 : 1500 )))
#define CDW_RVA_AMMOINDEX	0x000DFE60
#define CDW_RVA_RELOAD_LEFT	0x00034B50
#define CDW_RVA_RELOAD_RIGHT	0x00034DE0

static qboolean SV_VRDualObjects( byte **player, byte **weapon )
{
#if XASH_WIN32 && XASH_X86
	if( SV_VRDualState() != 1 )
		return false;

	*player = (byte *)svgame.edicts[1].pvPrivateData;
	*weapon = *(byte **)( *player + 2379 * 4 );	// CBasePlayer::m_pActiveItem
	return *weapon != NULL;
#else
	return false;
#endif
}

static int *SV_VRDualReserve( byte *player, int type )
{
#if XASH_WIN32 && XASH_X86
	typedef int (__cdecl *ammo_index_t)( const char *name );
	const char *name = type == 3 ? "glock" : ( type == 7 ? "p345" : ( type == 19 ? "vp70" : NULL ));
	int kind;

	if( !name )
		return NULL;

	kind = ((ammo_index_t)((byte *)svgame.hInstance + CDW_RVA_AMMOINDEX ))( name );
	return ( kind > 0 && kind < 32 ) ? (int *)( player + 9536 + 4 * kind ) : NULL;
#else
	return NULL;
#endif
}

qboolean SV_VRDualInfo( int type[2], int clip[2], int reserve[2] )
{
	byte *player, *weapon;

	if( !SV_VRDualObjects( &player, &weapon ))
		return false;

	for( int side = 0; side < 2; side++ )
	{
		int t = CDW_TYPE( weapon, side );
		int *res = SV_VRDualReserve( player, t );

		type[side] = res ? t : 0;
		clip[side] = res ? CDW_CLIP( player, side ) : -1;
		reserve[side] = res ? *res : -1;
	}

	return true;
}

// set one side's rounds (clip < 0 = leave them) and move rounds from / to the supply
void SV_VRDualSet( int side, int clip, int reserve_delta )
{
	byte *player, *weapon;
	int *res;

	if( side < 0 || side > 1 || !SV_VRDualObjects( &player, &weapon ))
		return;

	res = SV_VRDualReserve( player, CDW_TYPE( weapon, side ));

	if( !res )
		return;

	if( clip >= 0 )
		CDW_CLIP( player, side ) = clip;

	*res = Q_max( 0, *res + reserve_delta );
}

// the game's own reload of a dual pistol (it empties the gun first) is undone: it is done by hand
void SV_VRDualCancelReload( const int keep_clip[2] )
{
#if XASH_WIN32 && XASH_X86
	byte *player, *weapon, *think;

	if( !SV_VRDualObjects( &player, &weapon ))
		return;

	think = *(byte **)( weapon + 120 );

	for( int side = 0; side < 2; side++ )
	{
		if( think != (byte *)svgame.hInstance + ( side ? CDW_RVA_RELOAD_RIGHT : CDW_RVA_RELOAD_LEFT ))
			continue;

		*(byte **)( weapon + 120 ) = NULL;
		*(int *)( weapon + 496 ) = 0;
		*(float *)( weapon + 460 ) = 0.0f;
		*(float *)( weapon + 464 ) = 0.0f;
		*(float *)( weapon + 472 ) = 0.0f;

		if( keep_clip[side] > 0 && CDW_CLIP( player, side ) == 0 )
			CDW_CLIP( player, side ) = keep_clip[side];
	}
#endif
}
