/*
gl_vr_pouch.c - Simon's pouch, drawn out of his clothes model
Copyright (C) 2026 Cry of Fear VR

models/cutscene/simon_clothes.mdl is read as it is on the player's disk and nothing of it is changed. Only the triangles of
bag.bmp that hang wholly on the bone "veska" are drawn: that is the bag without its sling. A rectangular opening is cut into its
top while drawing; its walls drop straight from where the cut crosses the bag's surface to a flat floor, so they follow the
outline without gaps.

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
*/

#include "gl_local.h"
#include "gl_vr.h"
#include "studio.h"

#define POUCH_MAXV	16

typedef struct { vec3_t p; float s, t; } pv_t;

// the bag's middle and its directions (out from the body, width, up), in the space of the bone "veska"
static const vec3_t bag_mid = { 5.7149f, -6.2790f, -5.7406f };
static const vec3_t bag_axis[3] = {
	{ 0.91572f, 0.28697f, -0.28127f },
	{ -0.29362f, 0.00000f, -0.95592f },
	{ -0.27432f, 0.95794f, 0.08426f },
};

static struct
{
	vec3_t	origin, fwd, left, up;
	float	scale, light[3];
} pd;

// split a polygon by the plane p[axis] = val: "out" is what lies beyond the opening's side, "in" what is still inside
static void Pouch_Split( const pv_t *src, int n, int axis, float val, qboolean below, pv_t *out, int *nout, pv_t *in, int *nin )
{
	*nout = *nin = 0;

	for( int i = 0; i < n; i++ )
	{
		const pv_t *a = &src[i], *b = &src[( i + 1 ) % n];
		float sign = below ? 1.0f : -1.0f;
		float da = ( a->p[axis] - val ) * sign, db = ( b->p[axis] - val ) * sign;

		if( da <= 0.0f && *nout < POUCH_MAXV )
			out[( *nout )++] = *a;

		if( da >= 0.0f && *nin < POUCH_MAXV )
			in[( *nin )++] = *a;

		if( da * db < 0.0f && *nout < POUCH_MAXV && *nin < POUCH_MAXV )
		{
			float k = da / ( da - db );
			pv_t c;

			for( int j = 0; j < 3; j++ )
				c.p[j] = a->p[j] + ( b->p[j] - a->p[j] ) * k;

			c.s = a->s + ( b->s - a->s ) * k;
			c.t = a->t + ( b->t - a->t ) * k;
			out[( *nout )++] = c;
			in[( *nin )++] = c;
		}
	}
}

static void Pouch_Vertex( const vec3_t q, float s, float t, float shade )
{
	vec3_t w;

	VectorMA( pd.origin, q[0] * pd.scale, pd.fwd, w );
	VectorMA( w, q[1] * pd.scale, pd.left, w );
	VectorMA( w, q[2] * pd.scale, pd.up, w );
	pglColor3f( pd.light[0] * shade, pd.light[1] * shade, pd.light[2] * shade );
	pglTexCoord2f( s, t );
	pglVertex3f( w[0], w[1], w[2] );
}

static float Pouch_Cvar( const char *name, float fallback )
{
	cvar_t *c = gEngfuncs.pfnGetCvarPointer( name );

	return c ? c->value : fallback;
}

