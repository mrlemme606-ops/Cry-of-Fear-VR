/*
gl_vr_ui.c - 2D HUD / menu / subtitles on a floating panel in VR
Cry of Fear VR project, milestone 2b.
Copyright (C) 2026 contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

How it works: after the two eye images are captured, the window is cleared to transparent
(see VR_FinishFrame). The engine then draws everything 2D into the window as usual. Just before
the frame is presented, that image is copied into a texture and shown by SteamVR as an overlay.
The panel stays where it is until you look far away from it, then eases over to face you again,
so text is steady and reads comfortably without being glued to your face.
*/
#include "gl_vr.h"
#include "xash3d_mathlib.h"

#ifndef GL_COLOR_CLEAR_VALUE
#define GL_COLOR_CLEAR_VALUE	0x0C22
#endif

#ifndef GL_VIEWPORT
#define GL_VIEWPORT		0x0BA2
#endif

#ifndef GL_COLOR_WRITEMASK
#define GL_COLOR_WRITEMASK	0x0C23
#endif

#ifndef GL_SCISSOR_BOX
#define GL_SCISSOR_BOX		0x0C10
#endif

#define OPENVR_API_NODLL
#include <stdint.h>
#include <stdbool.h>
#include "openvr_capi.h"

static CVAR_DEFINE_AUTO( vr_ui_distance, "1.5", 0, "distance of the UI panel in meters" );
static CVAR_DEFINE_AUTO( vr_ui_size, "1.3", 0, "height of the UI panel in meters. The width follows the window's aspect ratio, so the menus are the same physical size at every resolution" );
static CVAR_DEFINE_AUTO( vr_ui_width, "0", 0, "force the UI panel width in meters (0 = automatic from vr_ui_size)" );
static CVAR_DEFINE_AUTO( vr_ui_maxwidth, "2.6", 0, "widest the UI panel may get, in meters (very wide windows are scaled down to this)" );
static CVAR_DEFINE_AUTO( vr_hud_hand, "1", FCVAR_ARCHIVE, "1 = two strips of the HUD (health/stamina and ammo, see vr_hud_band, vr_hud_x1, vr_hud_x2) are shown on the back of your right hand instead of the floating panel. Everything else stays on the panel" );
static CVAR_DEFINE_AUTO( vr_hud_width, "0.22", FCVAR_ARCHIVE, "width in meters of the HUD on your hand" );
static CVAR_DEFINE_AUTO( vr_hud_band, "0 0.14", FCVAR_ARCHIVE, "height of the strips taken from the HUD, as: bottom top (0 to 1 of the screen height, from the bottom). Needs quotes" );
static CVAR_DEFINE_AUTO( vr_hud_x1, "0 0.18", FCVAR_ARCHIVE, "first strip (health, stamina), as: left right (0 to 1 of the screen width). Needs quotes" );
static CVAR_DEFINE_AUTO( vr_hud_x2, "0.86 1", FCVAR_ARCHIVE, "second strip (ammo), as: left right. Set to \"0 0\" for no second strip" );
static CVAR_DEFINE_AUTO( vr_hud_pos, "-0.05 0 0.15", FCVAR_ARCHIVE, "where the HUD sits on the controller, as: x y z in meters (y = up, z = toward your wrist). Needs quotes" );
static CVAR_DEFINE_AUTO( vr_hud_side, "0", FCVAR_ARCHIVE, "which hand wears the HUD: 0 = left (like a watch), 1 = right" );
static CVAR_DEFINE_AUTO( vr_hud_rot, "270 90", FCVAR_ARCHIVE, "extra turn of the hand HUD, as: yaw roll in degrees (vr_hud_tilt is the third direction). Needs quotes" );
static CVAR_DEFINE_AUTO( vr_hud_tilt, "-35", FCVAR_ARCHIVE, "tilt of the hand HUD around the controller's side axis, in degrees" );
static CVAR_DEFINE_AUTO( vr_hud_alpha, "1.0", FCVAR_ARCHIVE, "opacity of the hand HUD when you look at it" );
static CVAR_DEFINE_AUTO( vr_ui_pointer, "0.035", 0, "size in meters of the dot that shows where your hand points on the UI, drawn on top of everything (0 = off)" );
static CVAR_DEFINE_AUTO( vr_ui_height, "-0.12", 0, "vertical offset of the UI panel from eye level, meters (negative = lower)" );
static CVAR_DEFINE_AUTO( vr_ui_follow, "1", 0, "1 = panel eases over to face you when you look far away from it, 0 = fixed" );
static CVAR_DEFINE_AUTO( vr_ui_zoom, "1.8", FCVAR_ARCHIVE, "the most the menus that open in the game (inventory, notes, save and load, the computer, the padlock) are scaled up inside the panel. The panel itself keeps its size: only the part of the window that has something in it is shown on it, as large as this allows, so the empty black margin is cut away. Each menu is looked at on its own, so a menu that fills the window is not scaled. 1 = off" );
static CVAR_DEFINE_AUTO( vr_ui_opaque, "1", FCVAR_ARCHIVE, "1 = the menus that open in the game (inventory, notes, computer, save and load) are solid: the world no longer shows through them. The main menu and the pause menu keep their own transparency" );
static CVAR_DEFINE_AUTO( vr_kbd_float, "1", FCVAR_ARCHIVE, "1 = the keyboard for the computer floats in front of your chest, tilted up toward you, instead of sitting on the panel under the screen. 0 = the SteamVR keyboard as before" );
static CVAR_DEFINE_AUTO( vr_kbd_dist, "0.32", FCVAR_ARCHIVE, "how far in front of you the floating keyboard is, in meters" );
static CVAR_DEFINE_AUTO( vr_kbd_drop, "0.50", FCVAR_ARCHIVE, "how far below your head the floating keyboard is, in meters (about chest height)" );
static CVAR_DEFINE_AUTO( vr_kbd_tilt, "40", FCVAR_ARCHIVE, "how far the floating keyboard is tilted up toward you, in degrees (0 = standing upright, 90 = lying flat)" );
static CVAR_DEFINE_AUTO( vr_ui_zoom_max, "4", FCVAR_ARCHIVE, "the most a menu may be scaled up when what it shows is small (the computer, the padlock). vr_ui_zoom 1 still switches the scaling off" );
static CVAR_DEFINE_AUTO( vr_kb_width, "0.50", FCVAR_ARCHIVE, "width in meters of the floating keyboard of the computer" );
static CVAR_DEFINE_AUTO( vr_kb_dist, "0.38", FCVAR_ARCHIVE, "how far in front of you the floating keyboard of the computer is, in meters" );
static CVAR_DEFINE_AUTO( vr_kb_drop, "0.42", FCVAR_ARCHIVE, "how far below your head the floating keyboard of the computer is, in meters" );
static CVAR_DEFINE_AUTO( vr_kb_tilt, "45", FCVAR_ARCHIVE, "how far the floating keyboard of the computer is tilted up toward you, in degrees" );
static CVAR_DEFINE_AUTO( vr_ui_alpha, "1.0", 0, "overall opacity of the UI panel" );

static struct
{
	struct VR_IVROverlay_FnTable *overlay;
	VROverlayHandle_t	handle;
	qboolean		failed;
	qboolean		have_yaw;
	float			panel_yaw;	// radians, around the vertical axis
	qboolean		following;
	GLuint			tex;
	int			tex_w, tex_h;

	// panel placement in tracking space (meters), for the laser pointer
	qboolean		valid;
	float			center[3], right[3], normal[3];
	float			w, h;

	// the part of the window the panel shows (texture coordinates, v from the bottom): scaled up menus show a part of the window
	float			u0, u1, v0, v1;	// (v counted from the top)

	// where the picture is in the window (fractions, y from the top), looked for every few frames
	qboolean		found;
	float			box[4];
	int			scan_wait;
	int			active_frames;	// frames the current menu has been open
	qboolean		first;		// the next found box is taken at once (the menu just opened)
	double			last_time;
} ui = { 0 };

// the dot that shows where the hand points, a second overlay above the panel
typedef struct
{
	VROverlayHandle_t	handle;
	qboolean		created, failed, shown;
	qboolean		want, onkb;
	float			u, v;
	GLuint			tex;
} vr_dot_t;

// the keyboard of the computer, floating in front of the player (11 x 4 keys, the engine draws it into the bottom left of the window)
#define KB_COLS 11
#define KB_ROWS 4
static const int kb_rowlen[KB_ROWS] = { 11, 10, 9, 8 };
static struct
{
	VROverlayHandle_t	handle;
	qboolean		created, failed, shown, want, valid;
	GLuint			tex;
	int			tw, th;
	HmdMatrix34_t		mat;
	float			w, h;
} kb;

