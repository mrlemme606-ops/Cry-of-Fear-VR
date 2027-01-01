/*
gl_vr_holster.c - what your hands hold, and holsters on your body (vr_holster 1)
Copyright (C) 2026 Cry of Fear VR

A weapon is where you leave it. A hand holds it as long as the grip is held. Let go over a holster (chest, right hip, right
shoulder) and it is stored there; let go anywhere else and it falls, and can be picked up again. The left hand can take a
rifle over while it grips it. Two weapons in two hands use the game's own dual wield.

The weapon always stays in the game's inventory, so nothing can be lost: what falls too far away, or is still lying there after
a level change or a load, goes back to a holster. The game has no "empty hands", so an empty right hand means its weapon is not
drawn and can not shoot. Only weapons so far: the game puts other items straight into the inventory.

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
*/

#include "gl_vr.h"
#include "xash3d_mathlib.h"

// bit layout of vr_in_buttons / vr_in_mask2 (must match gl_vr_input.c and engine/client/input/in_vr.c)
enum
{
	HSB_RTRIGGER = 0, HSB_LTRIGGER, HSB_RGRIP, HSB_LGRIP, HSB_A, HSB_B
};


#define HS_SLOTS	3

static CVAR_DEFINE_AUTO( vr_holster, "0", FCVAR_ARCHIVE, "1 = hold weapons with the grip: let go over a holster (1 right shoulder, 2 right hip, 3 chest) to store it, anywhere else to drop it" );
static CVAR_DEFINE_AUTO( vr_hs_radius, "11", FCVAR_ARCHIVE, "how close a hand has to be to a holster to take its weapon (units)" );
static CVAR_DEFINE_AUTO( vr_hs_scale, "1", FCVAR_ARCHIVE, "size of the weapons in the holsters" );
static CVAR_DEFINE_AUTO( vr_hs_follow, "35", FCVAR_ARCHIVE, "how far (degrees) you can turn your head before the holsters follow (the body does not turn with the head)" );
static CVAR_DEFINE_AUTO( vr_hs_item1, "", FCVAR_ARCHIVE, "(saved) what is in holster 1" );
static CVAR_DEFINE_AUTO( vr_hs_item2, "", FCVAR_ARCHIVE, "(saved) what is in holster 2" );
static CVAR_DEFINE_AUTO( vr_hs_item3, "", FCVAR_ARCHIVE, "(saved) what is in holster 3" );
static CVAR_DEFINE_AUTO( vr_hs_debug, "0", 0, "1 = say what the holsters do, and what is in them" );
static CVAR_DEFINE_AUTO( vr_hs1_x, "-12", FCVAR_ARCHIVE, "holster 1 (right shoulder): forward of the head (in the body's axes)" );
static CVAR_DEFINE_AUTO( vr_hs1_y, "-4", FCVAR_ARCHIVE, "holster 1 (right shoulder): to the left of the head (negative = right)" );
static CVAR_DEFINE_AUTO( vr_hs1_z, "-12", FCVAR_ARCHIVE, "holster 1 (right shoulder): above the head (negative = below)" );
static CVAR_DEFINE_AUTO( vr_hs1_pitch, "-55", FCVAR_ARCHIVE, "holster 1 (right shoulder): pitch (positive = muzzle down)" );
static CVAR_DEFINE_AUTO( vr_hs1_yaw, "0", FCVAR_ARCHIVE, "holster 1 (right shoulder): yaw, from the body's forward" );
static CVAR_DEFINE_AUTO( vr_hs1_roll, "0", FCVAR_ARCHIVE, "holster 1 (right shoulder): roll" );
static CVAR_DEFINE_AUTO( vr_hs2_x, "1", FCVAR_ARCHIVE, "holster 2 (right hip): forward of the head (in the body's axes)" );
static CVAR_DEFINE_AUTO( vr_hs2_y, "-15", FCVAR_ARCHIVE, "holster 2 (right hip): to the left of the head (negative = right)" );
static CVAR_DEFINE_AUTO( vr_hs2_z, "-46", FCVAR_ARCHIVE, "holster 2 (right hip): above the head (negative = below)" );
static CVAR_DEFINE_AUTO( vr_hs2_pitch, "75", FCVAR_ARCHIVE, "holster 2 (right hip): pitch (positive = muzzle down)" );
static CVAR_DEFINE_AUTO( vr_hs2_yaw, "0", FCVAR_ARCHIVE, "holster 2 (right hip): yaw, from the body's forward" );
static CVAR_DEFINE_AUTO( vr_hs2_roll, "0", FCVAR_ARCHIVE, "holster 2 (right hip): roll" );
static CVAR_DEFINE_AUTO( vr_hs3_x, "9", FCVAR_ARCHIVE, "holster 3 (chest): forward of the head (in the body's axes)" );
static CVAR_DEFINE_AUTO( vr_hs3_y, "0", FCVAR_ARCHIVE, "holster 3 (chest): to the left of the head (negative = right)" );
static CVAR_DEFINE_AUTO( vr_hs3_z, "-16", FCVAR_ARCHIVE, "holster 3 (chest): above the head (negative = below)" );
static CVAR_DEFINE_AUTO( vr_hs3_pitch, "0", FCVAR_ARCHIVE, "holster 3 (chest): pitch (positive = muzzle down)" );
static CVAR_DEFINE_AUTO( vr_hs3_yaw, "90", FCVAR_ARCHIVE, "holster 3 (chest): yaw, from the body's forward" );
static CVAR_DEFINE_AUTO( vr_hs3_roll, "0", FCVAR_ARCHIVE, "holster 3 (chest): roll" );

