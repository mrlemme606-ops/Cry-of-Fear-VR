/*
gl_vr_dual.c - reloading the pistols of a dual wield, where neither hand is free
Cry of Fear VR project

  B (right) / X (left)          the magazine of that pistol falls out. the round in the chamber stays
  strike the pistol down        onto the pouch at either hip: it takes a new magazine
  on the hip
  strike an open pistol         against your chest, or against the other hand: the slide slams shut

Only pistols, only while dual wielding (vr_rl_manual 1). The game keeps the two pistols' rounds apart from everything else, the engine
publishes them (vr_in_dl_*, vr_in_dr_*) and changes them (vr_dual_set).

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
*/
#include "gl_vr.h"
#include "xash3d_mathlib.h"

// bits of vr_in_buttons / vr_in_mask (engine/client/input/in_vr.c)
enum { RLBUT_RTRIGGER = 0, RLBUT_LTRIGGER = 1, RLBUT_B = 5, RLBUT_X = 6 };

static CVAR_DEFINE_AUTO( vr_rl_dual, "0", FCVAR_ARCHIVE, "1 = the pistols of a dual wield are reloaded by hand (eject, strike on the hip, strike the slide shut). 0 = the game reloads them as usual" );
static CVAR_DEFINE_AUTO( vr_rl_dual_speed, "28", FCVAR_ARCHIVE, "dual wield: how hard a pistol has to be struck to shut its slide" );
static CVAR_DEFINE_AUTO( vr_rl_dual_radius, "9", FCVAR_ARCHIVE, "dual wield: how close a pistol has to come to a hip, your chest or the other hand" );

typedef struct
{
	int		type;				// 3 Glock, 7 P345, 19 VP70, 0 none
	int		clip, reserve;
	qboolean	mag_out, slide_back;
	double		until;				// a change just asked for counts at once
	int		expect;
	vec3_t		prev, vel;
	double		ready_at;
} dual_side_t;

static dual_side_t side_[2];	// 0 = left, 1 = right
static double dual_time;

static const struct { int type, cap; const char *model, *base, *magout, *magin, *slide; } dual_guns[] =
{
	{ 3, 15, "models/weapons/glock/v_glock.mdl", "v_glock",
		"weapons_new/glock/glock_magout.wav", "weapons_new/glock/glock_magin.wav", "weapons_new/glock/glock_slide.wav" },
	{ 7, 8, "models/weapons/p345/v_p345.mdl", "v_p345",
		"weapons_new/p345/p345_magout.wav", "weapons_new/p345/p345_magin.wav", "weapons_new/p345/p345_slide.wav" },
	{ 19, 18, "models/weapons/vp70/v_vp70.mdl", "v_vp70",
		"weapons_new/vp70/vp70_magout.wav", "weapons_new/vp70/vp70_magin.wav", "weapons_new/vp70/vp70_cock.wav" },
};

static int Dual_Gun( int type )
{
	int i;

	for( i = 0; i < 3; i++ )
	{
		if( dual_guns[i].type == type )
			return i;
	}

	return -1;
}

static int Dual_Cvar( const char *name )
{
	cvar_t *cv = gEngfuncs.pfnGetCvarPointer( name );

	return cv ? (int)cv->value : 0;
}

void VR_DualInit( void )
{
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_dual );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_dual_speed );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_dual_radius );
}

qboolean VR_DualManaged( void )
{
	if( !vr_rl_dual.value )
		return false;

	return Dual_Gun( Dual_Cvar( "vr_in_dl_type" )) >= 0 || Dual_Gun( Dual_Cvar( "vr_in_dr_type" )) >= 0;
}

static void Dual_Buzz( int hand, float strength )
{
	gEngfuncs.Cvar_SetValue( "vr_in_haptic_len", strength );
	gEngfuncs.Cvar_SetValue( "vr_in_haptic", (float)( hand * 100 + 1 ));
}

static void Dual_Sound( const char *path )
{
	char cmd[128];

	Q_snprintf( cmd, sizeof( cmd ), "vr_playseg \"%s\" 0 0\n", path );
	gEngfuncs.Cbuf_AddText( cmd );
}