static vr_dot_t dots[2];	// 0 = right hand, 1 = left hand: both are the same blue dot

// the HUD (health, ammo...) shown on the back of the right hand
static struct
{
	VROverlayHandle_t	handle;
	qboolean		created, failed, shown, have;
	GLuint			tex;
	int			tex_w, tex_h;
} hud;

static void VR_UIUpdateHUD( void );

static void VR_UIUpdatePointer( const HmdMatrix34_t *panel );
static void VR_UIUpdateOnePointer( const HmdMatrix34_t *panel, int idx );

void VR_UIInitCvars( void )
{
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_distance );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_size );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_width );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_maxwidth );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_pointer );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_hand );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_side );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_rot );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_width );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_band );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_x1 );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_x2 );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_pos );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_tilt );
	gEngfuncs.Cvar_RegisterVariable( &vr_hud_alpha );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_height );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_follow );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_alpha );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_zoom );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_opaque );
	gEngfuncs.Cvar_RegisterVariable( &vr_kbd_float );
	gEngfuncs.Cvar_RegisterVariable( &vr_kbd_dist );
	gEngfuncs.Cvar_RegisterVariable( &vr_kbd_drop );
	gEngfuncs.Cvar_RegisterVariable( &vr_kbd_tilt );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_zoom_max );
	gEngfuncs.Cvar_RegisterVariable( &vr_kb_width );
	gEngfuncs.Cvar_RegisterVariable( &vr_kb_dist );
	gEngfuncs.Cvar_RegisterVariable( &vr_kb_drop );
	gEngfuncs.Cvar_RegisterVariable( &vr_kb_tilt );
}

// the panel shows only a part of the window (see vr_ui_zoom): a point on the panel (u to the right, v from the bottom, 0 to 1) is this
// point of the window (the same way)
void VR_UIMapToWindow( float *u, float *v )
{
	if( ui.u1 <= ui.u0 || ui.v1 <= ui.v0 )
		return;

	*u = ui.u0 + *u * ( ui.u1 - ui.u0 );
	*v = 1.0f - ( ui.v0 + ( 1.0f - *v ) * ( ui.v1 - ui.v0 ));	// (the part is counted from the top)
}

static void VR_ParseFloats( const char *str, float *out, int count );

#define SCAN_LEVEL	4	// the window is looked at in blocks of 16 x 16 pixels
#define SCAN_MAX	128

static GLuint scan_tex;
static int scan_tw, scan_th;

// The window, shrunk to blocks of 16 x 16 pixels (the average colour of each block). The graphics card makes the smaller picture
// itself (a mip map of a copy of the window), so only a few kilobytes come back instead of the whole window every time. Rows count
// from the bottom. Returns the number of blocks across and down
static qboolean VR_UIGrabBlocks( int w, int h, byte *out, int *bw, int *bh )
{
	int cw = w >> SCAN_LEVEL, ch = h >> SCAN_LEVEL;

	if( cw < 8 || ch < 8 || cw > SCAN_MAX || ch > SCAN_MAX )
		return false;

	if( !scan_tex || scan_tw != w || scan_th != h )
	{
		if( scan_tex )
			pglDeleteTextures( 1, &scan_tex );

		pglGenTextures( 1, &scan_tex );
		pglBindTexture( GL_TEXTURE_2D, scan_tex );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		pglTexParameteri( GL_TEXTURE_2D, GL_GENERATE_MIPMAP_SGIS, GL_TRUE );
		pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
		scan_tw = w;
		scan_th = h;
	}

	pglBindTexture( GL_TEXTURE_2D, scan_tex );
	pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h );
	pglPixelStorei( GL_PACK_ALIGNMENT, 1 );
	memset( out, 0, (size_t)cw * ch * 4 );
	pglGetTexImage( GL_TEXTURE_2D, SCAN_LEVEL, GL_RGBA, GL_UNSIGNED_BYTE, out );
	glState.currentTextures[glState.activeTMU] = -1;
	glState.currentTexturesIndex[glState.activeTMU] = -1;

	*bw = cw;
	*bh = ch;
	return true;
}

// Look at the window (what the menu has drawn) and write down the box of the menu in it. What does not count:
//  - a flat colour over everything (a fade of the screen): the colour of the top edge of the window is the background,
//  - the strips at the bottom where the health and ammo of the HUD live (they come and go while a menu is open),
//  - small things away from the menu itself: a line of subtitles under a note, a stray bit of the HUD. The menu is the biggest
//    group of blocks that touch each other; other groups count only if they are big enough to be part of the menu.
// (The game's mouse cursor is NOT left out: where the hands point must never change what is found, or the picture would move
// under the hand that points at it)
static void VR_UIScanContent( int w, int h )
{
	static byte grid[SCAN_MAX * SCAN_MAX * 4];
	static byte on[SCAN_MAX * SCAN_MAX], lab[SCAN_MAX * SCAN_MAX];
	static short stack[SCAN_MAX * SCAN_MAX];
	int cw, ch, x, y, i, n, bg[3] = { 0, 0, 0 };
	int hy1, hx0[2], hx1[2];
	float band[2] = { 0.0f, 0.14f }, xs[2][2] = { { 0.0f, 0.18f }, { 0.86f, 1.0f } };
	int comp_n = 0, best = -1;
	struct { int mass, x0, x1, y0, y1; } comp[64];

	if( w <= 0 || h <= 0 || !VR_UIGrabBlocks( w, h, grid, &cw, &ch ))
	{
		ui.found = false;
		return;
	}

	// the background: the top edge of the window, when it is one flat colour
	{
		const byte *p0 = grid + ((size_t)( ch - 1 ) * cw + 1 ) * 4, *p1 = grid + ((size_t)( ch - 1 ) * cw + cw / 2 ) * 4, *p2 = grid + ((size_t)( ch - 1 ) * cw + cw - 2 ) * 4;
		qboolean flat = true;

		for( i = 0; i < 3; i++ )
		{
			if( abs( (int)p0[i] - (int)p1[i] ) > 4 || abs( (int)p0[i] - (int)p2[i] ) > 4 )
				flat = false;
		}

		if( flat )
		{
			for( i = 0; i < 3; i++ )
				bg[i] = ( p0[i] + p1[i] + p2[i] ) / 3;
		}
	}

	VR_ParseFloats( vr_hud_band.string, band, 2 );
	VR_ParseFloats( vr_hud_x1.string, xs[0], 2 );
	VR_ParseFloats( vr_hud_x2.string, xs[1], 2 );
	hy1 = (int)ceil( bound( 0.0f, band[1], 1.0f ) * ch );

	for( i = 0; i < 2; i++ )
	{
		hx0[i] = (int)( bound( 0.0f, xs[i][0], 1.0f ) * cw );
		hx1[i] = (int)ceil( bound( 0.0f, xs[i][1], 1.0f ) * cw );
	}

	// the blocks that have something in them (an average over 16 x 16 pixels, so a low bar)
	for( y = 0; y < ch; y++ )
	{
		for( x = 0; x < cw; x++ )
		{
			const byte *p = grid + ((size_t)y * cw + x ) * 4;
			int d = Q_max( abs( (int)p[0] - bg[0] ), Q_max( abs( (int)p[1] - bg[1] ), abs( (int)p[2] - bg[2] )));

			on[y * cw + x] = ( d > 10 ) ? 1 : 0;

			if( y < hy1 && (( x >= hx0[0] && x < hx1[0] ) || ( x >= hx0[1] && x < hx1[1] )))
				on[y * cw + x] = 0;
		}
	}

	// groups of blocks that are within three blocks of each other
	memset( lab, 0, (size_t)cw * ch );

	for( y = 0; y < ch; y++ )
	{
		for( x = 0; x < cw; x++ )
		{
			int sp = 0, mass = 0, cx0 = x, cx1 = x, cy0 = y, cy1 = y;

			if( !on[y * cw + x] || lab[y * cw + x] )
				continue;

			if( comp_n >= 64 )
				continue;

			lab[y * cw + x] = 1;
			stack[sp++] = y * cw + x;

			while( sp > 0 )
			{
				int cur = stack[--sp], cx = cur % cw, cy = cur / cw, dx, dy;

				mass++;
				cx0 = Q_min( cx0, cx ); cx1 = Q_max( cx1, cx );
				cy0 = Q_min( cy0, cy ); cy1 = Q_max( cy1, cy );

				for( dy = -3; dy <= 3; dy++ )
				{
					for( dx = -3; dx <= 3; dx++ )
					{
						int nx = cx + dx, ny = cy + dy;

						if( nx < 0 || ny < 0 || nx >= cw || ny >= ch || !on[ny * cw + nx] || lab[ny * cw + nx] )
							continue;

						lab[ny * cw + nx] = 1;
						stack[sp++] = ny * cw + nx;
					}
				}
			}

			comp[comp_n].mass = mass;
			comp[comp_n].x0 = cx0; comp[comp_n].x1 = cx1;
			comp[comp_n].y0 = cy0; comp[comp_n].y1 = cy1;

			if( best < 0 || mass > comp[best].mass )
				best = comp_n;

			comp_n++;
		}
	}

	if( best < 0 )
	{
		ui.found = false;
		return;
	}

	{
		int x0 = comp[best].x0, x1 = comp[best].x1, y0 = comp[best].y0, y1 = comp[best].y1;

		for( n = 0; n < comp_n; n++ )
		{
			// Only what is near the menu itself belongs to it (within six blocks of it, about 100 pixels: the next button, a caption).
			// Anything farther away is not a part of it however big: bits of the HUD that fade in and out, subtitles, the game's cursor.
			// They must never change the size of the menu
			int gapx = Q_max( 0, Q_max( comp[n].x0 - x1, x0 - comp[n].x1 ));
			int gapy = Q_max( 0, Q_max( comp[n].y0 - y1, y0 - comp[n].y1 ));

			if( n == best )
				continue;

			if( gapx > 6 || gapy > 6 || comp[n].mass < 4 )
				continue;

			x0 = Q_min( x0, comp[n].x0 ); x1 = Q_max( x1, comp[n].x1 );
			y0 = Q_min( y0, comp[n].y0 ); y1 = Q_max( y1, comp[n].y1 );
		}

		ui.box[0] = (float)x0 / cw;
		ui.box[1] = (float)( x1 + 1 ) / cw;
		ui.box[2] = 1.0f - (float)( y1 + 1 ) / ch;	// from the top
		ui.box[3] = 1.0f - (float)y0 / ch;
		ui.found = true;
	}
}