#define HS_INV		6	// the game's inventory
#define HS_NAME		32

typedef struct
{
	char		name[HS_NAME];	// empty = nothing
	qboolean	rest;
	vec3_t		pos, vel;
	float		yaw;
} hs_loose_t;

static struct
{
	qboolean	active, body_valid;
	int		prev;
	float		body_yaw;
	vec3_t		head;
	char		inv[HS_INV][HS_NAME];	// the weapons in the inventory
	char		hand[2][HS_NAME];	// 0 left, 1 right
	qboolean	armed[2];		// gripped since it got into the hand: letting go now means something
	hs_loose_t	loose[HS_INV];
	char		wname[HS_NAME];		// what the game holds
	qboolean	started, split;		// split: the game's dual wield is still on but we only hold one of it
	qboolean	support;		// a two handed weapon held by the left hand alone
	char		support_name[HS_NAME];
	vec3_t		rel[4];			// the weapon hand, seen from the left hand
	vec3_t		prevpos[2], handvel[2];
	double		pending, last_time, dbg_next;
	model_t		*world;
	int		mask_sent;
} hs;

static char *HS_Fmt( const char *fmt, ... )
{
	static char buf[4][160];
	static int n;
	char *r = buf[n++ & 3];
	va_list ap;

	va_start( ap, fmt );
	Q_vsnprintf( r, sizeof( buf[0] ), fmt, ap );
	va_end( ap );
	return r;
}

// vr_hs_unequip with its %d replaced by the hotkey: only that, whatever the user typed (it is never used as a format)
static void HS_SlotCommand( const char *tpl, int slot, char *out, size_t size )
{
	const char *p = strstr( tpl, "%d" );

	if( !p )
	{
		Q_strncpy( out, tpl, size );
		return;
	}

	Q_snprintf( out, size, "%.*s%d%s", (int)( p - tpl ), tpl, slot, p + 2 );
}

static convar_t *HS_Holster( int i )
{
	return i == 0 ? &vr_hs_item1 : ( i == 1 ? &vr_hs_item2 : &vr_hs_item3 );
}

static float HS_Cv( int slot, const char *what )
{
	char name[32];

	Q_snprintf( name, sizeof( name ), "vr_hs%d_%s", slot, what );
	return gEngfuncs.pfnGetCvarFloat( name );
}