static void Dual_Set( int side, int clip, int reserve_delta )
{
	char cmd[48];

	Q_snprintf( cmd, sizeof( cmd ), "vr_dual_set %d %d %d\n", side, clip, reserve_delta );
	gEngfuncs.Cbuf_AddText( cmd );

	if( clip >= 0 )
	{
		side_[side].clip = side_[side].expect = clip;
		side_[side].until = gp_cl->time + 0.3;
	}
}

// the magazine leaves the pistol and falls from the hand
static void Dual_Eject( int side, const vec3_t pos, vec3_t axes[3] )
{
	dual_side_t *d = &side_[side];
	int g = Dual_Gun( d->type ), chambered = ( d->clip > 0 && !d->slide_back ) ? 1 : 0;
	vec3_t at, down, vel;
	const char *mag = NULL, *slide = NULL;
	float travel;
	vr_item_t it;

	if( d->mag_out )
		return;

	memset( &it, 0, sizeof( it ));
	it.type = VRI_MAG;
	Q_strncpy( it.weapon, dual_guns[g].base, sizeof( it.weapon ));
	Q_strncpy( it.model, dual_guns[g].model, sizeof( it.model ));

	if( VR_ReloadPistolBones( d->type, &mag, &slide, &travel ) && mag )
		Q_strncpy( it.bones, mag, sizeof( it.bones ));

	it.rounds = Q_max( 0, d->clip - chambered );
	it.kind = -1;
	it.scale = VR_GetViewModelScale();

	// the dual wield's reserve is not the single pistol's: what was left in the magazine goes back into it at once
	VectorMA( pos, -2.0f, axes[2], at );
	VectorScale( axes[2], -1.0f, down );
	VectorScale( down, 30.0f, vel );
	VectorAdd( vel, d->vel, vel );
	Dual_Set( side, chambered, it.rounds );
	it.rounds = 0;

	if( it.bones[0] )
		VR_ItemSpawn( &it, at, vel, (const vec3_t *)axes );

	d->mag_out = true;
	Dual_Sound( dual_guns[g].magout );
	Dual_Buzz( side, 1500.0f );
}