// Alpha of everything that is not completely transparent becomes 1 (see the call)
static void VR_UIMakeSolid( int w, int h )
{
	GLboolean cm[4], sc = pglIsEnabled( GL_SCISSOR_TEST ), bl = pglIsEnabled( GL_BLEND ), dt = pglIsEnabled( GL_DEPTH_TEST );
	GLboolean cf = pglIsEnabled( GL_CULL_FACE ), t2 = pglIsEnabled( GL_TEXTURE_2D ), at = pglIsEnabled( GL_ALPHA_TEST ), st = pglIsEnabled( GL_STENCIL_TEST );
	GLint vp[4];
	int i;

	pglGetBooleanv( GL_COLOR_WRITEMASK, cm );
	pglGetIntegerv( GL_VIEWPORT, vp );

	if( sc ) pglDisable( GL_SCISSOR_TEST );
	if( dt ) pglDisable( GL_DEPTH_TEST );
	if( cf ) pglDisable( GL_CULL_FACE );
	if( t2 ) pglDisable( GL_TEXTURE_2D );
	if( at ) pglDisable( GL_ALPHA_TEST );
	if( st ) pglDisable( GL_STENCIL_TEST );

	pglViewport( 0, 0, w, h );
	pglMatrixMode( GL_PROJECTION );
	pglPushMatrix();
	pglLoadIdentity();
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadIdentity();

	pglEnable( GL_BLEND );
	pglBlendFunc( GL_DST_ALPHA, GL_ONE );	// alpha = 1 * alpha(window) + alpha(window): twice what it was
	pglColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE );
	pglColor4f( 0.0f, 0.0f, 0.0f, 1.0f );

	for( i = 0; i < 9; i++ )	// 2 ^ 9 = 512 times: anything above 1/255 ends up at 1
	{
		pglBegin( GL_QUADS );
		pglVertex2f( -1.0f, -1.0f );
		pglVertex2f( 1.0f, -1.0f );
		pglVertex2f( 1.0f, 1.0f );
		pglVertex2f( -1.0f, 1.0f );
		pglEnd();
	}

	pglColorMask( cm[0], cm[1], cm[2], cm[3] );
	pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );

	if( !bl ) pglDisable( GL_BLEND );
	pglMatrixMode( GL_PROJECTION );
	pglPopMatrix();
	pglMatrixMode( GL_MODELVIEW );
	pglPopMatrix();
	pglViewport( vp[0], vp[1], vp[2], vp[3] );

	if( st ) pglEnable( GL_STENCIL_TEST );
	if( at ) pglEnable( GL_ALPHA_TEST );
	if( t2 ) pglEnable( GL_TEXTURE_2D );
	if( cf ) pglEnable( GL_CULL_FACE );
	if( dt ) pglEnable( GL_DEPTH_TEST );
	if( sc ) pglEnable( GL_SCISSOR_TEST );
}

static float VR_WrapPi( float a )
{
	while( a > M_PI_F ) a -= 2.0f * M_PI_F;
	while( a < -M_PI_F ) a += 2.0f * M_PI_F;
	return a;
}

static qboolean VR_UICreate( void )
{
	EVROverlayError err;
	char name[128];

	Q_snprintf( name, sizeof( name ), "FnTable:%s", IVROverlay_Version );
	ui.overlay = (struct VR_IVROverlay_FnTable *)VR_GetInterface( name );

	if( !ui.overlay )
	{
		gEngfuncs.Con_Printf( S_ERROR "VR: can't get the overlay interface, HUD will only show on the desktop\n" );
		return false;
	}

	err = ui.overlay->CreateOverlay( (char *)"xash3d.cof.ui", (char *)"Cry of Fear UI", &ui.handle );

	if( err != EVROverlayError_VROverlayError_None )
	{
		gEngfuncs.Con_Printf( S_ERROR "VR: CreateOverlay failed (code %d)\n", (int)err );
		return false;
	}

	ui.overlay->SetOverlayWidthInMeters( ui.handle, 1.8f );
	ui.overlay->ShowOverlay( ui.handle );
	return true;
}

static void VR_UIEnsureTexture( int w, int h )
{
	if( ui.tex && ui.tex_w == w && ui.tex_h == h )
		return;

	if( ui.tex )
		pglDeleteTextures( 1, &ui.tex );

	pglGenTextures( 1, &ui.tex );
	pglBindTexture( GL_TEXTURE_2D, ui.tex );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
	ui.tex_w = w;
	ui.tex_h = h;
}

// "0.5 1 2" -> 0.5, 1, 2 (what is missing keeps its default)
static void VR_ParseFloats( const char *str, float *out, int count )
{
	int i;

	for( i = 0; i < count; i++ )
	{
		while( *str == ' ' || *str == '	' ) str++;

		if( !*str )
			break;

		out[i] = Q_atof( str );

		while( *str && *str != ' ' && *str != '	' ) str++;
	}
}

// the two strips of the screen that go to the hand, in pixels: x, y, width, height (width 0 = not used)
static void VR_HUDRects( int w, int h, int rect[2][4] )
{
	float band[2] = { 0.0f, 0.14f }, xs[2][2] = { { 0.0f, 0.30f }, { 0.78f, 1.0f } };
	int i;

	VR_ParseFloats( vr_hud_band.string, band, 2 );
	VR_ParseFloats( vr_hud_x1.string, xs[0], 2 );
	VR_ParseFloats( vr_hud_x2.string, xs[1], 2 );

	band[0] = bound( 0.0f, band[0], 0.95f );
	band[1] = bound( band[0] + 0.02f, band[1], 1.0f );

	for( i = 0; i < 2; i++ )
	{
		float l = bound( 0.0f, xs[i][0], 1.0f ), r = bound( l, xs[i][1], 1.0f );

		rect[i][0] = (int)( l * w );
		rect[i][1] = (int)( band[0] * h );
		rect[i][2] = (int)(( r - l ) * w );
		rect[i][3] = (int)(( band[1] - band[0] ) * h );

		if( rect[i][2] < 4 )
			rect[i][2] = 0;
	}
}

