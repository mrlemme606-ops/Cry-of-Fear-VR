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


#define HS_SLOTS	6	// 0..2 the holsters on the body, 3..5 the pouch
#define HS_HOLSTERS	3

static CVAR_DEFINE_AUTO( vr_holster, "0", FCVAR_ARCHIVE, "1 = hold weapons with the grip: let go over a holster (1 right shoulder, 2 right hip, 3 chest) to store it, anywhere else to drop it" );
static CVAR_DEFINE_AUTO( vr_hs_radius, "11", FCVAR_ARCHIVE, "how close a hand has to be to a holster to take its weapon (units)" );
static CVAR_DEFINE_AUTO( vr_hs_scale, "1", FCVAR_ARCHIVE, "size of the weapons in the holsters" );
static CVAR_DEFINE_AUTO( vr_hs_follow, "35", FCVAR_ARCHIVE, "how far (degrees) you can turn your head before the holsters follow (the body does not turn with the head)" );
static CVAR_DEFINE_AUTO( vr_hs_item4, "", FCVAR_ARCHIVE, "(saved) pouch slot 1" );
static CVAR_DEFINE_AUTO( vr_hs_item5, "", FCVAR_ARCHIVE, "(saved) pouch slot 2" );
static CVAR_DEFINE_AUTO( vr_hs_item6, "", FCVAR_ARCHIVE, "(saved) pouch slot 3" );
static CVAR_DEFINE_AUTO( vr_pouch, "1", FCVAR_ARCHIVE, "1 = Simon's pouch on your left shoulder (with vr_holster 1): let go there to store, grip it to hold it, take out with the other hand" );
static CVAR_DEFINE_AUTO( vr_pouch_rest_x, "-3", FCVAR_ARCHIVE, "where the pouch hangs: units forward of your head" );
static CVAR_DEFINE_AUTO( vr_pouch_rest_y, "8", FCVAR_ARCHIVE, "where the pouch hangs: units to the left" );
static CVAR_DEFINE_AUTO( vr_pouch_rest_z, "-9", FCVAR_ARCHIVE, "where the pouch hangs: units up (negative = below the eyes)" );
static CVAR_DEFINE_AUTO( vr_pouch_x, "5", FCVAR_ARCHIVE, "the pouch in your hand: units forward of the hand" );
static CVAR_DEFINE_AUTO( vr_pouch_y, "0", FCVAR_ARCHIVE, "the pouch in your hand: units to the left of the hand" );
static CVAR_DEFINE_AUTO( vr_pouch_z, "-3", FCVAR_ARCHIVE, "the pouch in your hand: units above the hand" );
static CVAR_DEFINE_AUTO( vr_pouch_pitch, "0", FCVAR_ARCHIVE, "pouch model: tipped forward or back (degrees)" );
static CVAR_DEFINE_AUTO( vr_pouch_yaw, "0", FCVAR_ARCHIVE, "pouch model: turned (degrees)" );
static CVAR_DEFINE_AUTO( vr_pouch_roll, "0", FCVAR_ARCHIVE, "pouch model: leaning sideways (degrees)" );
static CVAR_DEFINE_AUTO( vr_pouch_scale, "1", FCVAR_ARCHIVE, "pouch model: size" );
static CVAR_DEFINE_AUTO( vr_pouch_spacing, "5", FCVAR_ARCHIVE, "how far apart the three places in the pouch are (units)" );
static CVAR_DEFINE_AUTO( vr_pouch_gap_x, "0", FCVAR_ARCHIVE, "pouch opening: moved away from the body" );
static CVAR_DEFINE_AUTO( vr_pouch_gap_y, "0", FCVAR_ARCHIVE, "pouch opening: moved sideways" );
static CVAR_DEFINE_AUTO( vr_pouch_gap_w, "4", FCVAR_ARCHIVE, "pouch opening: front to back" );
static CVAR_DEFINE_AUTO( vr_pouch_gap_l, "10", FCVAR_ARCHIVE, "pouch opening: side to side" );
static CVAR_DEFINE_AUTO( vr_pouch_gap_floor, "0", FCVAR_ARCHIVE, "pouch opening: height of its floor from the bag's middle (lower = deeper)" );
static CVAR_DEFINE_AUTO( vr_pouch_item_scale, "0.4", FCVAR_ARCHIVE, "size of the things seen in the pouch" );
static CVAR_DEFINE_AUTO( vr_hs_noweapon, "0", 0, "(internal) the right hand holds no weapon" );
static CVAR_DEFINE_AUTO( vr_hs_show, "0", 0, "1 = show the holsters on your body: green = holds a weapon, orange = empty, with their numbers of lines 1 to 3" );
static CVAR_DEFINE_AUTO( vr_hs_pull, "1", FCVAR_ARCHIVE, "1 = aim at a weapon on the floor, hold grip and flick your wrist toward you: it flies to the hand" );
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