static void HS_Haptic( int hand, float microseconds )
{
	gEngfuncs.Cvar_SetValue( "vr_in_haptic_len", microseconds );
	gEngfuncs.Cvar_SetValue( "vr_in_haptic", 100.0f * hand + 1.0f );
}

// where a holster is, and how its weapon points (Quake angles, pitch positive = down)
static void HS_SlotPose( int slot, vec3_t pos, vec3_t ang )
{
	float cy = cos( DEG2RAD( hs.body_yaw )), sy = sin( DEG2RAD( hs.body_yaw ));
	float x = HS_Cv( slot, "x" ), y = HS_Cv( slot, "y" ), z = HS_Cv( slot, "z" );

	pos[0] = hs.head[0] + cy * x - sy * y;
	pos[1] = hs.head[1] + sy * x + cy * y;
	pos[2] = hs.head[2] + z;

	ang[PITCH] = HS_Cv( slot, "pitch" );
	ang[YAW] = hs.body_yaw + HS_Cv( slot, "yaw" );
	ang[ROLL] = HS_Cv( slot, "roll" );
}

// what is in the holsters (kept in saved settings, so that it survives a restart)
static char hs_holster[HS_SLOTS][HS_NAME];

static void HS_Store( int i, const char *name )
{
	Q_strncpy( hs_holster[i], name, HS_NAME );
	gEngfuncs.Cbuf_AddText( HS_Fmt( "vr_hs_item%d \"%s\"\n", i + 1, name ));
}

static qboolean HS_Fists( const char *name )
{
	return !name[0] || !Q_stricmp( name, "action" ) || !Q_stricmp( name, "fists" );
}

static void HS_Reset( void )
{
	hs.active = hs.body_valid = hs.support = hs.split = false;

	if( hs.mask_sent )
	{
		hs.mask_sent = 0;
		gEngfuncs.Cvar_SetValue( "vr_in_mask2", 0.0f );
	}
}

// inventory slot 1..6 of a weapon (not the one already taken), 0 = not there
static int HS_Slot( const char *name, int not_this )
{
	for( int k = 0; name[0] && k < HS_INV; k++ )
		if( k + 1 != not_this && !Q_stricmp( hs.inv[k], name ))
			return k + 1;

	return 0;
}

static void HS_ReadInventory( const char *list )
{
	for( int k = 0; k < HS_INV; k++ )
	{
		int n = 0;

		while( *list && *list != ',' )
		{
			if( n < HS_NAME - 1 )
				hs.inv[k][n++] = *list;

			list++;
		}

		hs.inv[k][n] = 0;

		if( *list == ',' )
			list++;
	}
}

static void HS_Send( const char *cmd )
{
	if( vr_hs_debug.value )
		gEngfuncs.Con_Printf( "VR holster: %s\n", cmd );

	gEngfuncs.Cbuf_AddText( HS_Fmt( "%s\n", cmd ));
	hs.pending = gp_host->realtime + 1.5;
}

// make the game hold what the hands hold
static void HS_Apply( void )
{
	int r = HS_Slot( hs.hand[1], 0 ), l = HS_Slot( hs.hand[0], r );

	if( !r )
		return;		// empty right hand: nothing to ask, the weapon is just not drawn

	if( l )
		HS_Send( HS_Fmt( "inventorydualwield %d %d", r, l ));
	else HS_Send( HS_Fmt( "inventoryequip %d", r ));

	hs.split = false;
}

// into the first free holster. With none free it simply stays in the inventory
static void HS_PutAway( const char *name )
{
	for( int i = 0; i < HS_SLOTS; i++ )
	{
		if( !hs_holster[i][0] )
		{
			HS_Store( i, name );
			gEngfuncs.Con_Printf( "VR holster: %s went back to holster %d\n", name, i + 1 );
			return;
		}
	}
}