void VR_DualTick( int buttons, int pressed, const vec3_t head, float head_yaw, int *mask, qboolean *noswing )
{
	static const char *clip_cvar[2] = { "vr_in_dl_clip", "vr_in_dr_clip" };
	static const char *type_cvar[2] = { "vr_in_dl_type", "vr_in_dr_type" };
	static const char *res_cvar[2] = { "vr_in_dl_res", "vr_in_dr_res" };
	float c = cos( DEG2RAD( head_yaw )), s = sin( DEG2RAD( head_yaw )), radius = vr_rl_dual_radius.value;
	double dt = gp_cl->time - dual_time;
	vec3_t pos[2], axes[2][3], chest;
	qboolean have[2];
	int side, hip;

	dual_time = gp_cl->time;

	for( side = 0; side < 2; side++ )
		have[side] = VR_GetHandBasis( side, pos[side], axes[side][0], axes[side][1], axes[side][2] );

	chest[0] = head[0] + c * 4.0f;
	chest[1] = head[1] + s * 4.0f;
	chest[2] = head[2] - 13.0f;

	for( side = 0; side < 2; side++ )
	{
		dual_side_t *d = &side_[side];
		int type = Dual_Cvar( type_cvar[side] ), clip = Dual_Cvar( clip_cvar[side] ), g;
		vec3_t rel, v;
		float speed;

		// the state of this pistol
		if( type != d->type || dt > 1.0 || dt < 0.0 )
		{
			memset( d, 0, sizeof( *d ));
			d->type = type;
			d->slide_back = ( clip == 0 );
			d->ready_at = gp_cl->time + 0.5;
		}

		if( gp_cl->time < d->until && gp_cl->time > d->until - 0.5 && clip != d->expect )
			clip = d->expect;

		d->clip = clip;
		d->reserve = Dual_Cvar( res_cvar[side] );
		g = Dual_Gun( d->type );

		if( g < 0 || !have[side] )
			continue;

		// how fast the hand moves (from the head, so walking does not count)
		VectorSubtract( pos[side], head, rel );

		if( dt > 0.001 && dt < 0.2 )
		{
			VectorSubtract( rel, d->prev, v );
			VectorScale( v, (float)( 1.0 / dt ), v );
			VectorScale( d->vel, 0.5f, d->vel );
			VectorMA( d->vel, 0.5f, v, d->vel );
		}
		else VectorClear( d->vel );

		VectorCopy( rel, d->prev );
		speed = VectorLength( d->vel );

		// the last round: the slide stays back
		if( d->clip == 0 && !d->slide_back && !d->mag_out )
			d->slide_back = true;

		if( d->mag_out && d->clip > 1 )
			d->mag_out = d->slide_back = false;

		if( pressed & ( 1 << ( side ? RLBUT_B : RLBUT_X )))
			Dual_Eject( side, pos[side], axes[side] );

		if( gp_cl->time < d->ready_at )
			continue;

		// a new magazine from the hip
		for( hip = -1; hip <= 1 && d->mag_out; hip += 2 )
		{
			vec3_t at, to;

			at[0] = head[0] - s * ( hip * 9.0f );
			at[1] = head[1] + c * ( hip * 9.0f );
			at[2] = head[2] - 26.0f;
			VectorSubtract( pos[side], at, to );

			if( VectorLength( to ) < radius && speed > 10.0f )
			{
				int rounds = Q_min( dual_guns[g].cap, Q_max( 0, d->reserve ));
				int chambered = ( d->clip > 0 && !d->slide_back ) ? 1 : 0;

				if( rounds <= 0 )
				{
					Dual_Sound( "inventory/inventory_no.wav" );
					d->ready_at = gp_cl->time + 0.8;
					break;
				}

				Dual_Set( side, chambered + rounds, -rounds );
				d->mag_out = false;
				d->slide_back = !chambered;
				d->ready_at = gp_cl->time + 0.4;
				Dual_Sound( dual_guns[g].magin );
				Dual_Buzz( side, 2600.0f );
				break;
			}
		}

		// an open slide, struck shut
		if( d->slide_back && !d->mag_out && d->clip > 0 && speed > vr_rl_dual_speed.value && gp_cl->time >= d->ready_at )
		{
			vec3_t to_chest, to_other;
			float other = 9999.0f;

			VectorSubtract( pos[side], chest, to_chest );

			if( have[!side] )
			{
				VectorSubtract( pos[side], pos[!side], to_other );
				other = VectorLength( to_other );
			}

			if( VectorLength( to_chest ) < radius || other < radius * 0.8f )
			{
				d->slide_back = false;
				d->ready_at = gp_cl->time + 0.3;
				Dual_Sound( dual_guns[g].slide );
				Dual_Buzz( 2, 3200.0f );
				gEngfuncs.Cbuf_AddText( "vr_weapon_ready\n" );
			}
		}
	}

	// ---- what the game must not see ----
	for( side = 0; side < 2; side++ )
	{
		if( Dual_Gun( side_[side].type ) < 0 )
			continue;

		*mask |= 1 << ( side ? RLBUT_B : RLBUT_X );	// reload / inventory: it ejects that pistol's magazine

		if( side_[side].slide_back || side_[side].clip == 0 )
			*mask |= 1 << ( side ? RLBUT_RTRIGGER : RLBUT_LTRIGGER );
	}
}

qboolean VR_DualSlideBack( int side, const char *bonename, float *back )
{
	const char *mag = NULL, *slide = NULL;

	if( side < 0 || side > 1 || !side_[side].slide_back || gp_cl->time - dual_time > 0.5 )
		return false;

	if( !VR_ReloadPistolBones( side_[side].type, &mag, &slide, back ) || !slide )
		return false;

	return VR_ReloadNameInList( slide, bonename );
}

qboolean VR_DualMagGone( int side, const char *bonename )
{
	const char *mag = NULL, *slide = NULL;
	float travel;

	if( side < 0 || side > 1 || !side_[side].mag_out || gp_cl->time - dual_time > 0.5 )
		return false;

	if( !VR_ReloadPistolBones( side_[side].type, &mag, &slide, &travel ) || !mag )
		return false;

	return VR_ReloadNameInList( mag, bonename );
}