/*
=================
Called by the renderer right after the in-game HUD is drawn and before the menus.
Cry of Fear draws its inventory, menus and subtitles through the same path as the HUD, so only
the strips that hold health, stamina and ammo are taken out of the window (copied side by side
into one small texture, then wiped from the window). Everything else stays on the panel.
=================
*/
void VR_HUDCapture( void )
{
	int w = gpGlobals->width, h = gpGlobals->height, rect[2][4], i, xoff = 0, tw, th;
	GLint scissor_box[4];
	GLfloat clear[4];
	GLboolean scissor;
	qboolean hidden;

	hud.have = false;

	VR_KeyWindowAlpha();

	if( !vr_hud_hand.value || ui.failed || hud.failed || !VR_IsActive( ) || !VR_FrameDone( ))
		return;

	// inventory, computer, letters, cutscenes: the HUD stays in the picture (nothing is cut out of it, nothing goes on the hand)
	{
		static cvar_t *off;

		if( !off ) off = gEngfuncs.pfnGetCvarPointer( "vr_in_hud_off" );
		if( off && off->value > 0.5f )
			return;
	}

	// the left hand is busy holding the weapon: the HUD would just fly around with it. The strips are still cut out of
	// the picture (so they do not show up on the panel in front of you instead), they just are not put anywhere
	hidden = VR_TwoHandActive();

	VR_HUDRects( w, h, rect );
	th = rect[0][3];
	tw = rect[0][2] + rect[1][2];

	if( tw < 8 || th < 4 )
		return;

	if( !hidden )
	{
		if( !hud.tex || hud.tex_w != tw || hud.tex_h != th )
		{
			if( hud.tex )
				pglDeleteTextures( 1, &hud.tex );

			pglGenTextures( 1, &hud.tex );
			pglBindTexture( GL_TEXTURE_2D, hud.tex );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
			pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
			hud.tex_w = tw;
			hud.tex_h = th;
		}

		pglBindTexture( GL_TEXTURE_2D, hud.tex );

		for( i = 0; i < 2; i++ )
		{
			if( !rect[i][2] )
				continue;

			pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, xoff, 0, rect[i][0], rect[i][1], rect[i][2], rect[i][3] );
			xoff += rect[i][2];
		}

		glState.currentTextures[glState.activeTMU] = -1;
		glState.currentTexturesIndex[glState.activeTMU] = -1;
	}

	// wipe just those strips from the window
	scissor = pglIsEnabled( GL_SCISSOR_TEST );
	pglGetIntegerv( GL_SCISSOR_BOX, scissor_box );
	pglGetFloatv( GL_COLOR_CLEAR_VALUE, clear );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	pglClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	pglEnable( GL_SCISSOR_TEST );

	for( i = 0; i < 2; i++ )
	{
		if( !rect[i][2] )
			continue;

		pglScissor( rect[i][0], rect[i][1], rect[i][2], rect[i][3] );
		pglClear( GL_COLOR_BUFFER_BIT );
	}

	pglScissor( scissor_box[0], scissor_box[1], scissor_box[2], scissor_box[3] );

	if( !scissor )
		pglDisable( GL_SCISSOR_TEST );

	pglClearColor( clear[0], clear[1], clear[2], clear[3] );
	hud.have = !hidden;
}

static void VR_UIHideHUD( void )
{
	if( hud.shown )
	{
		ui.overlay->HideOverlay( hud.handle );
		hud.shown = false;
	}
}

static void VR_UIUpdateHUD( void )
{
	float pos[3] = { 0.0f, 0.045f, 0.06f };
	float cm[3][4], hm[3][4], n[3], p[3], to[3], len, facing, alpha, cs, sn;
	HmdMatrix34_t rel;
	Texture_t tex;
	uint32_t dev = 0;
	int i;

	if( hud.failed || !ui.overlay )
		return;

	if( !vr_hud_hand.value || !hud.have || !VR_GetHandPose( vr_hud_side.value ? 1 : 0, cm, &dev ))
	{
		VR_UIHideHUD();
		return;
	}

	if( !hud.created )
	{
		if( ui.overlay->CreateOverlay( (char *)"xash3d.cof.hud", (char *)"Cry of Fear HUD", &hud.handle ) != EVROverlayError_VROverlayError_None )
		{
			hud.failed = true;
			return;
		}

		hud.created = true;
	}

	VR_ParseFloats( vr_hud_pos.string, pos, 3 );

	// the HUD lies on the back of the hand, facing up and toward you. Controller axes: x right, y up, z toward the wrist
	cs = cos( DEG2RAD( vr_hud_tilt.value ));
	sn = sin( DEG2RAD( vr_hud_tilt.value ));

	rel.m[0][0] = 1.0f;	rel.m[0][1] = 0.0f;	rel.m[0][2] = 0.0f;	rel.m[0][3] = pos[0];
	rel.m[1][0] = 0.0f;	rel.m[1][1] = sn;	rel.m[1][2] = cs;	rel.m[1][3] = pos[1];
	rel.m[2][0] = 0.0f;	rel.m[2][1] = -cs;	rel.m[2][2] = sn;	rel.m[2][3] = pos[2];

	// the extra turns: yaw around the panel's up axis, roll around its normal (done in the panel's own space)
	{
		float rot[2] = { 0.0f, 0.0f }, cy, sy, cr, sr, b[3][3], e[3][3];
		int r, c, k;

		VR_ParseFloats( vr_hud_rot.string, rot, 2 );
		cy = cos( DEG2RAD( rot[0] )); sy = sin( DEG2RAD( rot[0] ));
		cr = cos( DEG2RAD( rot[1] )); sr = sin( DEG2RAD( rot[1] ));

		// e = Ry( yaw ) * Rz( roll ), in the panel's own axes (x right, y up, z out of the panel)
		e[0][0] = cy * cr;	e[0][1] = -cy * sr;	e[0][2] = sy;
		e[1][0] = sr;		e[1][1] = cr;		e[1][2] = 0.0f;
		e[2][0] = -sy * cr;	e[2][1] = sy * sr;	e[2][2] = cy;

		for( r = 0; r < 3; r++ )
			for( c = 0; c < 3; c++ )
				b[r][c] = rel.m[r][c];

		for( r = 0; r < 3; r++ )
			for( c = 0; c < 3; c++ )
			{
				float v = 0.0f;

				for( k = 0; k < 3; k++ )
					v += b[r][k] * e[k][c];

				rel.m[r][c] = v;
			}
	}

	// is the hand turned toward your eyes? fade in when it is
	VR_GetHeadMatrix( hm );

	for( i = 0; i < 3; i++ )
	{
		n[i] = cm[i][0] * rel.m[0][2] + cm[i][1] * rel.m[1][2] + cm[i][2] * rel.m[2][2];
		p[i] = cm[i][3] + cm[i][0] * pos[0] + cm[i][1] * pos[1] + cm[i][2] * pos[2];
		to[i] = hm[i][3] - p[i];
	}

	len = sqrt( to[0] * to[0] + to[1] * to[1] + to[2] * to[2] );
	facing = len > 0.01f ? ( n[0] * to[0] + n[1] * to[1] + n[2] * to[2] ) / len : 0.0f;
	alpha = bound( 0.0f, ( facing - 0.25f ) / 0.4f, 1.0f ) * vr_hud_alpha.value;

	if( alpha < 0.02f )
	{
		VR_UIHideHUD();
		return;
	}

	tex.handle = (void *)(uintptr_t)hud.tex;
	tex.eType = (ETextureType)1;
	tex.eColorSpace = (EColorSpace)1;

	ui.overlay->SetOverlayWidthInMeters( hud.handle, vr_hud_width.value );
	ui.overlay->SetOverlayAlpha( hud.handle, alpha );
	ui.overlay->SetOverlayTransformTrackedDeviceRelative( hud.handle, dev, &rel );
	ui.overlay->SetOverlayTexture( hud.handle, &tex );

	if( !hud.shown )
	{
		ui.overlay->ShowOverlay( hud.handle );
		hud.shown = true;
	}
}

void VR_UISetPointer( qboolean visible, float u, float v )
{
	dots[0].onkb = false;
	dots[0].want = visible;
	dots[0].u = u;
	dots[0].v = v;
}

void VR_UISetPointerLeft( qboolean visible, float u, float v )
{
	dots[1].onkb = false;
	dots[1].want = visible;
	dots[1].u = u;
	dots[1].v = v;
}

// the dot of a hand that points at the floating keyboard
void VR_UISetPointerKb( int idx, qboolean visible, float u, float v )
{
	dots[idx & 1].onkb = true;
	dots[idx & 1].want = visible;
	dots[idx & 1].u = u;
	dots[idx & 1].v = v;
}

// a small round marker: grey centre, dark outline, see-through outside (grey, like the rest of the game)
static void VR_UIDotTexture( vr_dot_t *dot )
{
	byte pix[64 * 64 * 4];
	int x, y;

	for( y = 0; y < 64; y++ )
	{
		for( x = 0; x < 64; x++ )
		{
			float dx = x - 31.5f, dy = y - 31.5f, r = sqrt( dx * dx + dy * dy );
			byte *p = &pix[( y * 64 + x ) * 4];

			if( r < 7.0f ) { p[0] = 175; p[1] = 175; p[2] = 175; p[3] = 255; }
			else if( r < 11.0f ) { p[0] = 25; p[1] = 25; p[2] = 25; p[3] = 235; }
			else { p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 0; }
		}
	}

	pglGenTextures( 1, &dot->tex );
	pglBindTexture( GL_TEXTURE_2D, dot->tex );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix );
	glState.currentTextures[glState.activeTMU] = -1;
	glState.currentTexturesIndex[glState.activeTMU] = -1;
}

