/*
gl_vr_items.c - magazines and rounds that are out of a gun: falling, lying on the floor, and picked up again
Cry of Fear VR project

A magazine keeps the rounds that were in it. Anything on the floor stays there for vr_rl_item_life seconds. What is still there then
(or when the level changes) goes back into your supply (vr_rl_item_return 1), so an accident never costs ammo for good.

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
*/
#include "gl_vr.h"
#include "xash3d_mathlib.h"

#define PM_WORLD_ONLY	0x00000008	// trace against the world only (from pm_defs.h)
#define SLIDE_TIME	0.14f		// an ejected magazine takes this long to leave the gun

static CVAR_DEFINE_AUTO( vr_rl_item_life, "60", FCVAR_ARCHIVE, "seconds a dropped magazine or round stays on the floor" );
static CVAR_DEFINE_AUTO( vr_rl_item_return, "1", FCVAR_ARCHIVE, "1 = the rounds of a magazine that disappears from the floor go back into your supply. 0 = they are lost" );
static CVAR_DEFINE_AUTO( vr_rl_pickup_radius, "10", FCVAR_ARCHIVE, "how close your left hand has to be to a dropped magazine or round to pick it up" );

static struct vr_world_item_s
{
	qboolean	live, rest, sliding;
	vr_item_t	it;
	vec3_t		org, vel, spin;
	vec3_t		axes[3];
	vec3_t		slide_from, slide_dir;
	float		slide_len;
	double		slide_start, die, last;
} items[VR_MAX_ITEMS];

static char items_map[64];
static double items_time;

void VR_ItemsInit( void )
{
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_item_life );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_item_return );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_pickup_radius );
}

static void Item_Return( struct vr_world_item_s *w )
{
	char cmd[64];

	if( !vr_rl_item_return.value || w->it.unlimited || w->it.kind < 0 || w->it.rounds <= 0 )
		return;

	Q_snprintf( cmd, sizeof( cmd ), "vr_give %d %d\n", w->it.kind, w->it.rounds );
	gEngfuncs.Cbuf_AddText( cmd );
}

// turn three axes around a world axis (radians)
static void Item_Turn( vec3_t axes[3], const vec3_t k, float a )
{
	float c = cos( a ), s = sin( a );
	int i;

	for( i = 0; i < 3; i++ )
	{
		vec3_t v, kv;
		float d = DotProduct( k, axes[i] );

		VectorCopy( axes[i], v );
		CrossProduct( k, v, kv );
		VectorScale( v, c, axes[i] );
		VectorMA( axes[i], s, kv, axes[i] );
		VectorMA( axes[i], d * ( 1.0f - c ), k, axes[i] );
	}
}

// on the floor: a magazine lies on its side, a round on its length
static void Item_LieFlat( struct vr_world_item_s *w )
{
	vec3_t f;

	VectorCopy( w->axes[0], f );
	f[2] = 0.0f;

	if( VectorNormalizeLength( f ) < 0.1f )
		VectorSet( f, 1.0f, 0.0f, 0.0f );

	VectorCopy( f, w->axes[0] );
	VectorSet( w->axes[1], 0.0f, 0.0f, 1.0f );	// the gun's "left" up: the magazine lies flat
	CrossProduct( w->axes[0], w->axes[1], w->axes[2] );
}

int VR_ItemSpawn( const vr_item_t *it, const vec3_t org, const vec3_t vel, const vec3_t axes[3] )
{
	int i, slot = -1;
	double oldest = 1e30;

	for( i = 0; i < VR_MAX_ITEMS; i++ )
	{
		if( !items[i].live )
		{
			slot = i;
			break;
		}

		if( items[i].die < oldest )
		{
			oldest = items[i].die;
			slot = i;
		}
	}

	if( items[slot].live )
		Item_Return( &items[slot] );

	memset( &items[slot], 0, sizeof( items[0] ));
	items[slot].live = true;
	items[slot].it = *it;
	VectorCopy( org, items[slot].org );
	VectorCopy( vel, items[slot].vel );
	VectorCopy( axes[0], items[slot].axes[0] );
	VectorCopy( axes[1], items[slot].axes[1] );
	VectorCopy( axes[2], items[slot].axes[2] );

	for( i = 0; i < 3; i++ )
		items[slot].spin[i] = gEngfuncs.COM_RandomFloat( -4.0f, 4.0f );

	items[slot].die = gp_cl->time + bound( 5.0f, vr_rl_item_life.value, 600.0f );
	items[slot].last = gp_cl->time;
	return slot;
}

// it leaves the gun first: along dir, from where it sits, then it falls
void VR_ItemStartSlide( int idx, const vec3_t from, const vec3_t dir, float len )
{
	if( idx < 0 || idx >= VR_MAX_ITEMS || !items[idx].live )
		return;

	items[idx].sliding = true;
	items[idx].slide_start = gp_cl->time;
	items[idx].slide_len = len;
	VectorCopy( from, items[idx].slide_from );
	VectorCopy( dir, items[idx].slide_dir );
	VectorCopy( from, items[idx].org );
}

// the gun moves while a magazine slides out of it: the magazine goes along
void VR_ItemSlideFrame( const vec3_t from, const vec3_t dir )
{
	int i;

	for( i = 0; i < VR_MAX_ITEMS; i++ )
	{
		if( items[i].live && items[i].sliding )
		{
			VectorCopy( from, items[i].slide_from );
			VectorCopy( dir, items[i].slide_dir );
		}
	}
}

