/*
sv_vrhands.c - weapons on the floor and your hands (vr_holster 1)
Copyright (C) 2026 Cry of Fear VR

A weapon lying in the world is the game's own weapon_* entity: it glows, and its "use" function picks it up. With holsters on
- pointing at it does nothing: its use function is set aside while the game runs your player's own actions, and put back after
- a hand picks it up: vr_hand_pickup <entity> runs that same use function
- letting go drops it the game's own way (inventorydrop), and it is then put where the hand is, lying as the game lays it
The weapons near you are listed in vr_in_pickups for the renderer.

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
*/

#include "common.h"
#include "server.h"

#define VRH_MAX		128
#define VRH_USE_FN	128		// CBaseEntity::m_pfnUse, in bytes
#define VRH_USE_SLOT	58		// CBaseEntity::Use in the object's table of functions
#define VRH_HL_USE	0xE2E0		// where that is in the hl.dll this was read from
#define VRH_PRESSED	8880		// CBasePlayer::m_afButtonPressed, in bytes

static struct { void **field; void *fn; } vrh_saved[VRH_MAX];
static int vrh_nsaved;

static struct
{
	double	until;
	char	classname[32];
	vec3_t	pos, vel;
	float	yaw;
	byte	was_there[8192];	// weapons already lying about
} vrh_drop;

static qboolean VRH_IsWorldWeapon( const edict_t *e )
{
	const char *name;

	if( e->free || !e->pvPrivateData || !e->v.modelindex || FBitSet( e->v.effects, EF_NODRAW ) || e->v.owner || e->v.aiment )
		return false;

	name = SV_GetString( e->v.classname );
	return name && !Q_strnicmp( name, "weapon_", 7 );
}

// only for the object layout that was read
static qboolean VRH_KnownObject( const edict_t *e )
{
#if XASH_WIN32 && !XASH_64BIT
	byte *hl = (byte *)GetModuleHandleA( "hl.dll" );
	void **table = *(void ***)e->pvPrivateData;

	return hl && table && table[VRH_USE_SLOT] == (void *)( hl + VRH_HL_USE );
#else
	return false;
#endif
}

void SV_VRHandsBlock( void )
{
	vrh_nsaved = 0;

	if( Cvar_VariableValue( "vr_holster" ) < 0.5f || Cvar_VariableValue( "vr_in_active" ) <= 0.0f )
		return;

	for( int i = svs.maxclients + 1; i < svgame.numEntities && vrh_nsaved < VRH_MAX; i++ )
	{
		edict_t *e = SV_EdictNum( i );
		void **field;

		if( !VRH_IsWorldWeapon( e ) || !VRH_KnownObject( e ))
			continue;

		field = (void **)((byte *)e->pvPrivateData + VRH_USE_FN );
		vrh_saved[vrh_nsaved].field = field;
		vrh_saved[vrh_nsaved++].fn = *field;
		*field = NULL;
	}
}

// before anything else can see it (a save game would keep the empty function)
void SV_VRHandsRestore( void )
{
	for( int i = 0; i < vrh_nsaved; i++ )
		if( !*vrh_saved[i].field )
			*vrh_saved[i].field = vrh_saved[i].fn;

	vrh_nsaved = 0;
}

static void SV_VRHandPickup_f( void )
{
	int i = Q_atoi( Cmd_Argv( 1 ));
	edict_t *player, *e;

	if( sv.state != ss_active || i <= svs.maxclients || i >= svgame.numEntities )
		return;

	player = SV_EdictNum( 1 );
	e = SV_EdictNum( i );

	if( !VRH_IsWorldWeapon( e ) || !player->pvPrivateData || VectorDistance( e->v.origin, player->v.origin ) >= 160.0f )
		return;

	// the game only lets you take a weapon in the frame you pressed "use": so it is pressed for this one call
	if( VRH_KnownObject( e ))
	{
		int *pressed = (int *)((byte *)player->pvPrivateData + VRH_PRESSED );
		int saved = *pressed;

		*pressed |= IN_USE;
		svgame.dllFuncs.pfnUse( e, player );
		*pressed = saved;
	}
	else svgame.dllFuncs.pfnUse( e, player );
}

// vr_hand_pull <entity> <x y z> <seconds>: throw a weapon on the floor so that it is at that place after that time
static void SV_VRHandPull_f( void )
{
	int i = Q_atoi( Cmd_Argv( 1 ));
	float t = bound( 0.1f, Q_atof( Cmd_Argv( 5 )), 1.0f );
	edict_t *e;

	if( Cmd_Argc() != 6 || sv.state != ss_active || i <= svs.maxclients || i >= svgame.numEntities )
		return;

	e = SV_EdictNum( i );

	if( !VRH_IsWorldWeapon( e ) || VectorDistance( e->v.origin, SV_EdictNum( 1 )->v.origin ) > 500.0f )
		return;

	for( int k = 0; k < 3; k++ )
		e->v.velocity[k] = ( Q_atof( Cmd_Argv( 2 + k )) - e->v.origin[k] ) / t;

	e->v.velocity[2] += 0.5f * sv_gravity.value * t;

	// off the floor, without turning: it flies as it lay
	if( FBitSet( e->v.flags, FL_ONGROUND ))
		e->v.origin[2] += 2.0f;

	ClearBits( e->v.flags, FL_ONGROUND );
	VectorClear( e->v.avelocity );
	e->v.movetype = MOVETYPE_TOSS;
	SV_LinkEdict( e, false );
}