static void HS_Drop( int h, const vec3_t pos, float yaw )
{
	for( int k = 0; k < HS_INV; k++ )
	{
		hs_loose_t *w = &hs.loose[k];

		if( w->name[0] )
			continue;

		Q_strncpy( w->name, hs.hand[h], HS_NAME );
		VectorCopy( pos, w->pos );
		VectorCopy( hs.handvel[h], w->vel );
		w->yaw = yaw;
		w->rest = false;
		return;
	}
}

static void HS_Fall( float dt )
{
	for( int k = 0; k < HS_INV; k++ )
	{
		hs_loose_t *w = &hs.loose[k];
		vec3_t next, d;

		if( !w->name[0] )
			continue;

		VectorSubtract( w->pos, hs.head, d );

		// out of reach for good: back to you
		if( DotProduct( d, d ) > 600.0f * 600.0f || d[2] < -400.0f )
		{
			HS_PutAway( w->name );
			w->name[0] = 0;
			continue;
		}

		if( w->rest || dt <= 0.0f )
			continue;

		w->vel[2] -= 800.0f * dt;
		VectorMA( w->pos, dt, w->vel, next );

		{
			pmtrace_t t = gEngfuncs.CL_TraceLine( w->pos, next, 0x00000008 /* PM_WORLD_ONLY */ );

			if( t.startsolid )
				w->rest = true;
			else if( t.fraction < 1.0f )
			{
				VectorMA( t.endpos, 1.0f, t.plane.normal, w->pos );
				VectorClear( w->vel );

				if( t.plane.normal[2] > 0.7f )
					w->rest = true;		// the floor
			}
			else VectorCopy( next, w->pos );
		}
	}
}