static struct
{
	qboolean	active, body_valid;
	int		prev;
	float		body_yaw;
	vec3_t		head;
	char		inv[HS_INV][HS_NAME];	// the weapons in the inventory
	char		hand[2][HS_NAME];	// 0 left, 1 right
	char		dropping[HS_NAME];	// asked the game to drop this, waiting to see it leave the inventory
	int		dropping_count;
	double		drop_check;
	struct { char name[HS_NAME]; int count; double until; } taking[2];	// asked the game to pick this up
	int		hover[2];
	int		aim[2];			// weapon on the floor this hand is pointing at with grip held
	int		pull[2];		// ... and the one flying to it
	double		pull_end[2], pull_next[2];
	vec3_t		prevhead, headvel;
	vec3_t		flick_from[2];		// where the hand was (seen from the head), and how it pointed, a moment ago
	float		flick_pitch[2];
	double		flick_time[2];
	char		wname[HS_NAME];		// what the game holds
	qboolean	started, split;		// split: the game's dual wield is still on but we only hold one of it
	qboolean	support;		// a two handed weapon held by the left hand alone
	char		support_name[HS_NAME];
	vec3_t		cap[4], from[4];	// the weapon seen from the left hand: as taken hold of, and as let go
	qboolean	cap_ok, was_gripping;
	double		blend_start;
	int		pouch_hand;		// which hand holds the pouch, -1 = it hangs on the shoulder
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
	static convar_t *const all[HS_SLOTS] = { &vr_hs_item1, &vr_hs_item2, &vr_hs_item3, &vr_hs_item4, &vr_hs_item5, &vr_hs_item6 };