// vr_hand_drop <inventory slot> <weapon> <x y z> <vx vy vz> <yaw>
static void SV_VRHandDrop_f( void )
{
	if( Cmd_Argc() != 10 || sv.state != ss_active )
		return;

	memset( &vrh_drop, 0, sizeof( vrh_drop ));
	Q_snprintf( vrh_drop.classname, sizeof( vrh_drop.classname ), "weapon_%s", Cmd_Argv( 2 ));

	for( int k = 0; k < 3; k++ )
	{
		vrh_drop.pos[k] = Q_atof( Cmd_Argv( 3 + k ));
		vrh_drop.vel[k] = Q_atof( Cmd_Argv( 6 + k ));
	}

	vrh_drop.yaw = Q_atof( Cmd_Argv( 9 ));
	vrh_drop.until = host.realtime + 1.0;

	for( int i = svs.maxclients + 1; i < svgame.numEntities && i < 8192; i++ )
		if( VRH_IsWorldWeapon( SV_EdictNum( i )))
			vrh_drop.was_there[i] = 1;

	Cbuf_AddText( va( "inventorydrop %d\n", Q_atoi( Cmd_Argv( 1 ))));
}

// once per player command, after the game has run it
void SV_VRHandsFrame( void )
{
	static qboolean registered;
	static char last[2048];
	char list[2048] = "";
	float near_dist[32];
	int near_ent[32];
	edict_t *player;
	int n = 0;

	if( !registered )
	{
		Cmd_AddCommand( "vr_hand_pickup", SV_VRHandPickup_f, "(internal) pick up a weapon by hand" );
		Cmd_AddCommand( "vr_hand_drop", SV_VRHandDrop_f, "(internal) drop a weapon from the hand" );
		Cmd_AddCommand( "vr_hand_pull", SV_VRHandPull_f, "(internal) pull a weapon to the hand" );
		Cvar_Get( "vr_in_pickups", "", 0, "(internal) weapons lying near the player" );
		registered = true;
	}

	if( Cvar_VariableValue( "vr_holster" ) < 0.5f )
		return;

	player = SV_EdictNum( 1 );

	for( int i = svs.maxclients + 1; i < svgame.numEntities; i++ )
	{
		edict_t *e = SV_EdictNum( i );

		if( !VRH_IsWorldWeapon( e ))
			continue;

		// the one just dropped: move it from where the game threw it to the hand
		if( host.realtime < vrh_drop.until && i < 8192 && !vrh_drop.was_there[i]
			&& !Q_stricmp( SV_GetString( e->v.classname ), vrh_drop.classname ))
		{
			VectorCopy( vrh_drop.pos, e->v.origin );
			VectorCopy( vrh_drop.vel, e->v.velocity );
			VectorSet( e->v.angles, 0.0f, vrh_drop.yaw, 0.0f );	// flat, as it lies in the world
			VectorClear( e->v.avelocity );
			e->v.movetype = MOVETYPE_TOSS;
			ClearBits( e->v.flags, FL_ONGROUND );
			SV_LinkEdict( e, false );
			vrh_drop.until = 0.0;
		}

		// the nearest 32, closest first (the shooting range has far more: the first found were all that got listed)
		{
			float dist = VectorDistance( e->v.origin, player->v.origin );
			int at;

			if( dist >= 450.0f )
				continue;

			for( at = n; at > 0 && near_dist[at - 1] > dist; at-- )
			{
				if( at < 32 )
				{
					near_dist[at] = near_dist[at - 1];
					near_ent[at] = near_ent[at - 1];
				}
			}

			if( at < 32 )
			{
				near_dist[at] = dist;
				near_ent[at] = i;
				n = Q_min( n + 1, 32 );
			}
		}
	}

	for( int k = 0; k < n; k++ )
	{
		edict_t *e = SV_EdictNum( near_ent[k] );
		char one[64];

		Q_snprintf( one, sizeof( one ), "%d %s %.1f %.1f %.1f;", near_ent[k], SV_GetString( e->v.classname ) + 7,
			e->v.origin[0], e->v.origin[1], e->v.origin[2] );
		Q_strncat( list, one, sizeof( list ));
	}

	if( Q_strcmp( list, last ))
	{
		Q_strncpy( last, list, sizeof( last ));
		Cvar_Set( "vr_in_pickups", list );
	}
}