static void VR_UIUpdateOnePointer( const HmdMatrix34_t *panel, int idx )
{
	vr_dot_t *dot = &dots[idx];
	HmdMatrix34_t m;
	Texture_t tex;
	float ox, oy;
	int i;

	if( dot->failed )
		return;

	if( vr_ui_pointer.value <= 0.0f || !dot->want )
	{
		if( dot->shown )
		{
			ui.overlay->HideOverlay( dot->handle );
			dot->shown = false;
		}

		return;
	}

	if( !dot->created )
	{
		if( ui.overlay->CreateOverlay( (char *)( idx ? "xash3d.cof.pointer.left" : "xash3d.cof.pointer" ), (char *)"Cry of Fear UI pointer", &dot->handle ) != EVROverlayError_VROverlayError_None )
		{
			dot->failed = true;
			return;
		}

		VR_UIDotTexture( dot );
		ui.overlay->SetOverlaySortOrder( dot->handle, 10 + idx );	// above the panel
		tex.handle = (void *)(uintptr_t)dot->tex;
		tex.eType = (ETextureType)1;
		tex.eColorSpace = (EColorSpace)1;
		ui.overlay->SetOverlayTexture( dot->handle, &tex );
		dot->created = true;
	}

	// on the panel where the ray hits, a little toward the viewer so it never sinks into the panel
	if( dot->onkb && kb.valid )
	{
		// on the floating keyboard (smaller, its keys are small)
		ox = ( dot->u - 0.5f ) * kb.w;
		oy = ( dot->v - 0.5f ) * kb.h;
		m = kb.mat;

		for( i = 0; i < 3; i++ )
			m.m[i][3] = kb.mat.m[i][3] + kb.mat.m[i][0] * ox + kb.mat.m[i][1] * oy + kb.mat.m[i][2] * 0.006f;

		ui.overlay->SetOverlayWidthInMeters( dot->handle, vr_ui_pointer.value * 0.45f );
	}
	else
	{
		ox = ( dot->u - 0.5f ) * ui.w;
		oy = ( dot->v - 0.5f ) * ui.h;
		m = *panel;

		for( i = 0; i < 3; i++ )
			m.m[i][3] = panel->m[i][3] + panel->m[i][0] * ox + panel->m[i][1] * oy + panel->m[i][2] * 0.012f;

		ui.overlay->SetOverlayWidthInMeters( dot->handle, vr_ui_pointer.value );
	}

	ui.overlay->SetOverlayTransformAbsolute( dot->handle, (ETrackingUniverseOrigin)1, &m );

	if( !dot->shown )
	{
		ui.overlay->ShowOverlay( dot->handle );
		dot->shown = true;
	}
}

static void VR_UIUpdatePointer( const HmdMatrix34_t *panel )
{
	VR_UIUpdateOnePointer( panel, 0 );
	VR_UIUpdateOnePointer( panel, 1 );
}

/*
=================
SteamVR keyboard. The engine (in_vr.c) says when a text box is open (vr_in_kbd). The characters typed
on the keyboard come back as overlay events and are handed to the engine in vr_in_kbd_chars, which
turns them into key presses for the game.
=================
*/
static void VR_UIKbdPlace( VROverlayHandle_t h );

// SteamVR shows its keyboard under the overlay it is opened for. For the panel that is under the panel. A small invisible overlay of its
// own, at the player's chest, is what the keyboard is opened for when it is to float there
static struct { VROverlayHandle_t handle; qboolean created, failed; } kbdo;

static qboolean VR_UIKbdCarrier( void )
{
	if( kbdo.created )
		return true;

	if( kbdo.failed || !ui.overlay )
		return false;

	if( ui.overlay->CreateOverlay( (char *)"xash3d.cof.kbd", (char *)"Cry of Fear keyboard", &kbdo.handle ) != EVROverlayError_VROverlayError_None )
	{
		kbdo.failed = true;
		return false;
	}

	ui.overlay->SetOverlayWidthInMeters( kbdo.handle, 0.12f );
	ui.overlay->SetOverlayAlpha( kbdo.handle, 0.04f );
	kbdo.created = true;
	return true;
}

// the keyboard floats in front of your chest, tilted up toward you (the panel is left to the screen of the computer): its little
// overlay is put there, the keyboard hangs under it. The overlay has to be in place, with a picture, and shown BEFORE the keyboard is
// opened for it, or SteamVR puts the keyboard under another overlay (the panel)
static void VR_UIKbdPlace( VROverlayHandle_t h )
{
	float hm[3][4], sy, cy, ta = DEG2RAD( vr_kbd_tilt.value ), ca = cos( ta ), sa = sin( ta ), r[3], u[3], n[3], up = 0.07f;
	HmdMatrix34_t k;
	Texture_t kt;
	int i;

	if( !ui.have_yaw )
		return;

	sy = sin( ui.panel_yaw );
	cy = cos( ui.panel_yaw );
	VR_GetHeadMatrix( hm );

	r[0] = cy;		r[1] = 0.0f;	r[2] = sy;			// right
	n[0] = -sy * ca;	n[1] = sa;	n[2] = cy * ca;		// the face of the keyboard: back at you, tilted up
	u[0] = sa * sy;	u[1] = ca;	u[2] = -sa * cy;		// its up (n x r)

	for( i = 0; i < 3; i++ )
	{
		k.m[i][0] = r[i];
		k.m[i][1] = u[i];
		k.m[i][2] = n[i];
	}

	// (the keyboard sits under the overlay, so the overlay is a little above where the keyboard is wanted)
	k.m[0][3] = hm[0][3] + sy * vr_kbd_dist.value + u[0] * up;
	k.m[1][3] = hm[1][3] - vr_kbd_drop.value + u[1] * up;
	k.m[2][3] = hm[2][3] - cy * vr_kbd_dist.value + u[2] * up;

	ui.overlay->SetOverlayTransformAbsolute( h, (ETrackingUniverseOrigin)1, &k );

	if( ui.tex )
	{
		kt.handle = (void *)(uintptr_t)ui.tex;
		kt.eType = (ETextureType)1;
		kt.eColorSpace = (EColorSpace)1;
		ui.overlay->SetOverlayTexture( h, &kt );
	}

	ui.overlay->ShowOverlay( h );
}

static void VR_UIKeyboard( void )
{
	static cvar_t *want_cv, *chars_cv;
	static qboolean kbd_open, kbd_blocked;
	static VROverlayHandle_t kbd_handle;
	struct VREvent_t ev;
	qboolean want;

	if( !ui.overlay )
		return;

	if( !want_cv ) want_cv = gEngfuncs.pfnGetCvarPointer( "vr_in_kbd" );
	if( !chars_cv ) chars_cv = gEngfuncs.pfnGetCvarPointer( "vr_in_kbd_chars" );

	want = want_cv && want_cv->value >= 0.5f;

	if( !want )
		kbd_blocked = false;

	if( want && !kbd_open && !kbd_blocked )
	{
		kbd_handle = ui.handle;

		if( vr_kbd_float.value )
		{
			if( VR_UIKbdCarrier( ) && ui.have_yaw )
			{
				kbd_handle = kbdo.handle;
				VR_UIKbdPlace( kbd_handle );
			}
			else gEngfuncs.Con_Printf( S_ERROR "VR: the floating keyboard could not be set up (overlay %s, panel position %s): it stays under the panel\n",
				kbdo.failed ? "failed" : "ok", ui.have_yaw ? "known" : "not known yet" );
		}

		if( ui.overlay->ShowKeyboardForOverlay( kbd_handle, EGamepadTextInputMode_k_EGamepadTextInputModeNormal,
			EGamepadTextInputLineMode_k_EGamepadTextInputLineModeSingleLine, (char *)"Type here", 64, (char *)"", true, 0 ) == EVROverlayError_VROverlayError_None )
			kbd_open = true;
		else kbd_blocked = true;	// could not open it, do not try every frame
	}
	else if( !want && kbd_open )
	{
		ui.overlay->HideKeyboard();
		kbd_open = false;

		if( kbdo.created )
			ui.overlay->HideOverlay( kbdo.handle );
	}

	if( kbd_open && kbd_handle != ui.handle )
		VR_UIKbdPlace( kbd_handle );

	while( ui.overlay->PollNextOverlayEvent( kbd_open ? kbd_handle : ui.handle, &ev, sizeof( ev )))
	{
		char buf[8], all[256];

		if( ev.eventType == EVREventType_VREvent_KeyboardCharInput )
		{
			// the header declares the typed text as an array of pointers, it really is 8 plain characters
			memcpy( buf, &ev.data.keyboard, 7 );
			buf[7] = 0;
		}
		else if( ev.eventType == EVREventType_VREvent_KeyboardDone )
		{
			buf[0] = '\r';
			buf[1] = 0;
		}
		else if( ev.eventType == EVREventType_VREvent_KeyboardClosed )
		{
			kbd_open = false;
			kbd_blocked = true;
			gEngfuncs.Cvar_SetValue( "vr_in_kbd_closed", 1.0f );
			continue;
		}
		else continue;

		Q_snprintf( all, sizeof( all ), "%s%s", chars_cv ? chars_cv->string : "", buf );
		gEngfuncs.Cvar_Set( "vr_in_kbd_chars", all );
	}
}