	return all[i];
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
// the pouch stays upright: only the direction you face (or the hand points) turns it
static void HS_PouchPose( vec3_t pos, vec3_t ang )
{
	vec3_t p, f, l, u;
	float yaw = hs.body_yaw, cy, sy, x = vr_pouch_rest_x.value, y = vr_pouch_rest_y.value, z = vr_pouch_rest_z.value;

	VectorCopy( hs.head, pos );

	if( hs.pouch_hand >= 0 && VR_GetRealHandBasis( hs.pouch_hand, p, f, l, u ))
	{
		VectorCopy( p, pos );
		yaw = RAD2DEG( atan2( f[1], f[0] ));
		x = vr_pouch_x.value;
		y = vr_pouch_y.value;
		z = vr_pouch_z.value;
	}

	cy = cos( DEG2RAD( yaw ));
	sy = sin( DEG2RAD( yaw ));
	pos[0] += cy * x - sy * y;
	pos[1] += sy * x + cy * y;
	pos[2] += z;
	VectorSet( ang, vr_pouch_pitch.value, yaw + vr_pouch_yaw.value, vr_pouch_roll.value );
}

static void HS_SlotPose( int slot, vec3_t pos, vec3_t ang )
{
	if( slot > HS_HOLSTERS )
	{
		// the three places in the pouch, side by side (hanging on the shoulder it is one place to put things in)
		HS_PouchPose( pos, ang );

		if( hs.pouch_hand >= 0 )
		{
			// in the opening, side by side
			float a = DEG2RAD( ang[YAW] ), size = vr_pouch_scale.value;
			float out = vr_pouch_gap_x.value * size, side = ( vr_pouch_gap_y.value + ( slot - HS_HOLSTERS - 2 ) * vr_pouch_gap_l.value / 3.0f ) * size;

			pos[0] += cos( a ) * out - sin( a ) * side;
			pos[1] += sin( a ) * out + cos( a ) * side;
			pos[2] += ( vr_pouch_gap_floor.value + 1.5f ) * size;
		}

		ang[PITCH] = ang[ROLL] = 0.0f;
		return;
	}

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

static void HS_Sound( qboolean holster )
{
	gEngfuncs.Cbuf_AddText( HS_Fmt( "vr_playseg \"weapons/sleeve_generic%d.wav\" 0 0\n", holster ? 3 : 2 ));
}

// a holster is only full if the weapon it names is really carried
static qboolean HS_Full( int i )
{
	return HS_Slot( hs_holster[i], 0 ) != 0;
}

// no more places may name a weapon than you carry of it
static void HS_Dedupe( const char *name )
{
	int have = 0, used = !Q_stricmp( hs.hand[0], name ) + !Q_stricmp( hs.hand[1], name );

	for( int k = 0; k < HS_INV; k++ )
		have += !Q_stricmp( hs.inv[k], name );

	for( int i = 0; i < HS_SLOTS; i++ )
		if( !Q_stricmp( hs_holster[i], name ) && ++used > have )
			HS_Store( i, "" );
}

// into the first free holster. With none free it simply stays in the inventory
static void HS_PutAway( const char *name )
{
	for( int i = 0; i < HS_SLOTS; i++ )
	{
		if( !HS_Full( i ))
		{
			HS_Store( i, name );
			gEngfuncs.Con_Printf( "VR holster: %s went back to holster %d\n", name, i + 1 );
			return;
		}
	}
}

static int HS_Count( const char *name )
{
	int n = 0;

	for( int k = 0; name[0] && k < HS_INV; k++ )
		n += !Q_stricmp( hs.inv[k], name );

	return n;
}

// the game's own drop (the weapon lies there glowing, as from its inventory), at the place and speed of the hand
static void HS_Drop( const char *name, const vec3_t pos, const vec3_t vel, float yaw )
{
	int other = HS_Slot( hs.hand[1], 0 ), slot = HS_Slot( name, other );

	if( !other )
		other = HS_Slot( hs.hand[0], slot );

	if( !slot )
		return;

	// out of the dual wield first
	if( VR_CofDualRaw() && other )
		HS_Send( HS_Fmt( "inventoryequip %d", other ));

	HS_Send( HS_Fmt( "vr_hand_drop %d %s %.1f %.1f %.1f %.1f %.1f %.1f %.1f", slot, name,
		pos[0], pos[1], pos[2], vel[0], vel[1], vel[2], yaw ));
	Q_strncpy( hs.dropping, name, HS_NAME );
	hs.dropping_count = HS_Count( name );
	hs.drop_check = gp_host->realtime + 1.0;
}

// the weapon on the floor nearest to a hand: its entity number, 0 = none in reach
static int HS_Pickup( const char *list, const vec3_t at, char *name )
{
	float best = 22.0f;
	int found = 0;

	while( *list )
	{
		char n[HS_NAME];
		vec3_t p, d;
		int ent, used = 0;

		if( sscanf( list, "%d %31s %f %f %f;%n", &ent, n, &p[0], &p[1], &p[2], &used ) < 5 || !used )
			break;

		list += used;
		VectorSubtract( at, p, d );

		if( VectorLength( d ) < best )
		{
			best = VectorLength( d );
			found = ent;
			Q_strncpy( name, n, HS_NAME );
		}
	}

	return found;
}

// the weapon on the floor a hand points at (ent 0), or where the given one is now
static int HS_Floor( const char *list, int ent, const vec3_t from, const vec3_t dir, vec3_t at, char *name )
{
	float best = 0.965f;	// about 15 degrees
	int found = 0;

	while( *list )
	{
		char n[HS_NAME];
		vec3_t p, d;
		float len, dot;
		int e, used = 0;

		if( sscanf( list, "%d %31s %f %f %f;%n", &e, n, &p[0], &p[1], &p[2], &used ) < 5 || !used )
			break;

		list += used;

		if( ent )
		{
			if( e != ent )
				continue;

			VectorCopy( p, at );
			Q_strncpy( name, n, HS_NAME );
			return e;
		}

		VectorSubtract( p, from, d );
		len = VectorLength( d );

		if( len < 22.0f || len > 380.0f )
			continue;

		dot = DotProduct( d, dir ) / len;

		if( dot > best )
		{
			best = dot;
			found = e;
			VectorCopy( p, at );
			Q_strncpy( name, n, HS_NAME );
		}
	}

	return found;
}

static void HS_Take( int h, int ent, const char *name )
{
	Q_strncpy( hs.taking[h].name, name, HS_NAME );
	hs.taking[h].count = HS_Count( name );
	hs.taking[h].until = gp_host->realtime + 0.8;
	HS_Send( HS_Fmt( "vr_hand_pickup %d", ent ));
}

static qboolean HS_NearPouch( const vec3_t at )
{
	vec3_t p, a, d;

	HS_PouchPose( p, a );
	VectorSubtract( at, p, d );
	return VectorLength( d ) < vr_hs_radius.value + 2.0f;
}

void VR_HolsterTick( void )
{
	static cvar_t *cv_buttons, *cv_wname, *cv_inv, *cv_pickups;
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
		cv_pickups = gEngfuncs.pfnGetCvarPointer( "vr_in_pickups" );
	}

	if( !cv_buttons || !cv_wname || !cv_inv || !cv_pickups )
		return;

	dt = (float)( now - hs.last_time );

	// a new map or a loaded game: what lay around goes back to the holsters, the hands start from what the game holds
	if( !hs.active || hs.world != gp_cl->models[1] || dt < -0.5f )
	{
		for( int i = 0; i < HS_SLOTS; i++ )
			Q_strncpy( hs_holster[i], HS_Holster( i )->string, HS_NAME );

		if( hs.hand[0][0] )
			HS_PutAway( hs.hand[0] );

		hs.hand[0][0] = hs.hand[1][0] = 0;
		hs.dropping[0] = 0;
		memset( hs.taking, 0, sizeof( hs.taking ));
		hs.aim[0] = hs.aim[1] = hs.pull[0] = hs.pull[1] = 0;
		hs.hover[0] = hs.hover[1] = -1;
		hs.pouch_hand = -1;
		hs.cap_ok = hs.was_gripping = false;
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

	for( int h = 0; h < 2; h++ )
	{
		have[h] = VR_GetRealHandBasis( h, pos[h], f[h], l[h], u[h] );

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

	// the game put something into your hand by itself (story, scripts, a loaded game)
	if( wname[0] && !Q_stristr( wname, "dual" ) && ( !hs.started || ( Q_stricmp( wname, hs.wname ) && gp_host->realtime > hs.pending )))
	{
		int stored = -1, free_ = -1;

		for( int i = HS_SLOTS - 1; i >= 0; i-- )
		{
			if( !Q_stricmp( hs_holster[i], wname ))
				stored = i;
			if( !HS_Full( i ))
				free_ = i;
		}

		if( !HS_Fists( wname ) && HS_Slot( wname, 0 ) && Q_stricmp( wname, hs.hand[0] ))
		{
			if( buttons & ( 1 << HSB_RGRIP ))
			{
				if( stored >= 0 )
					HS_Store( stored, "" );
				Q_strncpy( hs.hand[1], wname, HS_NAME );
				hs.support = false;
			}
			else if( stored < 0 )
			{
				// not gripped: into a holster; with all full it falls, except right after loading
				if( free_ >= 0 )
					HS_Store( free_, wname );
				else if( hs.started && have[1] )
					HS_Drop( wname, pos[1], vec3_origin, 0.0f );
			}
		}

		hs.started = true;
		Q_strncpy( hs.wname, wname, HS_NAME );
	}
	else
	{
		Q_strncpy( hs.wname, wname, HS_NAME );
	}

	// did the game let go of what was dropped? (some it refuses to drop)
	if( hs.dropping[0] && gp_host->realtime > hs.drop_check )
	{
		if( HS_Count( hs.dropping ) >= hs.dropping_count )
			HS_PutAway( hs.dropping );

		hs.dropping[0] = 0;
	}

	// did a pickup arrive?
	for( int h = 0; h < 2; h++ )
	{
		char name[HS_NAME];

		if( !hs.taking[h].name[0] )
			continue;

		Q_strncpy( name, hs.taking[h].name, HS_NAME );

		if( HS_Count( name ) > hs.taking[h].count )
		{
			hs.taking[h].name[0] = 0;

			if(( buttons & ( 1 << ( h ? HSB_RGRIP : HSB_LGRIP ))) && !hs.hand[h][0] )
			{
				Q_strncpy( hs.hand[h], name, HS_NAME );
				HS_Apply();
				HS_Sound( false );
			}
			else HS_PutAway( name );

			HS_Dedupe( name );
		}
		else if( gp_host->realtime > hs.taking[h].until )
		{
			hs.taking[h].name[0] = 0;
			gEngfuncs.Con_Printf( "VR holster: the game did not let the %s be picked up (six inventory slots full?)\n", name );
		}
	}

	// the head's own movement does not count as a flick
	if( dt > 0.0f )
	{
		VectorSubtract( hs.head, hs.prevhead, hs.headvel );
		VectorScale( hs.headvel, 1.0f / dt, hs.headvel );
	}

	VectorCopy( hs.head, hs.prevhead );

	// used up, dropped or taken away by the game
	for( int h = 0; h < 2; h++ )
		if( hs.hand[h][0] && cv_inv->string[0] && gp_host->realtime > hs.pending && !HS_Slot( hs.hand[h], 0 ))
			hs.hand[h][0] = 0;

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

			if(( hs.hand[h][0] != 0 ) == HS_Full( i ))
				continue;

			if( i >= HS_HOLSTERS && ( !vr_pouch.value || hs.pouch_hand == h || ( !hs.hand[h][0] && hs.pouch_hand < 0 )))
				continue;

			HS_SlotPose( i + 1, p, an );
			VectorSubtract( pos[h], p, d );

			if( VectorLength( d ) < best )
			{
				best = VectorLength( d );
				hover[h] = i;
			}
		}

		if( hs.pouch_hand == h )
		{
			if( !grip || !vr_pouch.value )
			{
				hs.pouch_hand = -1;
				HS_Sound( true );
			}

			continue;
		}

		if( hs.hand[h][0] )
		{
			if( grip )
				continue;

			if( h == 1 && !hs.hand[0][0] && ( buttons & ( 1 << HSB_LGRIP )) && VR_LeftGripping( ))
			{
				// the other hand has it by the fore end: the weapon goes with that hand from now on, wherever the right
				// one was (never into a holster while it is held)
				if( !VR_SupportCapture( hs.from ))
					continue;

				if( !hs.cap_ok )
					memcpy( hs.cap, hs.from, sizeof( hs.cap ));

				hs.blend_start = gp_host->realtime;

				Q_strncpy( hs.support_name, hs.hand[1], HS_NAME );
				hs.support = true;
				hs.hand[1][0] = 0;
				continue;
			}

			if( hover[h] >= 0 )
			{
				HS_Store( hover[h], hs.hand[h] );
				hs.hand[h][0] = 0;
				HS_Haptic( h, 2000.0f );
				HS_Sound( true );

				// one of two: back to the game's single weapon
				if( VR_CofDualRaw( ))
				{
					hs.split = true;
					if( h == 0 )
						HS_Apply();
					else if( hs.hand[0][0] )
						HS_Send( HS_Fmt( "inventoryequip %d", HS_Slot( hs.hand[0], 0 )));
					hs.split = true;
				}
			}
			else
			{
				char gone[HS_NAME];

				Q_strncpy( gone, hs.hand[h], HS_NAME );
				hs.hand[h][0] = 0;	// (first: the drop looks for a copy that no hand holds)
				HS_Drop( gone, pos[h], hs.handvel[h], RAD2DEG( atan2( f[h][1], f[h][0] )));
			}
		}
		else if( pressed & ( 1 << bit ))
		{
			char found[HS_NAME];
			int ent;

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
						continue;
					}
				}
			}