void VR_HolsterTick( void )
{
	static cvar_t *cv_buttons, *cv_wname, *cv_inv;
	vec3_t pos[2], f[2], l[2], u[2];
	qboolean have[2];
	int buttons, pressed, mask = 0, hover[2] = { -1, -1 };
	float head_yaw, diff, dt, follow = bound( 5.0f, vr_hs_follow.value, 120.0f );
	double now = gp_cl->time;
	const char *wname;

	if( vr_holster.value < 0.5f )
	{
		if( hs.active )
			HS_Reset();
		return;
	}

	if( !cv_buttons )
	{
		cv_buttons = gEngfuncs.pfnGetCvarPointer( "vr_in_buttons" );
		cv_wname = gEngfuncs.pfnGetCvarPointer( "vr_in_wname" );
		cv_inv = gEngfuncs.pfnGetCvarPointer( "vr_in_inv" );
	}

	if( !cv_buttons || !cv_wname || !cv_inv )
		return;

	dt = (float)( now - hs.last_time );

	// a new map or a loaded game: what lay around goes back to the holsters, the hands start from what the game holds
	if( !hs.active || hs.world != gp_cl->models[1] || dt < -0.5f )
	{
		for( int i = 0; i < HS_SLOTS; i++ )
			Q_strncpy( hs_holster[i], HS_Holster( i )->string, HS_NAME );

		for( int k = 0; k < HS_INV; k++ )
		{
			if( hs.loose[k].name[0] )
				HS_PutAway( hs.loose[k].name );
			hs.loose[k].name[0] = 0;
		}

		if( hs.hand[0][0] )
			HS_PutAway( hs.hand[0] );

		hs.hand[0][0] = hs.hand[1][0] = 0;
		hs.armed[0] = hs.armed[1] = false;
		hs.started = hs.split = hs.support = false;
		hs.body_valid = false;
		hs.world = gp_cl->models[1];
		dt = 0.0f;
	}

	hs.active = true;
	hs.last_time = now;
	dt = bound( 0.0f, dt, 0.05f );

	buttons = (int)cv_buttons->value;
	pressed = buttons & ~hs.prev;
	hs.prev = buttons;
	HS_ReadInventory( cv_inv->string );

	if( !VR_CofDualRaw( ))
		hs.split = false;
	wname = cv_wname->string;

	if( !Q_strnicmp( wname, "weapon_", 7 ))
		wname += 7;

	// the body follows the head only when it turned far
	VR_GetHeadGame( hs.head, &head_yaw );

	if( !hs.body_valid )
	{
		hs.body_yaw = head_yaw;
		hs.body_valid = true;
	}

	diff = anglemod( head_yaw - hs.body_yaw + 180.0f ) - 180.0f;

	if( diff > follow ) hs.body_yaw += diff - follow;
	else if( diff < -follow ) hs.body_yaw += diff + follow;

	// the game put something into your hand by itself (pickup, story, its inventory screen)
	if( wname[0] && !Q_stristr( wname, "dual" ) && ( !hs.started || ( Q_stricmp( wname, hs.wname ) && gp_host->realtime > hs.pending )))
	{
		int stored = -1;

		for( int i = 0; i < HS_SLOTS; i++ )
			if( !Q_stricmp( hs_holster[i], wname ))
				stored = i;

		// (after a load it may hand you what you had holstered: that stays where you put it)
		if( !HS_Fists( wname ) && ( hs.started || stored < 0 ))
		{
			if( stored >= 0 )
				HS_Store( stored, "" );

			for( int k = 0; k < HS_INV; k++ )
				if( !Q_stricmp( hs.loose[k].name, wname ))
					hs.loose[k].name[0] = 0;

			Q_strncpy( hs.hand[1], wname, HS_NAME );
			hs.armed[1] = false;
			hs.support = hs.split = false;
		}

		hs.started = true;
		Q_strncpy( hs.wname, wname, HS_NAME );
	}
	else
	{
		if( gp_host->realtime > hs.pending && hs.hand[1][0] && Q_stricmp( hs.hand[1], wname ) && HS_Slot( wname, 0 ) && !HS_Fists( wname ))
		{
			// the game did not do what was asked (a weapon it does not let you take now): the hands follow the game
			HS_PutAway( hs.hand[1] );
			Q_strncpy( hs.hand[1], wname, HS_NAME );
			hs.armed[1] = false;
		}

		Q_strncpy( hs.wname, wname, HS_NAME );
	}

	// used up, dropped or taken away by the game
	for( int h = 0; h < 2; h++ )
		if( hs.hand[h][0] && cv_inv->string[0] && !HS_Slot( hs.hand[h], 0 ))
			hs.hand[h][0] = 0;

	for( int h = 0; h < 2; h++ )
	{
		have[h] = VR_GetHandBasis( h, pos[h], f[h], l[h], u[h] );

		if( !have[h] )
			continue;

		if( dt > 0.0f )
		{
			VectorSubtract( pos[h], hs.prevpos[h], hs.handvel[h] );
			VectorScale( hs.handvel[h], 1.0f / dt, hs.handvel[h] );

			if( VectorLength( hs.handvel[h] ) > 400.0f )
				VectorClear( hs.handvel[h] );
		}

		VectorCopy( pos[h], hs.prevpos[h] );
	}

	for( int h = 0; h < 2; h++ )
	{
		int bit = h ? HSB_RGRIP : HSB_LGRIP;
		qboolean grip = ( buttons & ( 1 << bit )) != 0;
		float best = vr_hs_radius.value;

		if( !have[h] )
			continue;

		// the holster this hand is at: a full one to take from, an empty one to put into
		for( int i = 0; i < HS_SLOTS; i++ )
		{
			vec3_t p, an, d;

			if(( hs.hand[h][0] != 0 ) == ( hs_holster[i][0] != 0 ))
				continue;

			HS_SlotPose( i + 1, p, an );
			VectorSubtract( pos[h], p, d );

			if( VectorLength( d ) < best )
			{
				best = VectorLength( d );
				hover[h] = i;
			}
		}

		if( hs.hand[h][0] )
		{
			if( grip )
			{
				hs.armed[h] = true;
				continue;
			}

			if( !hs.armed[h] )
				continue;

			if( h == 1 && hover[h] < 0 && !hs.hand[0][0] && ( buttons & ( 1 << HSB_LGRIP )) && VR_LeftGripping( ))
			{
				// the other hand has it by the fore end: it keeps the weapon where it was
				vec3_t d;

				VectorSubtract( pos[1], pos[0], d );
				VectorSet( hs.rel[0], DotProduct( d, f[0] ), DotProduct( d, l[0] ), DotProduct( d, u[0] ));
				VectorSet( hs.rel[1], DotProduct( f[1], f[0] ), DotProduct( f[1], l[0] ), DotProduct( f[1], u[0] ));
				VectorSet( hs.rel[2], DotProduct( l[1], f[0] ), DotProduct( l[1], l[0] ), DotProduct( l[1], u[0] ));
				VectorSet( hs.rel[3], DotProduct( u[1], f[0] ), DotProduct( u[1], l[0] ), DotProduct( u[1], u[0] ));
				Q_strncpy( hs.support_name, hs.hand[1], HS_NAME );
				hs.support = true;
				hs.hand[1][0] = 0;
				continue;
			}

			if( hover[h] >= 0 )
			{
				HS_Store( hover[h], hs.hand[h] );
				HS_Haptic( h, 2000.0f );
			}
			else HS_Drop( h, pos[h], RAD2DEG( atan2( f[h][1], f[h][0] )));

			hs.hand[h][0] = 0;

			if( VR_CofDualRaw( ))
			{
				hs.split = true;

				if( h == 0 && hs.hand[1][0] )
					HS_Apply();	// back to one weapon
				hs.split = true;
			}
		}
		else if( pressed & ( 1 << bit ))
		{
			const char *take = NULL;
			int loose = -1;
			float near_ = 14.0f;

			if( h == 1 && hs.support )
			{
				vec3_t p, a, b, c, d;

				if( VR_GetWeaponHand( p, a, b, c ))
				{
					VectorSubtract( pos[1], p, d );

					if( VectorLength( d ) < 16.0f )
					{
						Q_strncpy( hs.hand[1], hs.support_name, HS_NAME );
						hs.support = false;
						hs.armed[1] = true;
						continue;
					}
				}
			}

			for( int k = 0; k < HS_INV; k++ )
			{
				vec3_t d;

				VectorSubtract( pos[h], hs.loose[k].pos, d );

				if( hs.loose[k].name[0] && VectorLength( d ) < near_ )
				{
					near_ = VectorLength( d );
					loose = k;
				}
			}

			if( loose >= 0 )
				take = hs.loose[loose].name;
			else if( hover[h] >= 0 && HS_Slot( hs_holster[hover[h]], 0 ))
				take = hs_holster[hover[h]];

			if( take )
			{
				Q_strncpy( hs.hand[h], take, HS_NAME );
				hs.armed[h] = true;

				if( loose >= 0 )
					hs.loose[loose].name[0] = 0;
				else HS_Store( hover[h], "" );

				HS_Haptic( h, 2000.0f );
				HS_Apply();
			}
		}
	}

	// the fore end let go while it was all that held the weapon
	if( hs.support && ( !( buttons & ( 1 << HSB_LGRIP )) || !have[0] ))
	{
		vec3_t p, a, b, c;

		if( VR_GetWeaponHand( p, a, b, c ))
		{
			Q_strncpy( hs.hand[0], hs.support_name, HS_NAME );
			HS_Drop( 0, p, RAD2DEG( atan2( a[1], a[0] )));
			hs.hand[0][0] = 0;
		}

		hs.support = false;
	}

	HS_Fall( dt );

	// grips at a holster or holding something are ours; with nothing in the right hand nothing shoots
	for( int h = 0; h < 2; h++ )
		if( hs.hand[h][0] || hover[h] >= 0 )
			mask |= 1 << ( h ? HSB_RGRIP : HSB_LGRIP );

	// reaching for the weapon your left hand holds must not also use a door
	if( hs.support && have[1] )
	{
		vec3_t p, a, b, c, d;

		if( VR_GetWeaponHand( p, a, b, c ))
		{
			VectorSubtract( pos[1], p, d );

			if( VectorLength( d ) < 16.0f )
				mask |= 1 << HSB_RGRIP;
		}
	}

	if( VR_HolsterHidesWeapon() || hs.support )
		mask |= ( 1 << HSB_RTRIGGER ) | ( 1 << HSB_B );

	if( mask != hs.mask_sent )
	{
		hs.mask_sent = mask;
		gEngfuncs.Cvar_SetValue( "vr_in_mask2", (float)mask );
	}

	if( vr_hs_debug.value && gp_host->realtime > hs.dbg_next )
	{
		hs.dbg_next = gp_host->realtime + 1.0;
		gEngfuncs.Con_Printf( "VR holster: holsters '%s' '%s' '%s' | left '%s' right '%s'%s | game '%s' | inventory %s\n",
			hs_holster[0], hs_holster[1], hs_holster[2], hs.hand[0], hs.hand[1], hs.support ? " (left has the weapon)" : "", wname, cv_inv->string );
	}
}