/*
=================
The keyboard of the computer. The engine (in_vr.c) draws it into the bottom left of the window like it always did (11 x 4 keys, cells
of min( width / 11, height / 4 ) pixels, vr_in_kb_show says it is there). Here it is copied out of the window into a texture of its
own and wiped from the window, so the screen of the computer has the whole panel, and the copy is shown by an overlay of its own
that floats in front of the player. The renderer also works out which key each hand points at (vr_in_kb_rkey, vr_in_kb_lkey).
=================
*/
static void VR_UIKbdCapture( int w, int h )
{
	static cvar_t *show_cv;
	int c, bw, bh;
	GLint scissor_box[4];
	GLfloat clear[4];
	GLboolean scissor;

	if( !show_cv ) show_cv = gEngfuncs.pfnGetCvarPointer( "vr_in_kb_show" );

	kb.want = false;

	if( !show_cv || show_cv->value < 0.5f || kb.failed || !VR_IsActive( ))
		return;

	c = Q_min( w / KB_COLS, ( h * 28 / 100 ) / KB_ROWS );	// (the same as in_vr.c)
	bw = c * KB_COLS;
	bh = c * KB_ROWS;

	if( c < 8 )
		return;

	if( !kb.tex || kb.tw != bw || kb.th != bh )
	{
		if( kb.tex )
			pglDeleteTextures( 1, &kb.tex );

		pglGenTextures( 1, &kb.tex );
		pglBindTexture( GL_TEXTURE_2D, kb.tex );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, bw, bh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
		kb.tw = bw;
		kb.th = bh;
	}

	pglBindTexture( GL_TEXTURE_2D, kb.tex );
	pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, bw, bh );
	glState.currentTextures[glState.activeTMU] = -1;
	glState.currentTexturesIndex[glState.activeTMU] = -1;

	// wipe it from the window
	scissor = pglIsEnabled( GL_SCISSOR_TEST );
	pglGetIntegerv( GL_SCISSOR_BOX, scissor_box );
	pglGetFloatv( GL_COLOR_CLEAR_VALUE, clear );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	pglClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	pglEnable( GL_SCISSOR_TEST );
	pglScissor( 0, 0, bw, bh );
	pglClear( GL_COLOR_BUFFER_BIT );
	pglScissor( scissor_box[0], scissor_box[1], scissor_box[2], scissor_box[3] );

	if( !scissor )
		pglDisable( GL_SCISSOR_TEST );

	pglClearColor( clear[0], clear[1], clear[2], clear[3] );
	kb.want = true;
}

// where the keyboard floats: in front of your chest, tilted up toward you, turned the way the panel faces
static void VR_UIUpdateKeyboard( const float hm[3][4] )
{
	float sy, cy, ta = DEG2RAD( vr_kb_tilt.value ), ca = cos( ta ), sa = sin( ta ), r[3], u[3], n[3], dist = vr_kb_dist.value, drop = vr_kb_drop.value;
	Texture_t tex;
	VRTextureBounds_t bounds;
	int i;

	if( !ui.overlay || kb.failed )
		return;

	if( !kb.want || !ui.have_yaw || !kb.tex )
	{
		kb.valid = false;

		if( kb.shown )
		{
			ui.overlay->HideOverlay( kb.handle );
			kb.shown = false;
		}

		return;
	}

	if( !kb.created )
	{
		if( ui.overlay->CreateOverlay( (char *)"xash3d.cof.keyboard.float", (char *)"Cry of Fear computer keyboard", &kb.handle ) != EVROverlayError_VROverlayError_None )
		{
			kb.failed = true;
			gEngfuncs.Con_Printf( S_ERROR "VR: the overlay for the floating keyboard could not be created\n" );
			return;
		}

		ui.overlay->SetOverlaySortOrder( kb.handle, 5 );	// above the panel, below the dots
		kb.created = true;
	}

	sy = sin( ui.panel_yaw );
	cy = cos( ui.panel_yaw );
	r[0] = cy;		r[1] = 0.0f;	r[2] = sy;
	n[0] = -sy * ca;	n[1] = sa;	n[2] = cy * ca;
	u[0] = sa * sy;	u[1] = ca;	u[2] = -sa * cy;

	for( i = 0; i < 3; i++ )
	{
		kb.mat.m[i][0] = r[i];
		kb.mat.m[i][1] = u[i];
		kb.mat.m[i][2] = n[i];
	}

	kb.mat.m[0][3] = hm[0][3] + sy * dist;
	kb.mat.m[1][3] = hm[1][3] - drop;
	kb.mat.m[2][3] = hm[2][3] - cy * dist;
	kb.w = bound( 0.2f, vr_kb_width.value, 1.2f );
	kb.h = kb.w * (float)kb.th / (float)kb.tw;
	kb.valid = true;

	tex.handle = (void *)(uintptr_t)kb.tex;
	tex.eType = (ETextureType)1;
	tex.eColorSpace = (EColorSpace)1;
	bounds.uMin = 0.0f; bounds.uMax = 1.0f; bounds.vMin = 0.0f; bounds.vMax = 1.0f;

	ui.overlay->SetOverlayWidthInMeters( kb.handle, kb.w );
	ui.overlay->SetOverlayAlpha( kb.handle, 1.0f );
	ui.overlay->SetOverlayTransformAbsolute( kb.handle, (ETrackingUniverseOrigin)1, &kb.mat );
	ui.overlay->SetOverlayTexture( kb.handle, &tex );
	ui.overlay->SetOverlayTextureBounds( kb.handle, &bounds );

	if( !kb.shown )
	{
		ui.overlay->ShowOverlay( kb.handle );
		kb.shown = true;
	}
}

// Where does a ray (tracking space, meters) hit the floating keyboard? key: row * 11 + column of the key, or -2 for the board between
// the keys. u: 0..1 from the left, v: 0..1 from the bottom
qboolean VR_UIKbdRayHit( const float origin[3], const float dir[3], int *key, float *u, float *v, float *dist )
{
	float nrm[3], denom, t, rel[3], x, y;
	int i, row, col;

	if( !kb.valid )
		return false;

	for( i = 0; i < 3; i++ )
		nrm[i] = kb.mat.m[i][2];

	denom = dir[0] * nrm[0] + dir[1] * nrm[1] + dir[2] * nrm[2];

	if( fabs( denom ) < 0.0001f )
		return false;

	t = (( kb.mat.m[0][3] - origin[0] ) * nrm[0] + ( kb.mat.m[1][3] - origin[1] ) * nrm[1] + ( kb.mat.m[2][3] - origin[2] ) * nrm[2] ) / denom;

	if( t <= 0.0f || t > 5.0f )
		return false;

	for( i = 0; i < 3; i++ )
		rel[i] = origin[i] + dir[i] * t - kb.mat.m[i][3];

	x = ( rel[0] * kb.mat.m[0][0] + rel[1] * kb.mat.m[1][0] + rel[2] * kb.mat.m[2][0] ) / kb.w + 0.5f;
	y = ( rel[0] * kb.mat.m[0][1] + rel[1] * kb.mat.m[1][1] + rel[2] * kb.mat.m[2][1] ) / kb.h + 0.5f;

	if( x < 0.0f || x >= 1.0f || y < 0.0f || y >= 1.0f )
		return false;

	col = (int)( x * KB_COLS );
	row = (int)(( 1.0f - y ) * KB_ROWS );
	col = bound( 0, col, KB_COLS - 1 );
	row = bound( 0, row, KB_ROWS - 1 );

	*key = col < kb_rowlen[row] ? row * KB_COLS + col : -2;
	*u = x;
	*v = y;
	*dist = t;
	return true;
}