			if( hover[h] >= 0 && HS_Slot( hs_holster[hover[h]], 0 ))
			{
				Q_strncpy( hs.hand[h], hs_holster[hover[h]], HS_NAME );
				HS_Store( hover[h], "" );
				HS_Haptic( h, 2000.0f );
				HS_Sound( false );
				HS_Apply();
			}
			else if( vr_pouch.value && hs.pouch_hand < 0 && HS_NearPouch( pos[h] ))
			{
				hs.pouch_hand = h;
				hs.pull[h] = 0;
				HS_Haptic( h, 2000.0f );
				HS_Sound( false );
			}
			else if( !( h == 0 && VR_LeftGripping( )) && ( ent = HS_Pickup( cv_pickups->string, pos[h], found )) != 0 )
			{
				// off the floor, by the game's own pickup
				HS_Take( h, ent, found );
				HS_Haptic( h, 2000.0f );
				hs.pull[h] = 0;
			}
			else if( vr_hs_pull.value && !( h == 0 && VR_LeftGripping( )))
			{
				vec3_t at;

				if(( hs.aim[h] = HS_Floor( cv_pickups->string, 0, pos[h], f[h], at, found )) != 0 )
					HS_Haptic( h, 900.0f );
			}
		}
	}

	for( int h = 0; h < 2; h++ )
	{
		qboolean grip = ( buttons & ( 1 << ( h ? HSB_RGRIP : HSB_LGRIP ))) != 0;
		char name[HS_NAME];
		vec3_t at, rel, in;

		// a buzz the moment a hand is at a holster that would take or give
		if( hover[h] >= 0 && hs.hover[h] != hover[h] && !hs.taking[h].name[0] )
			HS_Haptic( h, 1200.0f );

		hs.hover[h] = hover[h];

		if( !have[h] )
			continue;

		if( !grip || hs.hand[h][0] || ( h == 0 && VR_LeftGripping( )))
			hs.aim[h] = 0;

		if( h == 0 && VR_LeftGripping( ))
			hs.pull[h] = 0;

		// the flick: within a fifth of a second the hand came 6 units toward you, or the wrist snapped up by 28 degrees
		if( hs.aim[h] )
		{
			float pitch = RAD2DEG( asin( bound( -1.0f, f[h][2], 1.0f )));

			VectorSubtract( pos[h], hs.head, rel );
			VectorSubtract( hs.head, pos[h], in );
			VectorNormalize( in );
			VectorSubtract( rel, hs.flick_from[h], at );

			if( hs.flick_time[h] != 0.0 && ( DotProduct( at, in ) > 6.0f || pitch - hs.flick_pitch[h] > 28.0f ))
			{
				hs.pull[h] = hs.aim[h];
				hs.aim[h] = 0;
				hs.pull_end[h] = gp_host->realtime + 0.55;
				hs.pull_next[h] = 0.0;
				HS_Haptic( h, 2000.0f );
			}
			else if( hs.flick_time[h] == 0.0 || gp_host->realtime - hs.flick_time[h] > 0.2 )
			{
				VectorCopy( rel, hs.flick_from[h] );
				hs.flick_pitch[h] = pitch;
				hs.flick_time[h] = gp_host->realtime;
			}
		}
		else hs.flick_time[h] = 0.0;

		if( !hs.pull[h] )
			continue;

		if( hs.hand[h][0] || gp_host->realtime > hs.pull_end[h] + 0.8
			|| !HS_Floor( cv_pickups->string, hs.pull[h], pos[h], f[h], at, name ))
		{
			hs.pull[h] = 0;
			continue;
		}

		VectorSubtract( at, pos[h], rel );

		// caught with the grip held
		if( grip && VectorLength( rel ) < 28.0f )
		{
			HS_Take( h, hs.pull[h], name );
			HS_Haptic( h, 2000.0f );
			hs.pull[h] = 0;
		}
		else if( gp_host->realtime < hs.pull_end[h] && gp_host->realtime >= hs.pull_next[h] )
		{
			// aimed again at where the hand is now
			hs.pull_next[h] = gp_host->realtime + 0.08;
			gEngfuncs.Cbuf_AddText( HS_Fmt( "vr_hand_pull %d %.1f %.1f %.1f %.2f\n", hs.pull[h], pos[h][0], pos[h][1], pos[h][2],
				(float)( hs.pull_end[h] - gp_host->realtime )));
		}
	}

	// the fore end let go while it was all that held the weapon
	if( hs.support && ( !( buttons & ( 1 << HSB_LGRIP )) || !have[0] ))
	{
		vec3_t p, a, b, c;

		if( VR_GetWeaponHand( p, a, b, c ))
			HS_Drop( hs.support_name, p, hs.handvel[0], RAD2DEG( atan2( a[1], a[0] )));

		hs.support = false;
	}

	{
		qboolean gripping = hs.hand[1][0] && !hs.support && VR_LeftGripping();

		if( gripping && !hs.was_gripping )
			hs.cap_ok = VR_SupportCapture( hs.cap );
		else if( !gripping && !hs.support )
			hs.cap_ok = false;

		hs.was_gripping = gripping;
	}

	gEngfuncs.Cvar_SetValue( "vr_hs_noweapon", ( VR_HolsterHidesWeapon() || hs.support ) ? 1.0f : 0.0f );

	// grips at a holster or holding something are ours; with nothing in the right hand nothing shoots
	for( int h = 0; h < 2; h++ )
		if( hs.hand[h][0] || hover[h] >= 0 || hs.aim[h] || hs.pull[h] || hs.taking[h].name[0] || hs.pouch_hand == h )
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
	if( !hs.active || hs.support || HS_Fists( hs.wname ))
		return false;

	// just taken out, and the game still has the one before in the hand: show nothing rather than the wrong one
	if( hs.hand[1][0] )
		return gp_host->realtime <= hs.pending && !Q_stristr( hs.wname, "dual" ) && Q_stricmp( hs.hand[1], hs.wname ) != 0;

	return HS_Slot( hs.wname, 0 ) || Q_stristr( hs.wname, "dual" );
}

