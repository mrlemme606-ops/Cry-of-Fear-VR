/*
gl_vr_holster.c - weapons in holsters on your body (vr_holster 1)
Copyright (C) 2026 Cry of Fear VR

The three hotkey slots of the game (1, 2, 3) are three holsters: slot 1 on the back, slot 2 on the right hip, slot 3 on the chest.
What a slot holds is shown there. With empty hands, grip a holster to take its weapon, and keep the grip held: letting go puts the
weapon back. A weapon in each hand (two holsters) is a dual wield. A holstered weapon can not shoot.

How it works with the game: taking a weapon presses its hotkey ("slotN"), a weapon in each hand asks the game's own dual wield
(vr_dualwield, in_vr.c), and holstering it again takes the weapon out of the hand with vr_hs_unequip (the hotkey of the held weapon
again). If the game does not put it away, it is hidden and can not shoot instead.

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

enum
{
	HM_NONE = 0,	// nothing in the hands
	HM_SINGLE,	// one weapon (the game's weapon in the right hand)
	HM_DUAL		// one in each hand
};

#define HS_SLOTS	3

static CVAR_DEFINE_AUTO( vr_holster, "0", FCVAR_ARCHIVE, "1 = weapons are carried in holsters on your body: slot 1 on the back, 2 on the right hip, 3 on the chest. Grip one to take the weapon, let go of the grip to put it back" );
static CVAR_DEFINE_AUTO( vr_hs_radius, "11", FCVAR_ARCHIVE, "how close a hand has to be to a holster to take its weapon (units)" );
static CVAR_DEFINE_AUTO( vr_hs_scale, "1", FCVAR_ARCHIVE, "size of the weapons in the holsters" );
static CVAR_DEFINE_AUTO( vr_hs_follow, "35", FCVAR_ARCHIVE, "how far (degrees) you can turn your head before the holsters follow (the body does not turn with the head)" );
static CVAR_DEFINE_AUTO( vr_hs_unequip, "slot%d", FCVAR_ARCHIVE, "the command that puts the weapon in your hand away (%d = its hotkey). Empty = the weapon is only hidden" );
static CVAR_DEFINE_AUTO( vr_hs_debug, "0", 0, "1 = say what the holsters do, and what is in them" );
static CVAR_DEFINE_AUTO( vr_hs1_x, "-12", FCVAR_ARCHIVE, "holster 1 (back): forward of the head (in the body's axes)" );
static CVAR_DEFINE_AUTO( vr_hs1_y, "-4", FCVAR_ARCHIVE, "holster 1 (back): to the left of the head (negative = right)" );
static CVAR_DEFINE_AUTO( vr_hs1_z, "-12", FCVAR_ARCHIVE, "holster 1 (back): above the head (negative = below)" );
static CVAR_DEFINE_AUTO( vr_hs1_pitch, "-55", FCVAR_ARCHIVE, "holster 1 (back): pitch (positive = muzzle down)" );
static CVAR_DEFINE_AUTO( vr_hs1_yaw, "0", FCVAR_ARCHIVE, "holster 1 (back): yaw, from the body's forward" );
static CVAR_DEFINE_AUTO( vr_hs1_roll, "0", FCVAR_ARCHIVE, "holster 1 (back): roll" );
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

static struct
{
	qboolean	active;
	int		prev;
	float		body_yaw;
	qboolean	body_valid;
	vec3_t		head;
	char		name[HS_SLOTS + 1][64];	// what is in hotkey slot 1..3 (without "weapon_")
	int		owner[2];		// the slot whose weapon each hand holds (0 left, 1 right), 0 = nothing
	int		hover[2];		// the holster each hand is at, 0 = none
	int		ap_mode, ap_a, ap_b;	// what was asked of the game: mode, right hand slot, left hand slot
	int		game_slot;		// the slot whose weapon the game holds (0 = something else, or nothing)
	qboolean	virtual_hide;		// the game did not put the weapon away: it is hidden and can not shoot
	int		uneq_slot;
	double		uneq_time, cmd_next;
	int		mask_sent;
	double		dbg_next;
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

// what the game keeps for a slot is a path ("inventoryitems/weapons/weapon_glock.txt"): the weapon's own name is "glock"
static void HS_Normalize( char *name )
{
	char *p, *dot;

	if(( p = strrchr( name, '/' )) != NULL || ( p = strrchr( name, '\\' )) != NULL )
		memmove( name, p + 1, strlen( p + 1 ) + 1 );

	if(( dot = strchr( name, '.' )) != NULL )
		*dot = 0;

	if( !Q_strnicmp( name, "weapon_", 7 ))
		memmove( name, name + 7, strlen( name + 7 ) + 1 );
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

static void HS_Reset( void )
{
	hs.active = false;
	hs.owner[0] = hs.owner[1] = 0;
	hs.hover[0] = hs.hover[1] = 0;
	hs.ap_mode = HM_NONE;
	hs.virtual_hide = false;
	hs.uneq_slot = 0;
	hs.body_valid = false;

	if( hs.mask_sent )
	{
		hs.mask_sent = 0;
		gEngfuncs.Cvar_SetValue( "vr_in_mask2", 0.0f );
	}
}

static void HS_Send( const char *cmd )
{
	if( vr_hs_debug.value )
		gEngfuncs.Con_Printf( "VR holster: %s\n", cmd );

	gEngfuncs.Cbuf_AddText( HS_Fmt( "%s\n", cmd ));
}

void VR_HolsterTick( void )
{
	static cvar_t *cv_buttons, *cv_wname;
	vec3_t hpos[2], hfwd[2], hleft[2], hup[2];
	qboolean have[2];
	int buttons, pressed, h, i, n, mode, a = 0, b = 0, mask = 0;
	double now = gp_cl ? gp_cl->time : 0.0;
	float head_yaw, diff, follow = bound( 5.0f, vr_hs_follow.value, 120.0f );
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
	}

	hs.active = true;
	buttons = cv_buttons ? (int)cv_buttons->value : 0;
	pressed = buttons & ~hs.prev;
	hs.prev = buttons;
	wname = cv_wname ? cv_wname->string : "";

	// the body: it stays where it is until the head has turned too far from it, then it is pulled along
	VR_GetHeadGame( hs.head, &head_yaw );

	if( !hs.body_valid )
	{
		hs.body_yaw = head_yaw;
		hs.body_valid = true;
	}

	diff = head_yaw - hs.body_yaw;

	while( diff > 180.0f ) diff -= 360.0f;
	while( diff < -180.0f ) diff += 360.0f;

	if( diff > follow ) hs.body_yaw += diff - follow;
	else if( diff < -follow ) hs.body_yaw += diff + follow;

	// what is in the holsters, and what the game holds
	hs.game_slot = 0;

	for( i = 1; i <= HS_SLOTS; i++ )
	{
		if( VR_CofSlotName( i, hs.name[i], sizeof( hs.name[i] )))
			HS_Normalize( hs.name[i] );
		else hs.name[i][0] = 0;

		if( hs.name[i][0] && wname[0] && Q_stristr( wname, hs.name[i] ))
			hs.game_slot = i;
	}

	// the hands: grip to take, keep gripping to hold, let go to put back
	for( h = 0; h < 2; h++ )
	{
		int bit = h ? HSB_RGRIP : HSB_LGRIP;
		qboolean grip = ( buttons & ( 1 << bit )) != 0;
		float best = vr_hs_radius.value;

		have[h] = VR_GetHandBasis( h, hpos[h], hfwd[h], hleft[h], hup[h] );
		hs.hover[h] = 0;

		if( have[h] )
		{
			for( i = 1; i <= HS_SLOTS; i++ )
			{
				vec3_t p, an, d;
				float dist;

				if( !hs.name[i][0] || hs.owner[1 - h] == i )
					continue;

				HS_SlotPose( i, p, an );
				VectorSubtract( hpos[h], p, d );
				dist = sqrt( DotProduct( d, d ));

				if( dist < best )
				{
					best = dist;
					hs.hover[h] = i;
				}
			}
		}

		if( hs.owner[h] )
		{
			if( !grip || !have[h] )
			{
				if( vr_hs_debug.value )
					gEngfuncs.Con_Printf( "VR holster: the %s hand puts %s back\n", h ? "right" : "left", hs.name[hs.owner[h]] );

				hs.owner[h] = 0;
				HS_Haptic( h, 1200.0f );
			}
		}
		else if( grip && ( pressed & ( 1 << bit )) && hs.hover[h] )
		{
			hs.owner[h] = hs.hover[h];
			HS_Haptic( h, 2000.0f );

			if( vr_hs_debug.value )
				gEngfuncs.Con_Printf( "VR holster: the %s hand takes %s (slot %d)\n", h ? "right" : "left", hs.name[hs.owner[h]], hs.owner[h] );
		}
	}

	// what the hands hold is what the game must hold
	n = ( hs.owner[0] != 0 ) + ( hs.owner[1] != 0 );

	if( n == 2 )
	{
		mode = HM_DUAL;
		a = hs.owner[1];
		b = hs.owner[0];
	}
	else if( n == 1 )
	{
		mode = HM_SINGLE;
		a = hs.owner[1] ? hs.owner[1] : hs.owner[0];
	}
	else mode = HM_NONE;

	// a weapon that did not go away when it was asked to is hidden instead
	if( hs.uneq_slot && now > hs.uneq_time + 0.9 )
	{
		if( hs.game_slot == hs.uneq_slot && !hs.virtual_hide )
		{
			hs.virtual_hide = true;

			gEngfuncs.Con_Printf( "VR holster: the game did not put %s away (vr_hs_unequip \"%s\"), it is hidden instead\n", hs.name[hs.uneq_slot], vr_hs_unequip.string );
		}

		hs.uneq_slot = 0;
	}

	if( mode != HM_NONE || hs.game_slot == 0 )
		hs.virtual_hide = false;

	if( now > hs.cmd_next )
	{
		if( mode == HM_SINGLE )
		{
			if( hs.ap_mode != HM_SINGLE || hs.ap_a != a || hs.game_slot != a )
			{
				// the game already holds it (it was only hidden): nothing to press
				if( hs.game_slot != a || hs.ap_mode == HM_DUAL )
					HS_Send( HS_Fmt( "slot%d", a ));

				hs.ap_mode = HM_SINGLE;
				hs.ap_a = a;
				hs.ap_b = 0;
				hs.cmd_next = now + 0.6;
			}
		}
		else if( mode == HM_DUAL )
		{
			if( hs.ap_mode != HM_DUAL || hs.ap_a != a || hs.ap_b != b )
			{
				HS_Send( HS_Fmt( "vr_dualwield %s %s", hs.name[a], hs.name[b] ));
				hs.ap_mode = HM_DUAL;
				hs.ap_a = a;
				hs.ap_b = b;
				hs.cmd_next = now + 0.8;
			}
		}
		else
		{
			// empty hands. From a dual wield first back to one weapon (that is the game's way out of it), then that one is put away
			if( hs.ap_mode == HM_DUAL )
			{
				HS_Send( HS_Fmt( "slot%d", hs.ap_a ));
				hs.ap_mode = HM_SINGLE;
				hs.cmd_next = now + 0.6;
			}
			else if( hs.game_slot != 0 && !hs.virtual_hide && !hs.uneq_slot )
			{
				const char *tpl = vr_hs_unequip.string;

				if( tpl[0] )
				{
					char cmd[96];

					HS_SlotCommand( tpl, hs.game_slot, cmd, sizeof( cmd ));
					HS_Send( cmd );
					hs.uneq_slot = hs.game_slot;
					hs.uneq_time = now;
				}
				else hs.virtual_hide = true;

				hs.ap_mode = HM_NONE;
				hs.cmd_next = now + 0.6;
			}
			else hs.ap_mode = HM_NONE;
		}
	}

	// the grips belong to the holsters while a hand holds a weapon or is at one: they must not also open doors. A weapon that is put away
	// can not shoot
	for( h = 0; h < 2; h++ )
		if( hs.owner[h] || hs.hover[h] )
			mask |= 1 << ( h ? HSB_RGRIP : HSB_LGRIP );

	if( hs.virtual_hide )
		mask |= ( 1 << HSB_RTRIGGER ) | ( 1 << HSB_B );

	if( mask != hs.mask_sent )
	{
		hs.mask_sent = mask;
		gEngfuncs.Cvar_SetValue( "vr_in_mask2", (float)mask );
	}

	if( vr_hs_debug.value && now > hs.dbg_next )
	{
		hs.dbg_next = now + 1.0;
		gEngfuncs.Con_Printf( "VR holster: slots '%s' '%s' '%s' | game holds slot %d ('%s')%s | left holds %d, right holds %d | hands at %d %d\n",
			hs.name[1], hs.name[2], hs.name[3], hs.game_slot, wname, hs.virtual_hide ? " (hidden)" : "", hs.owner[0], hs.owner[1], hs.hover[0], hs.hover[1] );
	}
}

// the weapon in holster idx (0..2), if one is to be drawn: where, how, and what it is. False = not this one
qboolean VR_HolsterDraw( int idx, vec3_t origin, vec3_t angles, float *scale, char *model, size_t modelsize )
{
	int slot = idx + 1;
	vec3_t ang;

	if( !hs.active || slot < 1 || slot > HS_SLOTS || !hs.name[slot][0] )
		return false;

	// in a hand
	if( hs.owner[0] == slot || hs.owner[1] == slot )
		return false;

	HS_SlotPose( slot, origin, ang );

	// entity angles keep the pitch negated
	angles[PITCH] = -ang[PITCH];
	angles[YAW] = ang[YAW];
	angles[ROLL] = ang[ROLL];

	*scale = vr_hs_scale.value > 0.0f ? vr_hs_scale.value : 1.0f;
	Q_snprintf( model, modelsize, "models/weapons/%s/w_%s.mdl", hs.name[slot], hs.name[slot] );
	return true;
}

// the game holds a weapon that is put away (it could not be taken out of the hand): it is not drawn
qboolean VR_HolsterHidesWeapon( void )
{
	return hs.active && hs.virtual_hide;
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
	gEngfuncs.Cvar_RegisterVariable( &vr_hs_unequip );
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