qboolean VR_HolsterHidesWeapon( void )
{
	// (only what is known to be a carried weapon is ever hidden: anything else the game gives you stays usable)
	return hs.active && !hs.hand[1][0] && !hs.support && !HS_Fists( hs.wname )
		&& ( HS_Slot( hs.wname, 0 ) || Q_stristr( hs.wname, "dual" ));
}

// the right hand holds nothing: an empty hand is to be drawn there
qboolean VR_HolsterRightEmpty( void )
{
	return hs.active && !hs.hand[1][0] && ( hs.support || VR_HolsterHidesWeapon() || !hs.wname[0] );
}

qboolean VR_HolsterSupport( void )
{
	return hs.active && hs.support;
}

// the left weapon of the game's dual wield is only shown while you hold both
qboolean VR_HolsterHidesDual( void )
{
	return hs.active && ( hs.split || !hs.hand[1][0] );
}

// where the hand is that the weapon in the right hand goes with
qboolean VR_GetWeaponHand( vec3_t pos, vec3_t fwd, vec3_t left, vec3_t up )
{
	vec3_t p, f, l, u;
	float *out[3];

	if( !VR_HolsterSupport( ))
		return VR_GetHandBasis( 1, pos, fwd, left, up );

	if( !VR_GetHandBasis( 0, p, f, l, u ))
		return false;

	VectorMA( p, hs.rel[0][0], f, pos );
	VectorMA( pos, hs.rel[0][1], l, pos );
	VectorMA( pos, hs.rel[0][2], u, pos );
	out[0] = fwd;
	out[1] = left;
	out[2] = up;

	for( int i = 0; i < 3; i++ )
	{
		VectorScale( f, hs.rel[i + 1][0], out[i] );
		VectorMA( out[i], hs.rel[i + 1][1], l, out[i] );
		VectorMA( out[i], hs.rel[i + 1][2], u, out[i] );
	}

	return true;
}