void VR_PouchDraw( const vec3_t origin, const vec3_t angles, float scale )
{
	static qboolean failed;
	model_t *mod;
	studiohdr_t *hdr;
	const mstudiobone_t *bones;
	const mstudiotexture_t *tex;
	const short *skinref;
	vec3_t ang, right, floor_[4];
	float x0, x1, y0, y1, zf, fs = 0.5f, ft = 0.5f;
	int veska = -1, texnum = 0;
	colorVec light;
	vec3_t down;

	if( failed )
		return;

	mod = gEngfuncs.Mod_ForName( "models/cutscene/simon_clothes.mdl", false, true );
	hdr = ( mod && mod->type == mod_studio ) ? (studiohdr_t *)gEngfuncs.Mod_Extradata( mod_studio, mod ) : NULL;

	if( !hdr )
	{
		failed = true;
		return;
	}

	bones = (const mstudiobone_t *)((byte *)hdr + hdr->boneindex);
	tex = (const mstudiotexture_t *)((byte *)hdr + hdr->textureindex);
	skinref = (const short *)((byte *)hdr + hdr->skinindex);

	for( int b = 0; b < hdr->numbones; b++ )
		if( !Q_stricmp( bones[b].name, "veska" ))
			veska = b;

	if( veska < 0 )
		return;

	x0 = Pouch_Cvar( "vr_pouch_gap_x", 0.0f ) - 0.5f * Pouch_Cvar( "vr_pouch_gap_w", 4.0f );
	x1 = x0 + Pouch_Cvar( "vr_pouch_gap_w", 4.0f );
	y0 = Pouch_Cvar( "vr_pouch_gap_y", 0.0f ) - 0.5f * Pouch_Cvar( "vr_pouch_gap_l", 10.0f );
	y1 = y0 + Pouch_Cvar( "vr_pouch_gap_l", 10.0f );
	zf = Pouch_Cvar( "vr_pouch_gap_floor", 0.0f );

	// the light where it is, never quite black
	VectorSet( down, origin[0], origin[1], origin[2] - 2048.0f );
	light = R_LightVec( origin, down, NULL, NULL );
	pd.light[0] = bound( 0.12f, light.r / 192.0f, 1.0f );
	pd.light[1] = bound( 0.12f, light.g / 192.0f, 1.0f );
	pd.light[2] = bound( 0.12f, light.b / 192.0f, 1.0f );

	VectorSet( ang, -angles[PITCH], angles[YAW], angles[ROLL] );
	AngleVectors( ang, pd.fwd, right, pd.up );
	VectorNegate( right, pd.left );
	VectorCopy( origin, pd.origin );
	pd.scale = scale;

	pglPushAttrib( GL_ENABLE_BIT | GL_CURRENT_BIT );
	pglDisable( GL_CULL_FACE );
	pglDisable( GL_BLEND );
	pglEnable( GL_DEPTH_TEST );
	pglEnable( GL_TEXTURE_2D );
	pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );

	for( int part = 0; part < hdr->numbodyparts; part++ )
	{
		const mstudiobodyparts_t *bp = (const mstudiobodyparts_t *)((byte *)hdr + hdr->bodypartindex) + part;
		const mstudiomodel_t *sm = (const mstudiomodel_t *)((byte *)hdr + bp->modelindex);
		const mstudiomesh_t *mesh = (const mstudiomesh_t *)((byte *)hdr + sm->meshindex);
		const byte *vertbone = (const byte *)hdr + sm->vertinfoindex;
		const vec3_t *verts = (const vec3_t *)((byte *)hdr + sm->vertindex);

		for( int m = 0; m < sm->nummesh; m++, mesh++ )
		{
			const mstudiotexture_t *t = &tex[skinref[mesh->skinref]];
			const short *cmd = (const short *)((byte *)hdr + mesh->triindex);
			int n;

			if( !Q_stristr( t->name, "bag" ))
				continue;

			texnum = t->index;
			GL_Bind( XASH_TEXTURE0, texnum );
			pglBegin( GL_TRIANGLES );

			while(( n = *( cmd++ )))
			{
				qboolean fan = n < 0;
				const short *first;

				n = abs( n );
				first = cmd;

				for( int k = 2; k < n; k++ )
				{
					const short *c[3] = { fan ? first : cmd + 4 * ( k - 2 ), cmd + 4 * ( k - 1 ), cmd + 4 * k };
					pv_t rem[POUCH_MAXV], next[POUCH_MAXV], out[POUCH_MAXV];
					int nrem = 3, nnext, nout;

					if( vertbone[c[0][0]] != veska || vertbone[c[1][0]] != veska || vertbone[c[2][0]] != veska )
						continue;	// the sling

					for( int v = 0; v < 3; v++ )
					{
						vec3_t d;

						VectorSubtract( verts[c[v][0]], bag_mid, d );

						for( int a = 0; a < 3; a++ )
							rem[v].p[a] = DotProduct( d, bag_axis[a] );

						rem[v].s = (float)c[v][2] / t->width;
						rem[v].t = (float)c[v][3] / t->height;
					}

					// keep what is outside the opening, side by side; what remains is the part to take out
					for( int side = 0; side < 5 && nrem >= 3; side++ )
					{
						static const int axis[5] = { 0, 0, 1, 1, 2 };
						static const qboolean below[5] = { true, false, true, false, true };
						float val = side == 0 ? x0 : side == 1 ? x1 : side == 2 ? y0 : side == 3 ? y1 : zf;

						Pouch_Split( rem, nrem, axis[side], val, below[side], out, &nout, next, &nnext );

						for( int v = 1; v + 1 < nout; v++ )
						{
							Pouch_Vertex( out[0].p, out[0].s, out[0].t, 1.0f );
							Pouch_Vertex( out[v].p, out[v].s, out[v].t, 1.0f );
							Pouch_Vertex( out[v + 1].p, out[v + 1].s, out[v + 1].t, 1.0f );
						}

						memcpy( rem, next, sizeof( pv_t ) * nnext );
						nrem = nnext;
					}

					if( nrem < 3 )
						continue;

					fs = rem[0].s;
					ft = rem[0].t;

					// where the taken part meets a side of the opening, a wall drops to the floor
					for( int v = 0; v < nrem; v++ )
					{
						const pv_t *a = &rem[v], *b = &rem[( v + 1 ) % nrem];
						qboolean edge = ( fabs( a->p[0] - x0 ) < 0.001f && fabs( b->p[0] - x0 ) < 0.001f )
							|| ( fabs( a->p[0] - x1 ) < 0.001f && fabs( b->p[0] - x1 ) < 0.001f )
							|| ( fabs( a->p[1] - y0 ) < 0.001f && fabs( b->p[1] - y0 ) < 0.001f )
							|| ( fabs( a->p[1] - y1 ) < 0.001f && fabs( b->p[1] - y1 ) < 0.001f );
						vec3_t al, bl;

						if( !edge )
							continue;

						VectorSet( al, a->p[0], a->p[1], zf );
						VectorSet( bl, b->p[0], b->p[1], zf );
						Pouch_Vertex( a->p, a->s, a->t, 0.75f );
						Pouch_Vertex( b->p, b->s, b->t, 0.75f );
						Pouch_Vertex( bl, b->s, b->t + 0.08f, 0.4f );
						Pouch_Vertex( a->p, a->s, a->t, 0.75f );
						Pouch_Vertex( bl, b->s, b->t + 0.08f, 0.4f );
						Pouch_Vertex( al, a->s, a->t + 0.08f, 0.4f );
					}
				}

				cmd += 4 * n;
			}

			pglEnd();
		}
	}

	if( texnum )
	{
		VectorSet( floor_[0], x0, y0, zf );
		VectorSet( floor_[1], x1, y0, zf );
		VectorSet( floor_[2], x1, y1, zf );
		VectorSet( floor_[3], x0, y1, zf );
		pglBegin( GL_QUADS );

		for( int i = 0; i < 4; i++ )
			Pouch_Vertex( floor_[i], fs + ( i == 1 || i == 2 ? 0.1f : 0.0f ), ft + ( i >= 2 ? 0.2f : 0.0f ), 0.35f );

		pglEnd();
	}

	pglPopAttrib();
}