// the right hand holds nothing: an empty hand is to be drawn there
qboolean VR_HolsterRightEmpty( void )
{
	return hs.active && !hs.hand[1][0] && ( hs.support || VR_HolsterHidesWeapon() || !hs.wname[0] );
}

int VR_HolsterPouchHand( void )
{
	return hs.active ? hs.pouch_hand : -1;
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
	vec3_t p, f, l, u, r[4];
	float k, dot;

	if( !VR_HolsterSupport( ))
		return VR_GetHandBasis( 1, pos, fwd, left, up );

	if( !VR_GetRealHandBasis( 0, p, f, l, u ))
		return false;

	// from where the weapon was when the right hand let go, to how the left hand first took hold of it
	k = bound( 0.0f, (float)( gp_host->realtime - hs.blend_start ) / 0.05f, 1.0f );
	k = k * k * ( 3.0f - 2.0f * k );

	for( int i = 0; i < 4; i++ )
	{
		VectorSubtract( hs.cap[i], hs.from[i], r[i] );
		VectorMA( hs.from[i], k, r[i], r[i] );
	}

	VectorMA( p, r[0][0], f, pos );
	VectorMA( pos, r[0][1], l, pos );
	VectorMA( pos, r[0][2], u, pos );

	VectorScale( f, r[1][0], fwd );
	VectorMA( fwd, r[1][1], l, fwd );
	VectorMA( fwd, r[1][2], u, fwd );
	VectorNormalize( fwd );
	VectorScale( f, r[3][0], up );
	VectorMA( up, r[3][1], l, up );
	VectorMA( up, r[3][2], u, up );
	dot = DotProduct( up, fwd );
	VectorMA( up, -dot, fwd, up );
	VectorNormalize( up );
	CrossProduct( up, fwd, left );
	return true;
}