void VR_ItemsClear( qboolean give_back )
{
	int i;

	for( i = 0; i < VR_MAX_ITEMS; i++ )
	{
		if( items[i].live && give_back )
			Item_Return( &items[i] );

		items[i].live = false;
	}
}

void VR_ItemsUpdate( void )
{
	const char *map = WORLDMODEL ? WORLDMODEL->name : "";
	int i;

	// a loaded save (the clock went back): the save knows its own ammo, nothing is given. A new level: the rounds come along
	if( gp_cl->time < items_time - 0.5 )
		VR_ItemsClear( false );
	else if( items_map[0] && map[0] && Q_stricmp( map, items_map ))
		VR_ItemsClear( true );

	items_time = gp_cl->time;

	if( map[0] )
		Q_strncpy( items_map, map, sizeof( items_map ));

	for( i = 0; i < VR_MAX_ITEMS; i++ )
	{
		struct vr_world_item_s *w = &items[i];
		float dt, speed;
		vec3_t np;
		pmtrace_t tr_;

		if( !w->live )
			continue;

		if( gp_cl->time > w->die )
		{
			Item_Return( w );
			w->live = false;
			continue;
		}

		dt = bound( 0.0f, (float)( gp_cl->time - w->last ), 0.05f );
		w->last = gp_cl->time;

		if( w->sliding )
		{
			float t = (float)( gp_cl->time - w->slide_start ) / SLIDE_TIME;

			if( t < 1.0f )
			{
				VectorMA( w->slide_from, w->slide_len * t * t, w->slide_dir, w->org );
				continue;
			}

			// out: it keeps the speed it had
			w->sliding = false;
			VectorMA( w->slide_from, w->slide_len, w->slide_dir, w->org );
			VectorMA( w->vel, 2.0f * w->slide_len / SLIDE_TIME, w->slide_dir, w->vel );
		}

		if( w->rest )
			continue;

		w->vel[2] -= 386.0f * dt;	// 9.8 m/s, 1 unit = 1 inch
		VectorMA( w->org, dt, w->vel, np );
		speed = VectorLength( w->spin );

		if( speed > 0.01f )
		{
			vec3_t k;

			VectorScale( w->spin, 1.0f / speed, k );
			Item_Turn( w->axes, k, speed * dt );
		}

		tr_ = gEngfuncs.CL_TraceLine( w->org, np, PM_WORLD_ONLY );

		if( tr_.startsolid )
		{
			// dropped inside something: it stays where it is
			w->rest = true;
			Item_LieFlat( w );
		}
		else if( tr_.fraction < 1.0f )
		{
			float d = DotProduct( w->vel, tr_.plane.normal );

			if( -d > 40.0f )
				VR_ReloadLandSound( w->it.type, tr_.endpos );

			VectorMA( w->vel, -1.25f * d, tr_.plane.normal, w->vel );
			VectorScale( w->vel, 0.45f, w->vel );
			VectorScale( w->spin, 0.4f, w->spin );
			VectorMA( tr_.endpos, 0.6f, tr_.plane.normal, w->org );

			if( tr_.plane.normal[2] > 0.6f && DotProduct( w->vel, w->vel ) < 30.0f * 30.0f )
			{
				w->rest = true;
				Item_LieFlat( w );
			}
		}
		else VectorCopy( np, w->org );
	}
}

// the dropped thing nearest to the hand that is within reach, or -1
int VR_ItemNear( const vec3_t p )
{
	float best = bound( 3.0f, vr_rl_pickup_radius.value, 40.0f );
	int i, found = -1;

	for( i = 0; i < VR_MAX_ITEMS; i++ )
	{
		vec3_t d;
		float dist;

		if( !items[i].live || items[i].sliding )
			continue;

		VectorSubtract( items[i].org, p, d );
		d[2] *= 0.7f;	// the floor is a long way down: a little more reach that way
		dist = VectorLength( d );

		if( dist < best )
		{
			best = dist;
			found = i;
		}
	}

	return found;
}

qboolean VR_ItemTake( int idx, vr_item_t *out )
{
	if( idx < 0 || idx >= VR_MAX_ITEMS || !items[idx].live )
		return false;

	*out = items[idx].it;
	items[idx].live = false;
	return true;
}

// what the renderer needs to draw one thing at a place
void VR_ItemDrawSetup( const vr_item_t *it, const vec3_t org, const vec3_t axes[3], vr_itemdraw_t *out )
{
	memset( out, 0, sizeof( *out ));
	Q_strncpy( out->model, it->model, sizeof( out->model ));
	Q_strncpy( out->bones, it->bones, sizeof( out->bones ));
	VectorCopy( org, out->origin );
	VectorCopy( axes[0], out->axes[0] );
	VectorCopy( axes[1], out->axes[1] );
	VectorCopy( axes[2], out->axes[2] );
	out->scale = it->scale;
	out->length = it->length;
	out->mirror = it->mirror;
}

qboolean VR_ItemDraw( int idx, vr_itemdraw_t *out )
{
	if( idx < 0 || idx >= VR_MAX_ITEMS || !items[idx].live )
		return false;

	VR_ItemDrawSetup( &items[idx].it, items[idx].org, (const vec3_t *)items[idx].axes, out );
	return true;
}