// 0..2 the holsters, 3..8 what lies around, 9 a weapon carried in the left hand
qboolean VR_HolsterDraw( int idx, vec3_t origin, vec3_t angles, float *scale, char *model, size_t modelsize )
{
	const char *name;
	vec3_t ang = { 0.0f, 0.0f, 0.0f };

	if( !hs.active )
		return false;

	if( idx >= 0 && idx < HS_SLOTS )
	{
		name = hs_holster[idx];

		if( !HS_Slot( name, 0 ))
			return false;

		HS_SlotPose( idx + 1, origin, ang );
	}
	else if( idx < HS_SLOTS + HS_INV )
	{
		const hs_loose_t *w = &hs.loose[idx - HS_SLOTS];

		name = w->name;
		VectorCopy( w->pos, origin );
		ang[YAW] = w->yaw;
		ang[ROLL] = 90.0f;
	}
	else
	{
		vec3_t f, l, u;

		name = hs.hand[0];

		if(( VR_CofDualRaw() && !VR_HolsterHidesDual( )) || !VR_GetHandBasis( 0, origin, f, l, u ))
			return false;

		ang[PITCH] = RAD2DEG( atan2( -f[2], sqrt( f[0] * f[0] + f[1] * f[1] )));
		ang[YAW] = RAD2DEG( atan2( f[1], f[0] ));
		ang[ROLL] = RAD2DEG( atan2( l[2], u[2] ));
	}

	if( !name[0] )
		return false;

	angles[PITCH] = -ang[PITCH];
	angles[YAW] = ang[YAW];
	angles[ROLL] = ang[ROLL];
	*scale = vr_hs_scale.value > 0.0f ? vr_hs_scale.value : 1.0f;
	Q_snprintf( model, modelsize, "models/weapons/%s/w_%s.mdl", name, name );
	return true;
}