// 0..5 holsters and pouch places, 6 a weapon carried in the left hand, 7 the pouch itself (what lies on the floor is the game's own object)
qboolean VR_HolsterDraw( int idx, vec3_t origin, vec3_t angles, float *scale, char *model, size_t modelsize )
{
	const char *name;
	vec3_t ang = { 0.0f, 0.0f, 0.0f };

	if( !hs.active )
		return false;

	if( idx == HS_SLOTS + 1 )
	{
		if( !vr_pouch.value || hs.pouch_hand < 0 )
			return false;	// it is only there when you hold it

		HS_PouchPose( origin, ang );
		VectorSet( angles, -ang[PITCH], ang[YAW], ang[ROLL] );
		*scale = vr_pouch_scale.value > 0.0f ? vr_pouch_scale.value : 1.0f;
		Q_strncpy( model, "models/cutscene/simon_clothes.mdl", modelsize );
		return true;
	}

	if( idx >= 0 && idx < HS_SLOTS )
	{
		if( idx >= HS_HOLSTERS && hs.pouch_hand < 0 )
			return false;	// what is in the pouch is seen when you hold it

		name = hs_holster[idx];

		if( !HS_Slot( name, 0 ))
			return false;

		HS_SlotPose( idx + 1, origin, ang );

		if( idx >= HS_HOLSTERS )
		{
			VectorSet( angles, 0.0f, ang[YAW] + 90.0f, 90.0f );
			*scale = vr_pouch_item_scale.value > 0.0f ? vr_pouch_item_scale.value : 0.4f;
			Q_snprintf( model, modelsize, "models/weapons/%s/w_%s.mdl", name, name );
			return true;
		}
	}
	else
	{
		vec3_t f, l, u;

		name = hs.hand[0];

		if(( VR_CofDualRaw() && !VR_HolsterHidesDual( )) || !VR_GetRealHandBasis( 0, origin, f, l, u ))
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

qboolean VR_HolsterDebug( void )
{
	return hs.active && vr_hs_show.value != 0.0f;
}

// vr_hs_show: each holster as a ball of the size a hand has to be in, with 1, 2 or 3 strokes above it
void VR_HolsterDrawDebug( void )
{
	if( !VR_HolsterDebug( ))
		return;

	pglLineWidth( 2.0f );

	for( int i = 0; i < HS_SLOTS; i++ )
	{
		vec3_t c, ang;
		float r = vr_hs_radius.value;

		HS_SlotPose( i + 1, c, ang );

		if( HS_Full( i ))
			pglColor3f( 0.2f, 1.0f, 0.3f );
		else pglColor3f( 1.0f, 0.6f, 0.1f );

		for( int axis = 0; axis < 3; axis++ )
		{
			pglBegin( GL_LINE_LOOP );

			for( int k = 0; k < 24; k++ )
			{
				float a = k * ( M_PI_F * 2.0f / 24.0f );
				vec3_t p;

				VectorCopy( c, p );
				p[axis] += cos( a ) * r;
				p[( axis + 1 ) % 3] += sin( a ) * r;
				pglVertex3f( p[0], p[1], p[2] );
			}

			pglEnd();
		}

		pglBegin( GL_LINES );

		for( int k = 0; k <= i; k++ )
		{
			pglVertex3f( c[0], c[1] + k * 1.5f, c[2] + r + 1.0f );
			pglVertex3f( c[0], c[1] + k * 1.5f, c[2] + r + 4.0f );
		}

		pglEnd();
	}
}

// vr_pouch_learn: the pouch hangs where the right controller is now
static void HS_PouchLearn_f( void )
{
	vec3_t p, f, l, u, d;
	float cy = cos( DEG2RAD( hs.body_yaw )), sy = sin( DEG2RAD( hs.body_yaw ));

	if( !hs.active || !VR_GetRealHandBasis( 1, p, f, l, u ))
		return;

	VectorSubtract( p, hs.head, d );
	gEngfuncs.Cvar_SetValue( "vr_pouch_rest_x", d[0] * cy + d[1] * sy );
	gEngfuncs.Cvar_SetValue( "vr_pouch_rest_y", -d[0] * sy + d[1] * cy );
	gEngfuncs.Cvar_SetValue( "vr_pouch_rest_z", d[2] );
}

// vr_pouch_print: all the pouch's numbers, to send along
static void HS_PouchPrint_f( void )
{
	const convar_t *all[] = { &vr_pouch_rest_x, &vr_pouch_rest_y, &vr_pouch_rest_z, &vr_pouch_x, &vr_pouch_y, &vr_pouch_z,
		&vr_pouch_pitch, &vr_pouch_yaw, &vr_pouch_roll, &vr_pouch_scale, &vr_pouch_gap_x, &vr_pouch_gap_y, &vr_pouch_gap_w, &vr_pouch_gap_l,
		&vr_pouch_gap_floor, &vr_pouch_item_scale };

	for( int i = 0; i < (int)( sizeof( all ) / sizeof( all[0] )); i++ )
		gEngfuncs.Con_Printf( "%s %g\n", all[i]->name, all[i]->value );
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
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_show );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_item4 );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_item5 );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_item6 );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_rest_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_rest_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_rest_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_spacing );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_gap_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_gap_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_gap_w );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_gap_l );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_gap_floor );
	gEngfuncs.Cvar_RegisterVariable( &vr_pouch_item_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_noweapon );
	gEngfuncs.Cmd_AddCommand( "vr_pouch_learn", HS_PouchLearn_f, "the pouch hangs where the right controller is now" );
	gEngfuncs.Cmd_AddCommand( "vr_pouch_print", HS_PouchPrint_f, "print the pouch settings" );
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_pull );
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