// The padlock: its picture (gfx/vgui/puzzle/padlock_buttons.tga, with the four dials) is put by the game at the bottom of the window,
// in the middle (CPadlock in client.dll). Looking for it in the window was slow: the buttons are dark and small, and they were only
// found (and zoomed to) once something under the hand lit them up. Its place is known, so the box is simply worked out
static qboolean VR_UIPadlockBox( int w, int h )
{
	static int tga_w, tga_h;
	static qboolean tried;
	float iw, ih;

	if( !tried )
	{
		fs_offset_t len = 0;
		byte *tga;

		tried = true;
		tga = gEngfuncs.fsapi->LoadFileMalloc( "gfx/vgui/puzzle/padlock_buttons.tga", &len, false );

		if( tga )
		{
			if( len > 18 )
			{
				tga_w = tga[12] | ( tga[13] << 8 );
				tga_h = tga[14] | ( tga[15] << 8 );
			}

			free( tga );
		}
	}

	if( tga_w < 16 || tga_h < 16 || tga_w > w || tga_h > h )
	{
		// (the picture was not read: it is a strip in the middle of the bottom of the window)
		tga_w = Q_max( 16, w * 3 / 10 );
		tga_h = Q_max( 16, h / 6 );
	}

	iw = (float)tga_w / w;
	ih = (float)tga_h / h;

	ui.box[0] = 0.5f - iw * 0.5f;
	ui.box[1] = 0.5f + iw * 0.5f;
	ui.box[2] = 1.0f - ih;	// (from the top)
	ui.box[3] = 1.0f;
	return true;
}