/*
vr_hs_learn <1|2|3>: hold the RIGHT controller where the holster should be, pointing the way its weapon should point, and run this. The
holster is put there (relative to your body) and keeps the angle. Put it on a key of the keyboard: bind F6 "vr_hs_learn 2"
*/
static void HS_Learn_f( void )
{
	vec3_t pos, fwd, left, up;
	float slot, cy, sy, dx, dy, xy;
	char name[32];

	if( !hs.active || !hs.body_valid )
	{
		gEngfuncs.Con_Printf( "vr_hs_learn: turn the holsters on first (vr_holster 1)\n" );
		return;
	}

	slot = gEngfuncs.Cmd_Argc() > 1 ? (float)atof( gEngfuncs.Cmd_Argv( 1 )) : 0.0f;

	if( slot < 1.0f || slot > (float)HS_SLOTS || !VR_GetHandBasis( 1, pos, fwd, left, up ))
	{
		gEngfuncs.Con_Printf( "usage: vr_hs_learn <1|2|3>, with the right controller where the holster should be\n" );
		return;
	}

	cy = cos( DEG2RAD( hs.body_yaw ));
	sy = sin( DEG2RAD( hs.body_yaw ));
	dx = pos[0] - hs.head[0];
	dy = pos[1] - hs.head[1];
	xy = sqrt( fwd[0] * fwd[0] + fwd[1] * fwd[1] );

#define HS_SET( what, v ) do { Q_snprintf( name, sizeof( name ), "vr_hs%d_%s", (int)slot, what ); gEngfuncs.Cvar_SetValue( name, v ); } while( 0 )
	HS_SET( "x", cy * dx + sy * dy );
	HS_SET( "y", -sy * dx + cy * dy );
	HS_SET( "z", pos[2] - hs.head[2] );
	HS_SET( "pitch", RAD2DEG( atan2( -fwd[2], xy )));
	HS_SET( "yaw", RAD2DEG( atan2( fwd[1], fwd[0] )) - hs.body_yaw );
	HS_SET( "roll", RAD2DEG( atan2( left[2], up[2] )));
#undef HS_SET

	gEngfuncs.Con_Printf( "vr_hs_learn: holster %d is where the right controller is\n", (int)slot );
}

void VR_HolsterInitCvars( void )
{
	gEngfuncs.Cvar_RegisterVariable( &vr_holster );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_follow );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_item1 );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_item2 );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_item3 );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_debug );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs1_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs1_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs1_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs1_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs1_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs1_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs2_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs2_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs2_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs2_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs2_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs2_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs3_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs3_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs3_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs3_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs3_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs3_roll );

	gEngfuncs.Cmd_AddCommand( "vr_hs_learn", HS_Learn_f, "vr_hs_learn <1|2|3>: put a holster where the right controller is (and how it points)" );
}