// called at the very start of R_EndFrame, before the frame is presented
void VR_UIUpdate( void )
{
	float m[3][4];
	HmdMatrix34_t panel;
	Texture_t tex;
	float fx, fz, len, head_yaw, diff, dist, zx, zz, pw, ph;
	qboolean cutscene = false, covered_black = false, intro_map = false;
	int w = gpGlobals->width, h = gpGlobals->height;

	VR_UIProbe();

	// the floating keyboard comes out of the window first: it is not part of what the menu shows (and is not looked at for the zoom)
	VR_UIKbdCapture( w, h );
	covered_black = VR_UIWindowCovered();
	VR_KeyWindowAlpha();

	// no 3D picture this frame (the intro videos, the Xash menu, loading): the panel with the window is all there is,
	// and SteamVR's own environment is faded to black behind it
	{
		static struct VR_IVRCompositor_FnTable *comp;
		static qboolean tried, faded;
		qboolean noscene = VR_NoScenePrepare();

		if( !tried && VR_IsActive( ))
		{
			char cname[64];

			tried = true;
			Q_snprintf( cname, sizeof( cname ), "FnTable:%s", IVRCompositor_Version );
			comp = (struct VR_IVRCompositor_FnTable *)VR_GetInterface( cname );
		}

		if( comp )
		{
			if( noscene && !faded )
			{
				comp->FadeToColor( 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, true );
				faded = true;
			}
			else if( !noscene && faded )
			{
				comp->FadeToColor( 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, true );
				faded = false;
			}
		}
	}

	if( ui.failed || !VR_IsActive( ))
		return;

	if( !ui.overlay && !VR_UICreate( ))
	{
		ui.failed = true;
		return;
	}

	VR_UIKeyboard();

	// which kind of menu is open decides how the panel is shown
	{
		static cvar_t *c_menu, *c_ours, *c_main, *c_con, *c_clothes, *c_padlock;
		qboolean in_menu, ours, mainmenu, console, active, opaque, clothes, padlock;
		float want[4] = { 0.0f, 1.0f, 0.0f, 1.0f };	// the part of the window to show: u0 u1 and v0 v1 (v from the TOP, as OpenVR counts it)

		if( !c_menu ) c_menu = gEngfuncs.pfnGetCvarPointer( "vr_in_menu" );
		if( !c_ours ) c_ours = gEngfuncs.pfnGetCvarPointer( "vr_in_ourmenu" );
		if( !c_main ) c_main = gEngfuncs.pfnGetCvarPointer( "vr_in_mainmenu" );
		if( !c_con ) c_con = gEngfuncs.pfnGetCvarPointer( "vr_in_console" );
		if( !c_clothes ) c_clothes = gEngfuncs.pfnGetCvarPointer( "vr_in_clothes" );
		if( !c_padlock ) c_padlock = gEngfuncs.pfnGetCvarPointer( "vr_in_padlock" );

		in_menu = c_menu && c_menu->value > 0.5f;
		ours = c_ours && c_ours->value > 0.5f;
		mainmenu = c_main && c_main->value > 0.5f;
		console = c_con && c_con->value > 0.5f;
		clothes = c_clothes && c_clothes->value > 0.5f;	// the wardrobe of the unlockables room
		padlock = c_padlock && c_padlock->value > 0.5f;	// the combination lock
		// (the main menu is shown as it is: all of the window, its own transparency)
		active = in_menu && !ours && !console && !mainmenu;
		opaque = vr_ui_opaque.value && active;

		if( !active )
		{
			ui.found = false;
			ui.first = true;	// (the first picture of the next menu is looked at, and taken, at once)
			ui.active_frames = 0;
			ui.scan_wait = 99;
		}
		else if( clothes )
		{
			// the wardrobe: its exit and its buttons sit all over the window, and they light up (and so change what is looked at)
			// under the hand. It is shown whole, never scaled
			ui.found = false;
			ui.first = true;
			ui.active_frames = 0;
			ui.scan_wait = 99;
		}
		else if( vr_ui_zoom.value > 1.001f )
		{
			// the menus of the game: show the part of the window that has something in it, scaled up as far as allowed. Each menu has
			// its own size and place, so where the picture is is looked for. Every frame while the menu is new, then every few frames
			ui.active_frames++;
			ui.scan_wait++;

			if( padlock )
			{
				// its place is known: no looking for it, so it is zoomed to from the very first frame and never changes
				ui.found = VR_UIPadlockBox( w, h );
			}
			else if( ui.first || ui.active_frames < 16 || ui.scan_wait >= 2 )
			{
				ui.scan_wait = 0;
				VR_UIScanContent( w, h );
			}

			if( ui.found )
			{
				float zmax = bound( 1.0f, Q_max( vr_ui_zoom.value, vr_ui_zoom_max.value ), 6.0f );
				float bw = ui.box[1] - ui.box[0], bh = ui.box[3] - ui.box[2];
				float sz = Q_max(( Q_max( bw, bh ) + 0.05f ) * 1.04f, 1.0f / zmax );
				float cx = ( ui.box[0] + ui.box[1] ) * 0.5f, cy = ( ui.box[2] + ui.box[3] ) * 0.5f, x0, y0;

				sz = bound( 0.15f, sz, 1.0f );
				x0 = bound( 0.0f, cx - sz * 0.5f, 1.0f - sz );
				y0 = bound( 0.0f, cy - sz * 0.5f, 1.0f - sz );
				want[0] = x0;
				want[1] = x0 + sz;
				want[2] = y0;
				want[3] = y0 + sz;
			}
			else if( !ui.first )
			{
				// nothing found for a moment: stay as it is
				want[0] = ui.u0; want[1] = ui.u1; want[2] = ui.v0; want[3] = ui.v1;
			}
		}

		// The part to show. When the menu has just opened it is taken at once. After that the picture stands still: it only changes when
		// the menu really shows something else (another screen of the inventory: a big change, taken at once, no gliding) or when
		// something of the menu would fall outside of what is shown. Small changes (a button lighting up under the hand, a fading
		// edge) are ignored: the hand points at the picture, so a picture that moves under it moves what it points at
		{
			float dmax = Q_max( Q_max( fabs( want[0] - ui.u0 ), fabs( want[1] - ui.u1 )), Q_max( fabs( want[2] - ui.v0 ), fabs( want[3] - ui.v1 )));
			qboolean outside = want[0] < ui.u0 - 0.03f || want[1] > ui.u1 + 0.03f || want[2] < ui.v0 - 0.03f || want[3] > ui.v1 + 0.03f;

			if( !active || ui.u1 <= ui.u0 || ui.v1 <= ui.v0 || ( ui.first && ui.found ) || dmax > 0.12f || ( outside && dmax > 0.03f ))
			{
				ui.u0 = want[0]; ui.u1 = want[1]; ui.v0 = want[2]; ui.v1 = want[3];

				if( ui.found )
					ui.first = false;
			}
		}

		if( clothes )
		{
			ui.u0 = 0.0f; ui.u1 = 1.0f; ui.v0 = 0.0f; ui.v1 = 1.0f;
		}

		// The menus of the game are drawn over a transparent window, so their see-through parts (the slots of the inventory) show the
		// world, like a hologram. Everything of the window that has any colour at all is made solid before it is copied; what is
		// completely transparent (the padlock's empty background) stays transparent. The alpha channel is doubled, again and again,
		// until what is not 0 is 1. Only the alpha channel is written, the colours are not touched
		if( opaque )
			VR_UIMakeSolid( w, h );
	}

	// copy the transparent-background 2D layer
	VR_UIEnsureTexture( w, h );
	pglBindTexture( GL_TEXTURE_2D, ui.tex );
	pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h );
	glState.currentTextures[glState.activeTMU] = -1;
	glState.currentTexturesIndex[glState.activeTMU] = -1;

	// where is the head looking (horizontally)?
	VR_GetHeadMatrix( m );
	fx = -m[0][2];
	fz = -m[2][2];
	len = sqrt( fx * fx + fz * fz );

	if( len > 0.2f )
		head_yaw = atan2( fx, -fz );	// 0 = looking along -Z, positive toward +X
	else
		head_yaw = ui.have_yaw ? ui.panel_yaw : 0.0f;

	if( !ui.have_yaw )
	{
		ui.panel_yaw = head_yaw;
		ui.have_yaw = true;
	}

	diff = VR_WrapPi( head_yaw - ui.panel_yaw );

	if( vr_ui_follow.value )
	{
		// start easing when you look well away from the panel, stop when it is nearly centered again
		if( fabs( diff ) > DEG2RAD( 40.0f )) ui.following = true;
		else if( fabs( diff ) < DEG2RAD( 8.0f )) ui.following = false;

		if( ui.following )
			ui.panel_yaw = VR_WrapPi( ui.panel_yaw + diff * 0.06f );
	}

	// the menus are laid out relative to the window height, so the panel height is what stays fixed
	ph = vr_ui_size.value;

	if( vr_ui_width.value > 0.0f )
	{
		pw = vr_ui_width.value;
		ph = pw * (float)h / (float)w;
	}
	else
	{
		pw = ph * (float)w / (float)h;
	}

	if( pw > vr_ui_maxwidth.value )
	{
		ph *= vr_ui_maxwidth.value / pw;
		pw = vr_ui_maxwidth.value;
	}

	dist = vr_ui_distance.value;

	// panel faces the viewer: its +Z axis points back at the head
	zx = -sin( ui.panel_yaw );
	zz = cos( ui.panel_yaw );

	panel.m[0][0] = zz;	panel.m[0][1] = 0.0f;	panel.m[0][2] = zx;	panel.m[0][3] = m[0][3] + sin( ui.panel_yaw ) * dist;
	panel.m[1][0] = 0.0f;	panel.m[1][1] = 1.0f;	panel.m[1][2] = 0.0f;	panel.m[1][3] = m[1][3] + vr_ui_height.value;
	panel.m[2][0] = -zx;	panel.m[2][1] = 0.0f;	panel.m[2][2] = zz;	panel.m[2][3] = m[2][3] - cos( ui.panel_yaw ) * dist;

	ui.center[0] = panel.m[0][3]; ui.center[1] = panel.m[1][3]; ui.center[2] = panel.m[2][3];
	ui.right[0] = panel.m[0][0]; ui.right[1] = panel.m[1][0]; ui.right[2] = panel.m[2][0];
	ui.normal[0] = panel.m[0][2]; ui.normal[1] = panel.m[1][2]; ui.normal[2] = panel.m[2][2];
	ui.w = pw;
	ui.h = ph;
	ui.valid = true;

	tex.handle = (void *)(uintptr_t)ui.tex;
	tex.eType = (ETextureType)1;		// OpenGL
	tex.eColorSpace = (EColorSpace)1;	// gamma

	ui.overlay->SetOverlayWidthInMeters( ui.handle, pw );
	// cutscenes show no UI at all (the engine says when the camera is not the player)
	{
		static cvar_t *cut, *allow;

		if( !cut ) cut = gEngfuncs.pfnGetCvarPointer( "vr_in_cutscene" );
		if( !allow ) allow = gEngfuncs.pfnGetCvarPointer( "vr_ui_cutscene" );

		cutscene = cut && cut->value > 0.5f && ( !allow || allow->value > 0.5f );

		// The text of the monologue at the start of a new game is shown (only on the maps listed here, for now c_intro: the rest of the
		// game keeps what it always did)
		intro_map = WORLDMODEL && Q_stristr( WORLDMODEL->name, "c_intro" ) != NULL;

		if( covered_black && intro_map )
			cutscene = false;

		// Anything the game writes into the window during a cutscene (the monologue, subtitles) is shown: the window is looked at every
		// few frames, and when there is something in it the panel stays visible for a while, scaled up to it
		// (only on the maps listed here, for now c_intro: the rest of the game keeps what it always did)
		if( cutscene && intro_map )
		{
			static int cs_wait;
			static double cs_hold;
			static float cs_crop[4];
			double now = gp_host ? gp_host->realtime : 0.0;

			if( ++cs_wait >= 4 )
			{
				cs_wait = 0;
				VR_UIScanContent( w, h );

				if( ui.found )
				{
					float bw = ui.box[1] - ui.box[0], bh = ui.box[3] - ui.box[2];
					float sz = bound( 0.4f, ( Q_max( bw, bh ) + 0.05f ) * 1.04f, 1.0f );
					float cx = ( ui.box[0] + ui.box[1] ) * 0.5f, cy = ( ui.box[2] + ui.box[3] ) * 0.5f;

					cs_crop[0] = bound( 0.0f, cx - sz * 0.5f, 1.0f - sz );
					cs_crop[1] = cs_crop[0] + sz;
					cs_crop[2] = bound( 0.0f, cy - sz * 0.5f, 1.0f - sz );
					cs_crop[3] = cs_crop[2] + sz;
					cs_hold = now + 1.0;
				}
			}

			if( now < cs_hold )
			{
				cutscene = false;
				ui.u0 = cs_crop[0]; ui.u1 = cs_crop[1]; ui.v0 = cs_crop[2]; ui.v1 = cs_crop[3];
			}
		}
	}

	ui.overlay->SetOverlayAlpha( ui.handle, cutscene ? 0.0f : vr_ui_alpha.value );
	ui.overlay->SetOverlayTransformAbsolute( ui.handle, (ETrackingUniverseOrigin)1, &panel );
	ui.overlay->SetOverlayTexture( ui.handle, &tex );

	{
		VRTextureBounds_t bounds;

		bounds.uMin = ui.u0;
		bounds.uMax = ui.u1;
		bounds.vMin = ui.v0;	// (OpenVR counts v from the top)
		bounds.vMax = ui.v1;
		ui.overlay->SetOverlayTextureBounds( ui.handle, &bounds );
	}

	if( cutscene )
	{
		ui.valid = false;
		VR_UIHideHUD();
		VR_DrainGLErrors();
		return;
	}

	VR_UIUpdateKeyboard( m );
	VR_UIUpdatePointer( &panel );
	VR_UIUpdateHUD();
	VR_DrainGLErrors();
}

/*
=================
Where does a ray (tracking space, meters) hit the UI panel?
u: 0..1 from the left, v: 0..1 from the bottom, dist in meters.
=================
*/
qboolean VR_UIRayHit( const float origin[3], const float dir[3], float *u, float *v, float *dist )
{
	float denom, t, rel[3], x, y;
	int i;

	if( !ui.valid )
		return false;

	denom = dir[0] * ui.normal[0] + dir[1] * ui.normal[1] + dir[2] * ui.normal[2];

	if( fabs( denom ) < 0.0001f )
		return false;

	t = (( ui.center[0] - origin[0] ) * ui.normal[0] + ( ui.center[1] - origin[1] ) * ui.normal[1] + ( ui.center[2] - origin[2] ) * ui.normal[2] ) / denom;

	if( t <= 0.0f || t > 10.0f )
		return false;

	for( i = 0; i < 3; i++ )
		rel[i] = origin[i] + dir[i] * t - ui.center[i];

	x = ( rel[0] * ui.right[0] + rel[1] * ui.right[1] + rel[2] * ui.right[2] ) / ui.w + 0.5f;
	y = rel[1] / ui.h + 0.5f;	// the panel is upright, so "up" is the vertical axis

	if( x < 0.0f || x > 1.0f || y < 0.0f || y > 1.0f )
		return false;

	*u = x;
	*v = y;
	*dist = t;
	return true;
}
