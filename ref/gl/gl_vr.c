/*
gl_vr.c - OpenVR (SteamVR) stereo output for the GL renderer
Cry of Fear VR project, milestone 1: head-tracked stereo view.
Copyright (C) 2026 contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Design notes:
- The engine is 32-bit (Cry of Fear's DLLs are 32-bit), so we use OpenVR, loading
  openvr_api.dll at runtime. SteamVR ships a 32-bit copy in SteamVR\bin\win32.
- No FBO redirection: each eye is rendered with the normal scene path, then copied
  from the current framebuffer into a per-eye texture and submitted to the compositor.
- The 2D HUD/menus are NOT in the headset yet (milestone 1). They still show in the window.
*/
#include "gl_vr.h"

#ifndef GL_READ_BUFFER
#define GL_READ_BUFFER		0x0C02
#endif
#ifndef GL_DRAW_BUFFER
#define GL_DRAW_BUFFER		0x0C01
#endif
#ifndef GL_COLOR_WRITEMASK
#define GL_COLOR_WRITEMASK	0x0C23
#endif
#ifndef GL_CLIENT_ALL_ATTRIB_BITS
#define GL_CLIENT_ALL_ATTRIB_BITS	0xFFFFFFFFu
#endif

static void VR_UIProbe_f( void );

#ifndef GL_INTENSITY
#define GL_INTENSITY		0x8049
#endif

static void VR_DualCutAdjust_f( void )
{
	if( gEngfuncs.Cmd_Argc() > 1 )
		gEngfuncs.Cvar_SetValue( "vr_dual_cut", gEngfuncs.pfnGetCvarFloat( "vr_dual_cut" ) + Q_atof( gEngfuncs.Cmd_Argv( 1 )));
}
#include "xash3d_mathlib.h"
#include <ctype.h>

#ifndef PM_STUDIO_BOX
#define PM_STUDIO_BOX	0x00000002	// trace against boxes of studio models (from pm_defs.h)
#endif

#include <stdint.h>
#include <stdbool.h>

/*
=================
Minimal OpenVR C interface definitions.

Valve's openvr_capi.h does not compile as C with MSVC, so only the pieces used here are declared.
The function tables must match the layout of the "FnTable:" interfaces exactly (members are
listed in Valve's order, anything we do not call is a placeholder pointer).
Interface versions: IVRSystem_019, IVRCompositor_022 (both still served by current SteamVR).
=================
*/
#if defined( _WIN32 )
#include <windows.h>
#define VR_FN __stdcall
#else
#define VR_FN
#endif

#ifndef GL_RENDERBUFFER
#define GL_RENDERBUFFER		0x8D41
#endif
#ifndef GL_DEPTH24_STENCIL8
#define GL_DEPTH24_STENCIL8		0x88F0
#endif

#ifndef GL_VIEWPORT
#define GL_VIEWPORT		0x0BA2
#endif

#ifndef GL_COLOR_CLEAR_VALUE
#define GL_COLOR_CLEAR_VALUE	0x0C22
#endif

#define VR_MAX_DEVICES		64
#define VR_HMD_INDEX		0
#define VR_INIT_NONE		0
#define VR_APP_SCENE		1
#define VR_TRACKING_STANDING	1
#define VR_TEXTURE_OPENGL		1
#define VR_COLORSPACE_GAMMA		1
#define VR_SUBMIT_DEFAULT		0
#define VR_COMPOSITOR_OK		0

typedef struct { float m[3][4]; } HmdMatrix34_t;
typedef struct { float v[3]; } HmdVector3_t;

typedef struct
{
	HmdMatrix34_t	mDeviceToAbsoluteTracking;
	HmdVector3_t	vVelocity;
	HmdVector3_t	vAngularVelocity;
	int		eTrackingResult;
	bool		bPoseIsValid;
	bool		bDeviceIsConnected;
} TrackedDevicePose_t;

typedef struct
{
	void		*handle;
	int		eType;
	int		eColorSpace;
} Texture_t;

typedef struct
{
	float		uMin, vMin;
	float		uMax, vMax;
} VRTextureBounds_t;

struct VR_IVRSystem_FnTable
{
	void (VR_FN *GetRecommendedRenderTargetSize)( uint32_t *pnWidth, uint32_t *pnHeight );
	void *GetProjectionMatrix;	// not used
	void (VR_FN *GetProjectionRaw)( int eEye, float *pfLeft, float *pfRight, float *pfTop, float *pfBottom );
	void *ComputeDistortion;	// not used
	HmdMatrix34_t (VR_FN *GetEyeToHeadTransform)( int eEye );
};

struct VR_IVRCompositor_FnTable
{
	void (VR_FN *SetTrackingSpace)( int eOrigin );
	void *GetTrackingSpace;		// not used
	int (VR_FN *WaitGetPoses)( TrackedDevicePose_t *pRenderPoseArray, uint32_t unRenderPoseArrayCount,
		TrackedDevicePose_t *pGamePoseArray, uint32_t unGamePoseArrayCount );
	void *GetLastPoses;		// not used
	void *GetLastPoseForTrackedDeviceIndex;	// not used
	int (VR_FN *Submit)( int eEye, Texture_t *pTexture, VRTextureBounds_t *pBounds, int nSubmitFlags );
};

static const char *VR_SYSTEM_INTERFACE = "FnTable:IVRSystem_019";
static const char *VR_COMPOSITOR_INTERFACE = "FnTable:IVRCompositor_022";

typedef intptr_t (*pfnVR_InitInternal)( int *peError, int eType );
typedef intptr_t (*pfnVR_GetGenericInterface)( const char *pchInterfaceVersion, int *peError );
typedef bool (*pfnVR_IsHmdPresent)( void );

static CVAR_DEFINE_AUTO( vr_enable, "0", 0, "enable SteamVR (OpenVR) stereo rendering" );
static CVAR_DEFINE_AUTO( vr_worldscale, "39.37", 0, "game units per meter (GoldSrc: 1 unit = 1 inch)" );
static CVAR_DEFINE_AUTO( vr_flip_roll, "0", 0, "set to 1 if head roll is inverted" );
static CVAR_DEFINE_AUTO( vr_positional, "1", 0, "0 = ignore head movement (rotation only), useful for diagnosing warping" );
static CVAR_DEFINE_AUTO( vr_sym_proj, "1", FCVAR_ARCHIVE, "1 = draw each eye with a centred (symmetric) camera like the normal game and let SteamVR crop the part your lens needs. The game's own water, glass and sky effects assume a centred camera and warp otherwise. 0 = the headset's off-centre frustum" );
static CVAR_DEFINE_AUTO( vr_flip_vfov, "1", FCVAR_ARCHIVE, "diagnostic for vr_sym_proj 0 only (it has no effect with vr_sym_proj 1): swap the up and down field of view. Try 1 if what is drawn sits a little too low or high compared to the menu pointer" );
static CVAR_DEFINE_AUTO( vr_fov_scale, "1.0", 0, "diagnostic: scale the rendered field of view tangents (1.0 = exact)" );
static CVAR_DEFINE_AUTO( vr_crouch_height, "0.30", FCVAR_ARCHIVE, "meters below your recentered height that count as physically crouching (you stand up again at 60% of this)" );
static CVAR_DEFINE_AUTO( vr_ceiling, "1", FCVAR_ARCHIVE, "1 = your head cannot go above a ceiling (a low vent you crouched into): the view is pushed down" );
static CVAR_DEFINE_AUTO( vr_ceiling_gap, "6", FCVAR_ARCHIVE, "units kept between your head and the ceiling (the view is pushed down this much further, so nothing of the outside shows through the roof)" );
static CVAR_DEFINE_AUTO( vr_light_clip, "1", FCVAR_ARCHIVE, "1 = the phone light does not go behind a wall when your hand is inside it" );
static CVAR_DEFINE_AUTO( vr_grip_arm_cut, "1", FCVAR_ARCHIVE, "the weapon's own left arm (the hand gripping the weapon): units behind its wrist where it is cut off (bigger = more arm). Saved per weapon with vr_weapon_save" );
static CVAR_DEFINE_AUTO( vr_grip_arm_cut_pitch, "0", FCVAR_ARCHIVE, "tilt of the gripping hand's cut, up/down (degrees). Saved per weapon" );
static CVAR_DEFINE_AUTO( vr_grip_arm_cut_yaw, "0", FCVAR_ARCHIVE, "tilt of the gripping hand's cut, left/right (degrees). Saved per weapon" );
static CVAR_DEFINE_AUTO( vr_grip_cut, "0", FCVAR_ARCHIVE, "the weapon's own left arm, shown while your left hand grips the weapon: units behind your left controller where it is cut off (0 = not cut). Saved per weapon with vr_weapon_save" );
static CVAR_DEFINE_AUTO( vr_grip_cut_pitch, "0", FCVAR_ARCHIVE, "tilt of the grip cut, up/down (degrees)" );
static CVAR_DEFINE_AUTO( vr_grip_cut_yaw, "0", FCVAR_ARCHIVE, "tilt of the grip cut, left/right (degrees)" );
static CVAR_DEFINE_AUTO( vr_crouch_follow, "0", FCVAR_ARCHIVE, "1 = the view height given back when you crouch follows the game's own crouch curve exactly, so you see none of its crouch animation, only your real head" );
static CVAR_DEFINE_AUTO( vr_crouch_full, "34", FCVAR_ARCHIVE, "how far the game lowers its view for a crouch (units), until it has been measured" );
static CVAR_DEFINE_AUTO( vr_crouch_comp, "28", FCVAR_ARCHIVE, "units the view is given back when you crouch in real life (the game lowers its view too, so it is not counted twice). 28 is the old way: a small crouch animation is still seen but it always works. 0 = measured automatically (experimental)" );
static CVAR_DEFINE_AUTO( vr_nofreeze_models, "", 0, "weapons that are never held in the idle pose (their own animation is used): part of the file name, + between names" );
static CVAR_DEFINE_AUTO( vr_vm_rot_local, "1", FCVAR_ARCHIVE, "1 = the weapon's pitch/yaw/roll turn in the hand's own axes. 0 = the old way (added to world angles)" );
static CVAR_DEFINE_AUTO( vr_light_pitch, "0", 0, "tilt the spotlight up (+) or down (-) from where the controller points, degrees (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_light_yaw, "0", 0, "turn the spotlight left (+) or right (-) from where the controller points, degrees (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_vm_mirror, "-1", 0, "mirror the weapon in hand left-right: -1 = automatic (vr_mirror_models), 0 = never, 1 = always (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_mirror_models, "flare", 0, "weapon model names (separated by +) that the game holds in the left hand, mirrored to the right" );
static CVAR_DEFINE_AUTO( vr_eye_prepass, "2", FCVAR_ARCHIVE, "draw an eye twice and keep the second picture (for objects that are black in one eye, or a sky that lags, when the game's opengl32.dll is used): 1 = left eye twice, 2 = both eyes twice" );
static CVAR_DEFINE_AUTO( vr_roomscale, "1", FCVAR_ARCHIVE, "1 = your character walks to where you really stand in your room" );
static CVAR_DEFINE_AUTO( vr_room_deadzone, "4", FCVAR_ARCHIVE, "how far (game units, about 2.5 cm each) you have to step before your character follows" );
static CVAR_DEFINE_AUTO( vr_hide_models, "", 0, "weapon / prop model names (parts, separated by +) that are not drawn at all. Find the name with vr_ents. For things that should not be visible, like the big flat terrain" );
static CVAR_DEFINE_AUTO( vr_hide_renderfx, "", 0, "render fx numbers (separated by +) whose entities are not drawn, e.g. 92+184. See vr_ents" );
static CVAR_DEFINE_AUTO( vr_scope_line, "1", FCVAR_ARCHIVE, "thickness of the scope crosshair in pixels" );
static CVAR_DEFINE_AUTO( vr_anim_still, "idle+fidget", 0, "weapon animations (name parts, separated by +) that never play: the weapon stays in the first frame. Keeps the aim steady" );
static CVAR_DEFINE_AUTO( vr_anim_end, "draw+equip", 0, "weapon animations (name parts, separated by +) that are skipped: the weapon is shown in the ready pose right away" );
static CVAR_DEFINE_AUTO( vr_empty_hand, "models/weapons/v_actions.mdl", FCVAR_ARCHIVE, "the model shown as your right hand when you hold nothing. Empty = none" );
static CVAR_DEFINE_AUTO( vr_room_maxlag, "9", FCVAR_ARCHIVE, "how far (game units) your head can get ahead of your character before the view is pulled back. This is what stops you walking through walls" );
static CVAR_DEFINE_AUTO( vr_eye_flush, "0", FCVAR_ARCHIVE, "experiment for thin / see-through textures that are missing in VR: 1 = glFlush, 2 = glFinish at the end of each eye" );
static CVAR_DEFINE_AUTO( vr_aim_pitch, "0", 0, "aim the shots higher (+) or lower (-) than the controller points, degrees (saved per weapon). For items like the camera" );
static CVAR_DEFINE_AUTO( vr_aim_yaw, "0", 0, "aim the shots to the left (+) or right (-) of where the controller points, degrees (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_light_x, "6", 0, "where the light sits, forward of the hand (weapon axes, saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_light_y, "0", 0, "where the light sits, left of the hand (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_light_z, "0", 0, "where the light sits, above the hand (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_scope, "1", FCVAR_ARCHIVE, "1 = rifle scope: lift the rifle to your eye and the scope shows a zoomed view" );
static CVAR_DEFINE_AUTO( vr_scope_models, "rifle+sniper+hunting", 0, "weapon model names (separated by +) that have a scope" );
static CVAR_DEFINE_AUTO( vr_scope_fov, "2", 0, "field of view of the scope image in degrees (smaller = more zoom, saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_scope_bone, "Object02", FCVAR_ARCHIVE, "part of the name of the rifle bone the scope lens follows (empty or not found = the bone with the most vertices)" );
static CVAR_DEFINE_AUTO( vr_scope_debug, "0", 0, "1 = print which bone the scope follows and how far it moved" );
static CVAR_DEFINE_AUTO( vr_scope_follow, "1", FCVAR_ARCHIVE, "1 = the scope lens moves with the rifle during reload animations" );
static CVAR_DEFINE_AUTO( vr_scope_x, "0.4", 0, "scope eyepiece position, forward of the hand (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_scope_y, "-0.3", 0, "scope eyepiece position, left of the hand (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_scope_z, "2.5", 0, "scope eyepiece position, above the hand (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_scope_radius, "0.4", 0, "radius of the scope lens in game units (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_scope_cam, "6", 0, "how far in front of the eyepiece the scope camera sits" );
static CVAR_DEFINE_AUTO( vr_scope_range, "20", 0, "the scope view only renders while your head is this close to the eyepiece" );
static CVAR_DEFINE_AUTO( vr_sky_dome, "0", 0, "1 = draw the sky models (sky_sphere_*.mdl) around you with our own code. Off by default: the game draws its own sky" );
static CVAR_DEFINE_AUTO( vr_hide_crosshair, "1", FCVAR_ARCHIVE, "1 = switch the game's crosshair off (the laser and red cross are your aim)" );
static CVAR_DEFINE_AUTO( vr_physical_crouch, "1", FCVAR_ARCHIVE, "1 = crouching in real life also crouches the character, so you can get through low gaps" );
static CVAR_DEFINE_AUTO( vr_use_fbo, "0", 0, "1 = render each eye into its own buffer at SteamVR's recommended size (experimental). 0 = render in the window and copy" );
static CVAR_DEFINE_AUTO( vr_res_boost, "1", FCVAR_ARCHIVE, "1 = the 3D picture is drawn at the resolution SteamVR / Virtual Desktop asks for, whatever the size of the 1440 window (the HUD and menus stay at the window's size). It is worked out once, when the game starts: change it and restart. 0 = the 3D picture is as sharp as the window" );
static CVAR_DEFINE_AUTO( vr_res_scale, "1.0", 0, "with vr_res_boost: how sharp, as a multiple of what the headset asks for (0.8 = lighter on the graphics card, 1.2 = sharper)" );
static CVAR_DEFINE_AUTO( vr_render_scale, "1.0", 0, "eye image size relative to what SteamVR recommends (needs a new map load or vid_restart to change)" );
static CVAR_DEFINE_AUTO( vr_finish, "1", 0, "wait for the GPU after submitting the eye images (matches Valve's sample)" );
static CVAR_DEFINE_AUTO( vr_ipd_scale, "1.0", 0, "diagnostic: scale the distance between the eyes (0 = mono, 1 = real)" );
static CVAR_DEFINE_AUTO( vr_testscene, "0", 0, "diagnostic: 1 = a world-fixed wireframe room over the game, 2 = only that room, 3 = a pure SteamVR-only test room that bypasses the game completely" );
static CVAR_DEFINE_AUTO( vr_hand_pitch, "60", FCVAR_ARCHIVE, "tilt the controller's pointing direction: positive = down, negative = up (degrees). Adjust until the laser points where your hand naturally points" );
static CVAR_DEFINE_AUTO( vr_draw_axes, "0", FCVAR_ARCHIVE, "draw the small colored axes at each controller (debug visual)" );
static CVAR_DEFINE_AUTO( vr_draw_laser, "0", FCVAR_ARCHIVE, "draw the laser line and the red aim cross from your right hand (debug visual)" );
static CVAR_DEFINE_AUTO( vr_draw_hands, "1", FCVAR_ARCHIVE, "draw placeholder controllers and the laser pointer" );
static CVAR_DEFINE_AUTO( vr_hand_weapon, "1", FCVAR_ARCHIVE, "draw the weapon at your right hand instead of in front of your face" );
static CVAR_DEFINE_AUTO( vr_vm_grip_x, "13", FCVAR_ARCHIVE, "where the right hand holds the weapon model (model axes): forward" );
static CVAR_DEFINE_AUTO( vr_vm_grip_y, "-4", FCVAR_ARCHIVE, "where the right hand holds the weapon model: left (negative = right)" );
static CVAR_DEFINE_AUTO( vr_vm_grip_z, "-3", FCVAR_ARCHIVE, "where the right hand holds the weapon model: up" );
static CVAR_DEFINE_AUTO( vr_vm_flip_roll, "0", FCVAR_ARCHIVE, "set to 1 if the weapon is rolled the wrong way" );
static CVAR_DEFINE_AUTO( vr_vm_pitch, "0", FCVAR_ARCHIVE, "extra rotation of the weapon model: pitch degrees" );
static CVAR_DEFINE_AUTO( vr_vm_yaw, "0", FCVAR_ARCHIVE, "extra rotation of the weapon model: yaw degrees" );
static CVAR_DEFINE_AUTO( vr_vm_roll, "0", FCVAR_ARCHIVE, "extra rotation of the weapon model: roll degrees" );
static CVAR_DEFINE_AUTO( vr_aim_trace, "1", FCVAR_ARCHIVE, "1 = shots go to the exact point your hand ray hits, 0 = fixed distance (vr_aim_converge)" );
static CVAR_DEFINE_AUTO( vr_aim_converge, "96", 0, "only used when vr_aim_trace is 0: distance in units where the game's aim meets your hand's pointing direction" );
static CVAR_DEFINE_AUTO( vr_aim_debug, "0", 0, "print what the aim trace is doing about once a second" );
static CVAR_DEFINE_AUTO( vr_dual_hide_bones, "^l_", FCVAR_ARCHIVE, "parts of the left weapon of a dual wield attached to bones whose name starts with (^) or contains one of these are not drawn: its right arm, so the left arm is the one that holds it. Separate with +. vr_vm_dump_tex 2 lists the bones" );
static CVAR_DEFINE_AUTO( vr_vm_hide_bones, "^l_", FCVAR_ARCHIVE, "parts of the weapon model attached to bones whose name starts with (^) or contains one of these are not drawn (the left arm). Separate with +. vr_vm_dump_tex 2 lists the bones" );
static CVAR_DEFINE_AUTO( vr_static_models, "mobile+flashlight+flare+lantern+syringe+radio", 0, "weapon model names (part of the file name) whose animations never play, the model stays in one pose in your hand (the camera is not in the list: its click plays). Separate with +" );
static CVAR_DEFINE_AUTO( vr_melee_models, "fist+actions+axe+branch+nightstick+sledge+pickaxe+shovel+switchblade", 0, "weapon model names (part of the file name) that are swung by hand. Separate with +" );
static CVAR_DEFINE_AUTO( vr_omni_models, "flare+lantern", 0, "weapon model names that light up everything around your hand (flare, lantern). Separate with +" );
static CVAR_DEFINE_AUTO( vr_lhand, "1", FCVAR_ARCHIVE, "1 = a left hand is drawn at your left controller" );
static void VR_HandDebug_f( void );
static void VR_GlProbe_f( void );
static CVAR_DEFINE_AUTO( vr_lfist, "1", FCVAR_ARCHIVE, "1 = a free left hand that can throw a punch (the right hand holds nothing, a phone, a flare, a lantern) is the mirrored fist model. 0 = always the universal left hand" );
static CVAR_DEFINE_AUTO( vr_lfist_x, "0", FCVAR_ARCHIVE, "left fist: move it forward (units), on top of the mirrored hold of the right fist" );
static CVAR_DEFINE_AUTO( vr_lfist_y, "0", FCVAR_ARCHIVE, "left fist: move it to the left (units)" );
static CVAR_DEFINE_AUTO( vr_lfist_z, "0", FCVAR_ARCHIVE, "left fist: move it up (units)" );
static CVAR_DEFINE_AUTO( vr_lfist_pitch, "0", FCVAR_ARCHIVE, "left fist: extra pitch (degrees)" );
static CVAR_DEFINE_AUTO( vr_lfist_yaw, "0", FCVAR_ARCHIVE, "left fist: extra yaw (degrees)" );
static CVAR_DEFINE_AUTO( vr_lfist_roll, "0", FCVAR_ARCHIVE, "left fist: extra roll (degrees)" );
static CVAR_DEFINE_AUTO( vr_lfist_scale, "1", FCVAR_ARCHIVE, "left fist: size, as a multiple of the size of the right fist" );
static CVAR_DEFINE_AUTO( vr_lfist_cut, "-0.4", FCVAR_ARCHIVE, "left fist: move the arm cut (units, on top of the right fist's cut)" );
static CVAR_DEFINE_AUTO( vr_lhand_model, "models/weapons/switchblade/v_switchblade.mdl", 0, "weapon model whose left arm is used as the left hand" );
static CVAR_DEFINE_AUTO( vr_lhand_hide_bones, "^r_+grippity+blade", 0, "parts of the left hand model that are not drawn (the right arm and the weapon). Separate with +" );
static CVAR_DEFINE_AUTO( vr_lh_grip_x, "12", FCVAR_ARCHIVE, "left hand position on the controller: forward" );
static CVAR_DEFINE_AUTO( vr_lh_grip_y, "-6", FCVAR_ARCHIVE, "left hand position on the controller: left (negative = right)" );
static CVAR_DEFINE_AUTO( vr_lh_grip_z, "-3", FCVAR_ARCHIVE, "left hand position on the controller: up" );
static CVAR_DEFINE_AUTO( vr_lh_pitch, "0", FCVAR_ARCHIVE, "left hand rotation: pitch degrees" );
static CVAR_DEFINE_AUTO( vr_lh_yaw, "0", FCVAR_ARCHIVE, "left hand rotation: yaw degrees" );
static CVAR_DEFINE_AUTO( vr_lh_roll, "270", FCVAR_ARCHIVE, "left hand rotation: roll degrees" );
static CVAR_DEFINE_AUTO( vr_lh_flip_roll, "0", FCVAR_ARCHIVE, "set to 1 if the left hand is rolled the wrong way" );
static CVAR_DEFINE_AUTO( vr_lh_scale, "0.45", FCVAR_ARCHIVE, "size of the left hand" );
static CVAR_DEFINE_AUTO( vr_lh_arm_cut, "6.6", FCVAR_ARCHIVE, "where the left arm is cut off, in units behind the hand" );
static CVAR_DEFINE_AUTO( vr_lh_cut_pitch, "30", FCVAR_ARCHIVE, "tilt of the left arm cut: pitch degrees" );
static CVAR_DEFINE_AUTO( vr_lh_cut_yaw, "0", FCVAR_ARCHIVE, "tilt of the left arm cut: yaw degrees" );
static CVAR_DEFINE_AUTO( vr_vm_cut_pitch, "0", FCVAR_ARCHIVE, "tilt of the weapon hand's arm cut: pitch degrees (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_vm_cut_yaw, "0", FCVAR_ARCHIVE, "tilt of the weapon hand's arm cut: yaw degrees (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_phone_light, "1", FCVAR_ARCHIVE, "1 = a spotlight shines from the weapons listed in vr_light_models, where your hand points" );
static CVAR_DEFINE_AUTO( vr_light_models, "mobile+flashlight", 0, "weapon model names (part of the file name) that work as a flashlight. Separate with +" );
static CVAR_DEFINE_AUTO( vr_light_distance, "700", FCVAR_ARCHIVE, "how far the flashlight reaches, in units" );
static CVAR_DEFINE_AUTO( vr_dual, "1", FCVAR_ARCHIVE, "1 = a dual wielded weapon is shown in your left hand" );
static CVAR_DEFINE_AUTO( vr_dual_x, "0", FCVAR_ARCHIVE, "left hand weapon: extra grip offset, forward (added to the weapon's own numbers, mirrored)" );
static CVAR_DEFINE_AUTO( vr_dual_y, "0", FCVAR_ARCHIVE, "left hand weapon: extra grip offset, sideways" );
static CVAR_DEFINE_AUTO( vr_dual_z, "0", FCVAR_ARCHIVE, "left hand weapon: extra grip offset, up" );
static CVAR_DEFINE_AUTO( vr_dual_pitch, "0", FCVAR_ARCHIVE, "left hand weapon: extra pitch" );
static CVAR_DEFINE_AUTO( vr_dual_yaw, "0", FCVAR_ARCHIVE, "left hand weapon: extra yaw" );
static CVAR_DEFINE_AUTO( vr_dual_roll, "0", FCVAR_ARCHIVE, "left hand weapon: extra roll" );
static CVAR_DEFINE_AUTO( vr_dual_scale, "1", FCVAR_ARCHIVE, "left hand weapon: size multiplier on top of the weapon's own scale" );
static CVAR_DEFINE_AUTO( vr_muzzle_x, "0", FCVAR_ARCHIVE, "where the muzzle flash, shells and tracers start, moved along the weapon (saved per weapon)" );
static CVAR_DEFINE_AUTO( vr_muzzle_y, "0", FCVAR_ARCHIVE, "muzzle: sideways" );
static CVAR_DEFINE_AUTO( vr_muzzle_z, "0", FCVAR_ARCHIVE, "muzzle: up" );
static CVAR_DEFINE_AUTO( vr_dual_own, "1", FCVAR_ARCHIVE, "1 = hide the game's own picture of the left weapon in the dual wield (the one in front of your body) and show only the one on your hand" );
static CVAR_DEFINE_AUTO( vr_dual_debug, "0", 0, "1 = print once a second whether the left weapon of a dual wield was placed at your hand" );
static CVAR_DEFINE_AUTO( vr_dual_cut, "5", FCVAR_ARCHIVE, "where the arm of the left hand weapon is cut off, in units behind the hand (saved with vr_weapon_save_left)" );
static CVAR_DEFINE_AUTO( vr_dual_cut_nightstick, "16", FCVAR_ARCHIVE, "arm cut of a nightstick in the left hand, units behind the hand (the stick reaches far behind the grip). Tune live with vr_dual_cut, then vr_weapon_save_left" );
static CVAR_DEFINE_AUTO( vr_dual_cut_pitch, "0", FCVAR_ARCHIVE, "tilt of the left weapon's arm cut: pitch degrees (saved with vr_weapon_save_left)" );
static CVAR_DEFINE_AUTO( vr_dual_experimental, "0", FCVAR_ARCHIVE, "EXPERIMENTAL, still has bugs with the right hand while dual wielding. 1 = the left weapon of a dual wield is drawn by this renderer (so its arm can be cut at the wrist, its sleeve hidden and its bones hidden: the same code that draws the right hand). 0 = the game draws it itself, with a clip plane (vr_dual_plane) as the only way to cut the arm" );
static CVAR_DEFINE_AUTO( vr_dual_mirror, "-1", FCVAR_ARCHIVE, "mirroring of the left weapon when this renderer draws it: -1 = like the game decides, 0 = never, 1 = always (try the other value if a weapon is on the wrong side of the hand)" );
static CVAR_DEFINE_AUTO( vr_dual_plane, "1", FCVAR_ARCHIVE, "only when vr_dual_experimental is 0: cut the arm of the left weapon with a clip plane around the whole draw (vr_dual_cut, vr_dual_cut_pitch, vr_dual_cut_yaw)" );
static CVAR_DEFINE_AUTO( vr_dual_keep, "2.5", FCVAR_ARCHIVE, "how many units of the forearm of the left weapon stay in front of the cut at the wrist (the knitted cuff of the glove). 0 = cut right at the hand, larger = the cut moves back along the arm" );
static CVAR_DEFINE_AUTO( vr_dual_wrist, "0", FCVAR_ARCHIVE, "the arm of the left weapon of a dual wield is cut at the WRIST of its model (everything of the arm before the hand, and the whole sleeve, is not drawn): how many units of the forearm stay in front of the cut. 0 = cut right at the hand. -1 = off, the arm is cut by the plane of vr_dual_cut, vr_dual_cut_pitch and vr_dual_cut_yaw instead (the sleeve is hidden either way)" );
static CVAR_DEFINE_AUTO( vr_dual_cut_yaw, "0", FCVAR_ARCHIVE, "tilt of the left weapon's arm cut: yaw degrees (saved with vr_weapon_save_left)" );
static CVAR_DEFINE_AUTO( vr_ui_key, "1", FCVAR_ARCHIVE, "the window is the floating UI. If something of the game covers all of it with opaque black (it did while dual wielding), black counts as see-through. 0 = never, 1 = only when the window is covered, 2 = always" );
static CVAR_DEFINE_AUTO( vr_ui_key_boost, "1", FCVAR_ARCHIVE, "how solid the UI is drawn when the black cover is removed (1 = like on black, higher = brighter on the world)" );
static CVAR_DEFINE_AUTO( vr_ui_trace, "0", 0, "1 = print which 2D draw step turns the middle of the window into opaque black (to find what draws the black cover)" );
static CVAR_DEFINE_AUTO( vr_cut_end, "0", 0, "1 = the arm cut never lies behind the ragged end of the model's own arm, so the closed end is always complete (saved per weapon, on for the M16)" );
static CVAR_DEFINE_AUTO( vr_dual_cuff_cut, "1", FCVAR_ARCHIVE, "1 = the left arm of a dual wield is cut at the end of its glove cuff, fixed to the model (no skin, same in every animation). 0 = the old cut held at the controller" );
static CVAR_DEFINE_AUTO( vr_dual_cuff, "-1", FCVAR_ARCHIVE, "moves the cuff cut of the left arm of a dual wield, in model units: bigger = more arm, negative = into the hand" );
static CVAR_DEFINE_AUTO( vr_cut_follow, "0", FCVAR_ARCHIVE, "1 = the cut of the arm follows the wrist of the weapon model through its animations (shotgun slide, reloading); 0 = fixed to the controller" );
static CVAR_DEFINE_AUTO( vr_cut_bone, "r_wr", FCVAR_ARCHIVE, "wrist bone of the right hand's weapon model that the arm cut follows (part of the name, separated by +). vr_vm_dump_tex 2 lists the bones" );
static CVAR_DEFINE_AUTO( vr_lh_cut_bone, "l_wr", FCVAR_ARCHIVE, "wrist bone of the universal left hand that its arm cut follows" );
static CVAR_DEFINE_AUTO( vr_dual_muzzle, "10", FCVAR_ARCHIVE, "how far in front of the left hand the muzzle flash of a left gun is drawn (game units)" );
static CVAR_DEFINE_AUTO( vr_dual_clip_all, "0", FCVAR_ARCHIVE, "1 = everything of the left weapon behind the cut plane is cut, the weapon too. 0 = only the parts of its arm (the glove, the hand, the forearm) are cut, never the weapon" );
static CVAR_DEFINE_AUTO( vr_dual_follow, "1", FCVAR_ARCHIVE, "1 = the arm cut of the left weapon is the right hand's, mirrored. 0 = vr_dual_cut / _pitch / _yaw alone" );
static CVAR_DEFINE_AUTO( vr_dual_clip_tex, "", FCVAR_ARCHIVE, "extra texture name fragments of the left weapon's arm that are cut off behind the wrist (separate with +). vr_vm_dump_tex 1 lists the textures" );
static CVAR_DEFINE_AUTO( vr_dual_anim_hold, "idle+draw+holster+equip+deploy+reload+pull+hide+show+inspect+fidget+lean+sprint+walk+run", FCVAR_ARCHIVE, "animation names (part of the name, separated by +) that a gun on the left hand does NOT play" );
static CVAR_DEFINE_AUTO( vr_dual_anim_play, "shoot+fire+shot", FCVAR_ARCHIVE, "parts of the animation names of the left weapon that are allowed to play. Everything else (idle, draw, melee, reload...) holds the first idle pose" );
static CVAR_DEFINE_AUTO( vr_dual_builtin, "1", FCVAR_ARCHIVE, "1 = the left weapon of a dual wield is drawn by the engine's own studio renderer (it then turns with your hand). 0 = the game's renderer" );
static CVAR_DEFINE_AUTO( vr_hand_collide, "0", 0, "1 = the weapon in your hand is pushed back by walls instead of going through them" );
static CVAR_DEFINE_AUTO( vr_hand_reach, "18", FCVAR_ARCHIVE, "how far in front of the hand the weapon counts as touching a wall (units)" );
static CVAR_DEFINE_AUTO( vr_anim_play, "shoot+fire+reload+shot", FCVAR_ARCHIVE, "animations of a weapon that play (part of the animation name, separated by +). All others hold the idle pose. A weapon can have its own choice (vr_anim_toggle, saved with vr_weapon_save)" );
static CVAR_DEFINE_AUTO( vr_anim_mask, "0", 0, "animations that play for this weapon, as a number (bit per animation number). 0 = decided by the names in vr_anim_play" );
static CVAR_DEFINE_AUTO( vr_empty_hand_seq, "8", FCVAR_ARCHIVE, "animation of the empty fist model (v_actions.mdl) that is shown when your hand is empty. -1 = whatever the game plays" );
static CVAR_DEFINE_AUTO( vr_empty_hand_frame, "0", FCVAR_ARCHIVE, "frame of that animation" );
static CVAR_DEFINE_AUTO( vr_vm_lock_seq, "-1", 0, "testing: show this animation sequence of the weapon model (-1 = normal). vr_vm_seqlist lists them" );
static CVAR_DEFINE_AUTO( vr_vm_lock_frame, "0", 0, "testing: frame of that sequence to hold" );
static CVAR_DEFINE_AUTO( vr_melee_freeze, "1", FCVAR_ARCHIVE, "1 = melee weapons hold their first animation frame, so only your real arm swings" );
static CVAR_DEFINE_AUTO( vr_vm_scale, "0.5", FCVAR_ARCHIVE, "size of the weapon model in your hand (1.0 = original)" );
static CVAR_DEFINE_AUTO( vr_vm_hide_tex, "sleeve", FCVAR_ARCHIVE, "texture name fragments of weapon model parts to hide completely. Separate with + (a comma does not work in the console)" );
static CVAR_DEFINE_AUTO( vr_vm_clip_tex, "glove+hand+fingers+tex1+tex2", FCVAR_ARCHIVE, "texture name fragments of weapon model parts (the arm) that are cut off behind the wrist. Separate with +" );
static CVAR_DEFINE_AUTO( vr_vm_arm_cut, "2", FCVAR_ARCHIVE, "where the arm is cut off, in units behind your hand (bigger = more arm visible)" );
static CVAR_DEFINE_AUTO( vr_vm_dump_tex, "0", 0, "1 = print the texture name of every weapon mesh once" );
static qboolean vr_dump_done;
static CVAR_DEFINE_AUTO( vr_debug, "0", 0, "print VR diagnostics about once a second" );

// diagnostic: how much the game moves the camera by itself (view sway, kicks, smoothing) over one second
static float vr_cam_min[6], vr_cam_max[6];
static qboolean vr_cam_have;

typedef struct
{
	qboolean	valid;
	vec3_t		pos, fwd, left, up;
	float		origin_t[3], dir_t[3];
} vr_hand_t;

static struct
{
	pfnVR_GetGenericInterface	get_interface;
	qboolean	initialized;
	qboolean	failed;
	qboolean	frame_done;	// one stereo frame per engine frame
	qboolean	have_ref;
	qboolean	in_eye_pass;

	void		*lib;
	struct VR_IVRSystem_FnTable	*system;
	struct VR_IVRCompositor_FnTable	*compositor;

	TrackedDevicePose_t	poses[VR_MAX_DEVICES];

	float		raw_up[2], raw_down[2];	// the headset's true up and down tangents, whatever vr_flip_vfov says
	float		tan_frustum[2][4];	// per eye: left, right, up, down (tangents, left/down negative)
	float		eye_offset[2][3];	// eye position in head space, meters (OpenVR axes)
	float		eye_rot[2][3][3];	// eye orientation relative to the head (identity on most headsets)
	float		eye_rot_deg[2];	// how far each eye is rotated from the head, degrees (diagnostic)
	int		dbg_viewport[2][4];
	uint32_t	rec_w, rec_h;
	int		err_prints;

	vec3_t		ref_pos;	// head position when recentered (game axes, units)
	float		ref_head_ovr[3];	// head position when recentered (OpenVR axes, meters)
	int		debug_frames;
	int		aim_debug_frames;
	float		ref_yaw;	// head yaw when recentered (degrees)

	vec3_t		head_pos;	// current head position, OpenVR axes, meters
	qboolean	crouching;	// physically crouching (with hysteresis)
	float		ceil_push;	// units the rig is pushed down so the head is not above a ceiling (a vent)
	float		crouch_comp;	// units added to the eye height so the game's own crouch is not counted twice
	vec3_t		head_game;	// current head position in the game world, units
	float		head_game_yaw;	// current head yaw in the game world, degrees
	vec3_t		axis_fwd, axis_left, axis_up;	// current head basis in game axes (unrotated)

	float		cur_frustum[4];
	float		sym_tan_x, sym_tan_y;
	float		eye_bounds[2][4];	// what part of the (centred) picture the lens needs: uMin, uMax, vMin, vMax

	vec3_t		game_origin;	// game eye position of the current frame
	vec3_t		test_origin;	// where the diagnostic room is anchored
	qboolean	test_anchored;

	GLuint		tex[2];
	int		tex_w, tex_h;

	qboolean	use_fbo;	// eyes are rendered into their own buffers (otherwise: copied out of the window)
	qboolean	fbo_failed;
	qboolean	have_buffers;
	GLuint		eye_fbo[2], eye_tex[2], eye_depth[2];
	int		vm_asked, vm_applied;
	int		eye_w, eye_h;
	int		cur_eye;

	// controllers in game space, plus the pointing ray in tracking space (for the UI laser)
	vr_hand_t hand[2];		// 0 = left, 1 = right

	qboolean	ui_hit;
	float		ui_dist;	// meters
} vr;

static void VR_EnsureEyeTargets( void );
static void VR_UpdateWeaponProfile( void );
static void VR_WeaponReset_f( void );
static void VR_VMInfo_f( void );
static void VR_GLInfo_f( void );
static void VR_Ents_f( void );
static void VR_WeaponSave_f( void );
static void VR_WeaponSaveLeft_f( void );
static void VR_Slots_f( void );
static void VR_Center_f( void );
static void VR_HideCrosshair( void );

/*
=================
OpenVR (x right, y up, -z forward, meters)  ->  game (x forward, y left, z up)
=================
*/
static void VR_ConvDir( const float *v, vec3_t out )
{
	out[0] = -v[2];
	out[1] = -v[0];
	out[2] =  v[1];
}

static void VR_ConvPos( const float *v, vec3_t out )
{
	VR_ConvDir( v, out );
	VectorScale( out, vr_worldscale.value, out );
}

static void VR_RotateZ( const vec3_t in, float degrees, vec3_t out )
{
	float s = sin( DEG2RAD( degrees ));
	float c = cos( DEG2RAD( degrees ));
	float x = in[0] * c - in[1] * s;
	float y = in[0] * s + in[1] * c;

	out[0] = x;
	out[1] = y;
	out[2] = in[2];
}

static void VR_Fail( const char *msg, int code )
{
	vr.failed = true;
	gEngfuncs.Con_Printf( S_ERROR "VR: %s (code %d). Falling back to normal rendering.\n", msg, code );
}

static void VR_Recenter_f( void )
{
	vr.have_ref = false; // taken again from the next pose
	gEngfuncs.Con_Printf( "VR: recentering on next frame\n" );
}

static void VR_SkyInfo_f( void );
static void VR_ViewEnts_f( void );

static void VR_VisualsOff_f( void )
{
	gEngfuncs.Cvar_SetValue( "vr_draw_axes", 0.0f );
	gEngfuncs.Cvar_SetValue( "vr_draw_laser", 0.0f );
	gEngfuncs.Con_Printf( "VR: controller debug visuals are off (vr_visuals_on brings them back)\n" );
}

static void VR_VisualsOn_f( void )
{
	gEngfuncs.Cvar_SetValue( "vr_draw_axes", 1.0f );
	gEngfuncs.Cvar_SetValue( "vr_draw_laser", 1.0f );
	gEngfuncs.Con_Printf( "VR: controller debug visuals are on\n" );
}

static void VR_CaptureTuneDefaults( void );

void VR_InitCvars( void )
{
	VR_WaterInit();

	// before anything is registered the cvars still hold the defaults from this file, not what an old config saved
	VR_CaptureTuneDefaults();

	gEngfuncs.Cvar_RegisterVariable( &vr_enable );
	gEngfuncs.Cvar_RegisterVariable( &vr_worldscale );
	gEngfuncs.Cvar_RegisterVariable( &vr_flip_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_positional );
	gEngfuncs.Cvar_RegisterVariable( &vr_fov_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_flip_vfov );
	gEngfuncs.Cvar_RegisterVariable( &vr_sym_proj );
	gEngfuncs.Cvar_RegisterVariable( &vr_debug );
	gEngfuncs.Cvar_RegisterVariable( &vr_hand_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_draw_hands );
	gEngfuncs.Cvar_RegisterVariable( &vr_draw_axes );
	gEngfuncs.Cvar_RegisterVariable( &vr_draw_laser );
	gEngfuncs.Cmd_AddCommand( "vr_visuals_off", VR_VisualsOff_f, "hide all the controller debug visuals (axes, laser, aim cross) for a clean, immersive view" );
	gEngfuncs.Cmd_AddCommand( "vr_visuals_on", VR_VisualsOn_f, "show the controller debug visuals again" );
	gEngfuncs.Cvar_RegisterVariable( &vr_hand_weapon );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_grip_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_grip_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_grip_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_flip_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_aim_converge );
	gEngfuncs.Cvar_RegisterVariable( &vr_aim_debug );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_hide_bones );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_hide_bones );
	gEngfuncs.Cvar_RegisterVariable( &vr_melee_models );
	gEngfuncs.Cvar_RegisterVariable( &vr_static_models );
	gEngfuncs.Cvar_RegisterVariable( &vr_melee_freeze );
	gEngfuncs.Cvar_RegisterVariable( &vr_muzzle_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_muzzle_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_muzzle_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_hand_collide );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_builtin );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_cut );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_cut_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_cut_nightstick );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_cut_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_wrist );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_keep );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_experimental );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_mirror );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_plane );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_anim_play );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_anim_hold );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_debug );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_clip_tex );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_clip_all );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_follow );
	gEngfuncs.Cvar_RegisterVariable( &vr_cut_follow );
	gEngfuncs.Cvar_RegisterVariable( &vr_cut_end );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_cuff_cut );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_cuff );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_key );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_key_boost );
	gEngfuncs.Cvar_RegisterVariable( &vr_ui_trace );
	gEngfuncs.Cvar_RegisterVariable( &vr_cut_bone );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_cut_bone );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_muzzle );
	gEngfuncs.Cvar_RegisterVariable( &vr_dual_own );
	gEngfuncs.Cvar_RegisterVariable( &vr_hand_reach );
	gEngfuncs.Cvar_RegisterVariable( &vr_anim_play );
	gEngfuncs.Cvar_RegisterVariable( &vr_anim_mask );
	gEngfuncs.Cvar_RegisterVariable( &vr_empty_hand_seq );
	VR_StudioCmds();
	gEngfuncs.Cvar_RegisterVariable( &vr_empty_hand_frame );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_lock_seq );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_lock_frame );
	gEngfuncs.Cmd_AddCommand( "vr_vm_seqlist", VR_DumpSequences, "list the animation sequences of the weapon you hold" );
	gEngfuncs.Cvar_RegisterVariable( &vr_phone_light );
	gEngfuncs.Cvar_RegisterVariable( &vr_omni_models );
	gEngfuncs.Cvar_RegisterVariable( &vr_lhand );
	gEngfuncs.Cvar_RegisterVariable( &vr_lfist );
	gEngfuncs.Cmd_AddCommand( "vr_glprobe", VR_GlProbe_f, "write down the GL viewport, scissor and projection at the stages of one world pass (send me the lines)" );
	gEngfuncs.Cmd_AddCommand( "vr_hand_debug", VR_HandDebug_f, "count for 2 seconds what is drawn at the left hand (send me the line while the extra hand is there)" );
	gEngfuncs.Cvar_RegisterVariable( &vr_lfist_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_lfist_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_lfist_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_lfist_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_lfist_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_lfist_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_lfist_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_lfist_cut );
	gEngfuncs.Cvar_RegisterVariable( &vr_lhand_model );
	gEngfuncs.Cvar_RegisterVariable( &vr_lhand_hide_bones );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_grip_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_grip_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_grip_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_flip_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_arm_cut );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_cut_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_lh_cut_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_cut_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_cut_yaw );
	gEngfuncs.Cmd_AddCommand( "vr_vm_ents", VR_ViewEnts_f, "hold a weapon that is not part of your body (branch, camera) and run this: lists the models near your hand" );
	gEngfuncs.Cmd_AddCommand( "vr_skyinfo", VR_SkyInfo_f, "print the sky the map asks for and any sky model entities, to work out how the map draws its sky" );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_models );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_distance );
	gEngfuncs.Cvar_RegisterVariable( &vr_aim_trace );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_testscene );
	gEngfuncs.Cvar_RegisterVariable( &vr_crouch_height );
	gEngfuncs.Cvar_RegisterVariable( &vr_crouch_comp );
	gEngfuncs.Cvar_RegisterVariable( &vr_crouch_follow );
	gEngfuncs.Cvar_RegisterVariable( &vr_grip_arm_cut );
	gEngfuncs.Cvar_RegisterVariable( &vr_grip_arm_cut_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_grip_arm_cut_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_grip_cut );
	gEngfuncs.Cvar_RegisterVariable( &vr_grip_cut_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_grip_cut_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_clip );
	gEngfuncs.Cvar_RegisterVariable( &vr_ceiling );
	gEngfuncs.Cvar_RegisterVariable( &vr_ceiling_gap );
	gEngfuncs.Cvar_RegisterVariable( &vr_crouch_full );
	gEngfuncs.Cvar_RegisterVariable( &vr_hide_crosshair );
	gEngfuncs.Cvar_RegisterVariable( &vr_sky_dome );
	gEngfuncs.Cvar_RegisterVariable( &vr_roomscale );
	gEngfuncs.Cvar_RegisterVariable( &vr_room_deadzone );
	gEngfuncs.Cvar_RegisterVariable( &vr_hide_models );
	gEngfuncs.Cvar_RegisterVariable( &vr_hide_renderfx );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_line );
	gEngfuncs.Cvar_RegisterVariable( &vr_anim_still );
	gEngfuncs.Cvar_RegisterVariable( &vr_anim_end );
	gEngfuncs.Cvar_RegisterVariable( &vr_empty_hand );
	gEngfuncs.Cvar_RegisterVariable( &vr_room_maxlag );
	gEngfuncs.Cvar_RegisterVariable( &vr_eye_flush );
	gEngfuncs.Cvar_RegisterVariable( &vr_aim_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_aim_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_models );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_fov );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_follow );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_bone );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_debug );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_cam );
	gEngfuncs.Cvar_RegisterVariable( &vr_scope_range );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_light_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_mirror );
	gEngfuncs.Cvar_RegisterVariable( &vr_mirror_models );
	gEngfuncs.Cvar_RegisterVariable( &vr_eye_prepass );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_rot_local );
	gEngfuncs.Cvar_RegisterVariable( &vr_nofreeze_models );
	gEngfuncs.Cvar_RegisterVariable( &vr_physical_crouch );
	gEngfuncs.Cvar_RegisterVariable( &vr_finish );
	gEngfuncs.Cvar_RegisterVariable( &vr_res_boost );
	gEngfuncs.Cvar_RegisterVariable( &vr_res_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_render_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_use_fbo );
	gEngfuncs.Cvar_RegisterVariable( &vr_ipd_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_hide_tex );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_clip_tex );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_arm_cut );
	gEngfuncs.Cvar_RegisterVariable( &vr_vm_dump_tex );
	VR_CofInitCvars();
	VR_InputInitCvars();
	VR_ReloadInitCvars();
	VR_HolsterInitCvars();
	VR_MeleeInitCvars();
	VR_UIInitCvars();
	gEngfuncs.Cmd_AddCommand( "vr_vm_center", VR_Center_f, "put the middle of the weapon in your hand. vr_vm_center <size> also sizes it (size = length in units)" );
	gEngfuncs.Cmd_AddCommand( "vr_vm_info", VR_VMInfo_f, "print what the game says about the weapon model in hand (scale, size, auto-fit) - for weapons that look wrong" );
	gEngfuncs.Cmd_AddCommand( "vr_dual_cut_adjust", VR_DualCutAdjust_f, "change vr_dual_cut by a number (used when a left weapon is loaded)" );
	gEngfuncs.Cmd_AddCommand( "vr_ui_probe", VR_UIProbe_f, "while the UI is black: print what the window holds and the GL state" );
	gEngfuncs.Cmd_AddCommand( "vr_slots", VR_Slots_f, "print what the game says is in the three hotkey slots, and whether the logo file exists" );
	gEngfuncs.Cmd_AddCommand( "vr_ents", VR_Ents_f, "list the things drawn in this scene (model, render fx, distance, size). \"vr_ents all\" lists everything" );
	gEngfuncs.Cmd_AddCommand( "vr_gl_info", VR_GLInfo_f, "print which OpenGL driver / opengl32.dll the game is using" );
	gEngfuncs.Cmd_AddCommand( "vr_weapon_reset", VR_WeaponReset_f, "put the weapon in hand back to the default position/size and overwrite its saved file" );
	gEngfuncs.Cmd_AddCommand( "vr_weapon_save_left", VR_WeaponSaveLeft_f, "save the left hand position of the weapon you dual wield on the left (vr_dual_x/y/z/pitch/yaw/roll/scale)" );
	gEngfuncs.Cmd_AddCommand( "vr_weapon_save", VR_WeaponSave_f, "save the current weapon position/size settings for the weapon you are holding" );
	gEngfuncs.Cmd_AddCommand( "vr_recenter", VR_Recenter_f, "recenter the VR view on the current head position and direction" );
}

static void VR_Init( void )
{
	pfnVR_InitInternal initInternal;
	pfnVR_GetGenericInterface getInterface;
	pfnVR_IsHmdPresent isHmdPresent;
	int err = VR_INIT_NONE;
	int eye;

	vr.lib = gEngfuncs.COM_LoadLibrary( "openvr_api.dll", false, true );

	if( !vr.lib )
	{
		VR_Fail( "can't load openvr_api.dll (copy the 32-bit one from SteamVR\\bin\\win32 next to xash3d.exe)", 0 );
		return;
	}

	initInternal = (pfnVR_InitInternal)gEngfuncs.COM_GetProcAddress( vr.lib, "VR_InitInternal" );
	getInterface = (pfnVR_GetGenericInterface)gEngfuncs.COM_GetProcAddress( vr.lib, "VR_GetGenericInterface" );
	isHmdPresent = (pfnVR_IsHmdPresent)gEngfuncs.COM_GetProcAddress( vr.lib, "VR_IsHmdPresent" );

	vr.get_interface = getInterface;

	if( !initInternal || !getInterface )
	{
		VR_Fail( "openvr_api.dll is missing expected exports", 0 );
		return;
	}

	if( isHmdPresent && !isHmdPresent( ))
	{
		VR_Fail( "no headset detected (start SteamVR and connect your headset first)", 0 );
		return;
	}

	initInternal( &err, VR_APP_SCENE );

	if( err != VR_INIT_NONE )
	{
		VR_Fail( "VR_InitInternal failed", (int)err );
		return;
	}

	vr.system = (struct VR_IVRSystem_FnTable *)getInterface( VR_SYSTEM_INTERFACE, &err );

	if( !vr.system || err != VR_INIT_NONE )
	{
		VR_Fail( "can't get IVRSystem", (int)err );
		return;
	}

	vr.compositor = (struct VR_IVRCompositor_FnTable *)getInterface( VR_COMPOSITOR_INTERFACE, &err );

	if( !vr.compositor || err != VR_INIT_NONE )
	{
		VR_Fail( "can't get IVRCompositor", (int)err );
		return;
	}

	vr.compositor->SetTrackingSpace( VR_TRACKING_STANDING );

	for( eye = 0; eye < 2; eye++ )
	{
		float l, r, t, b;
		HmdMatrix34_t e;

		// raw projection: left/top are negative. top is negative = UP in OpenVR, so flip it
		vr.system->GetProjectionRaw( eye, &l, &r, &t, &b );
		vr.tan_frustum[eye][0] = l;
		vr.tan_frustum[eye][1] = r;
		vr.tan_frustum[eye][2] = vr_flip_vfov.value ? b : -t;
		vr.tan_frustum[eye][3] = vr_flip_vfov.value ? t : -b;
		vr.raw_up[eye] = -t;
		vr.raw_down[eye] = -b;

		e = vr.system->GetEyeToHeadTransform( eye );
		vr.eye_offset[eye][0] = e.m[0][3];
		vr.eye_offset[eye][1] = e.m[1][3];
		vr.eye_offset[eye][2] = e.m[2][3];
	}

	vr.initialized = true;

	// the game's view bobbing moves the camera, which is nauseating when the camera is your head
	gEngfuncs.Cvar_SetValue( "cl_bob", 0.0f );
	gEngfuncs.Con_Printf( "VR: SteamVR initialized. Eye FOV tangents L: %.2f %.2f %.2f %.2f\n",
		vr.tan_frustum[0][0], vr.tan_frustum[0][1], vr.tan_frustum[0][2], vr.tan_frustum[0][3] );
}

// A frame without a 3D picture (the intro videos, the Xash menu, loading): start SteamVR now if it is not running yet, so the
// floating panel with the window can be shown, and keep the headset's poses coming. Returns true for such a frame.
qboolean VR_NoScenePrepare( void )
{
	static qboolean early_tried;

	if( !vr_enable.value )
		return false;

	// one try only. If SteamVR is not up yet this must not give VR up for good: the start at the first map tries again
	if( !vr.initialized && !vr.failed && !early_tried )
	{
		early_tried = true;
		VR_Init();

		if( !vr.initialized )
			vr.failed = false;
	}

	if( !vr.initialized || vr.frame_done )
		return false;

	vr.compositor->WaitGetPoses( vr.poses, VR_MAX_DEVICES, NULL, 0 );
	return true;
}

void VR_NewFrame( void )
{
	vr.frame_done = false;
}

/*
=================
SteamVR can change the field of view and the eye transform while running (IPD changes, render
resolution changes, headset finishing its start-up). Valve's sample re-reads them every frame, so do we.
=================
*/
static void VR_UpdateEyeParams( void )
{
	int eye, i, j;

	for( eye = 0; eye < 2; eye++ )
	{
		float l, r, t, b, trace;
		HmdMatrix34_t e;

		vr.system->GetProjectionRaw( eye, &l, &r, &t, &b );
		vr.tan_frustum[eye][0] = l;
		vr.tan_frustum[eye][1] = r;
		vr.tan_frustum[eye][2] = vr_flip_vfov.value ? b : -t;
		vr.tan_frustum[eye][3] = vr_flip_vfov.value ? t : -b;
		vr.raw_up[eye] = -t;
		vr.raw_down[eye] = -b;

		e = vr.system->GetEyeToHeadTransform( eye );

		for( i = 0; i < 3; i++ )
		{
			vr.eye_offset[eye][i] = e.m[i][3];

			for( j = 0; j < 3; j++ )
				vr.eye_rot[eye][i][j] = e.m[i][j];
		}

		trace = e.m[0][0] + e.m[1][1] + e.m[2][2];
		trace = bound( -1.0f, ( trace - 1.0f ) * 0.5f, 1.0f );
		vr.eye_rot_deg[eye] = RAD2DEG( acos( trace ));
	}
}

/*
=================
Ceiling: the character's body is where the game says it is, the head is where yours is. In a low space (a vent you crouched
into) a head higher than the body would be above the ceiling and see the whole world from outside. Look up from the head: if
there is a ceiling closer than the head, the whole rig is pushed down so the head stays under it.
=================
*/
static void VR_CeilingPush( const ref_viewpass_t *game )
{
	vec3_t hp, st, end;
	float d = game->viewangles[YAW] - vr.ref_yaw, orgz, headz, cap;
	pmtrace_t tr;

	vr.ceil_push = 0.0f;

	if( !vr_ceiling.value || !vr.have_ref )
		return;

	orgz = gEngfuncs.pfnGetCvarFloat( "vr_in_org_z" );

	if( orgz == 0.0f )
		return;

	VR_ConvPos( vr.head_pos, hp );
	VectorSubtract( hp, vr.ref_pos, hp );
	hp[2] += vr.crouch_comp;
	VR_RotateZ( hp, d, hp );

	// first straight above the body (always inside the hull, so the trace never starts in a wall), then above the head
	// (it may lean out of a vent). 1 = PM_STUDIO_IGNORE: the world and brush objects (vent covers, boards), not props
	VectorSet( st, game->vieworigin[0], game->vieworigin[1], orgz );
	VectorSet( end, st[0], st[1], orgz + 160.0f );
	tr = gEngfuncs.CL_TraceLine( st, end, 1 );

	if( tr.startsolid || tr.fraction >= 1.0f )
	{
		st[0] = game->vieworigin[0] + hp[0];
		st[1] = game->vieworigin[1] + hp[1];
		VectorSet( end, st[0], st[1], orgz + 160.0f );
		tr = gEngfuncs.CL_TraceLine( st, end, 1 );

		if( tr.startsolid || tr.fraction >= 1.0f )
			return;
	}

	cap = tr.endpos[2] - vr_ceiling_gap.value;
	headz = game->vieworigin[2] + hp[2];

	if( headz > cap )
		vr.ceil_push = cap - headz;
}

/*
=================
Controllers: where they are in the game world (same mapping as the eyes), and where they point.
=================
*/
static vr_hand_t vr_real_right;	// the right controller itself (vr.hand[1] is where the weapon's hand is)

static void VR_UpdateHands( const ref_viewpass_t *game )
{
	float d = game->viewangles[YAW] - vr.ref_yaw;
	float th = DEG2RAD( vr_hand_pitch.value ), c = cos( th ), s = sin( th );
	int h, i;

	VR_CeilingPush( game );

	{
		vec3_t hp, hf;

		VR_ConvPos( vr.head_pos, hp );
		VectorSubtract( hp, vr.ref_pos, hp );
		hp[2] += vr.crouch_comp + vr.ceil_push;
		VR_RotateZ( hp, d, hp );
		VectorAdd( game->vieworigin, hp, vr.head_game );
		VR_RotateZ( vr.axis_fwd, d, hf );
		vr.head_game_yaw = RAD2DEG( atan2( hf[1], hf[0] ));
	}

	for( h = 0; h < 2; h++ )
	{
		uint32_t dev = VR_InputGetDevice( h );
		const HmdMatrix34_t *m;
		float p[3], R[3], U[3], F[3], F2[3], U2[3], negR[3];
		vec3_t tmp;

		vr.hand[h].valid = false;

		if( dev >= VR_MAX_DEVICES || !vr.poses[dev].bPoseIsValid )
			continue;

		m = &vr.poses[dev].mDeviceToAbsoluteTracking;
		p[0] = m->m[0][3]; p[1] = m->m[1][3]; p[2] = m->m[2][3];
		R[0] = m->m[0][0]; R[1] = m->m[1][0]; R[2] = m->m[2][0];
		U[0] = m->m[0][1]; U[1] = m->m[1][1]; U[2] = m->m[2][1];
		F[0] = -m->m[0][2]; F[1] = -m->m[1][2]; F[2] = -m->m[2][2];

		// tilt the pointing direction about the controller's own right axis
		for( i = 0; i < 3; i++ )
		{
			F2[i] = c * F[i] - s * U[i];
			U2[i] = c * U[i] + s * F[i];
			negR[i] = -R[i];
			vr.hand[h].origin_t[i] = p[i];
			vr.hand[h].dir_t[i] = F2[i];
		}

		VR_ConvPos( p, tmp );
		VectorSubtract( tmp, vr.ref_pos, tmp );
		tmp[2] += vr.crouch_comp + vr.ceil_push;
		VR_RotateZ( tmp, d, tmp );
		VectorAdd( game->vieworigin, tmp, vr.hand[h].pos );

		VR_ConvDir( F2, tmp );
		VR_RotateZ( tmp, d, vr.hand[h].fwd );
		VR_ConvDir( negR, tmp );
		VR_RotateZ( tmp, d, vr.hand[h].left );
		VR_ConvDir( U2, tmp );
		VR_RotateZ( tmp, d, vr.hand[h].up );

		vr.hand[h].valid = true;
	}
}

static vec3_t vr_aim_target;
static qboolean vr_aim_hit;	// the hand ray hit something, vr_aim_target is that point
static qboolean vr_vm_camera;	// the digital camera: its "shoot" animation (the click) always plays
static qboolean vr_vm_omni, vr_vm_flare;	// flare or lantern in hand
static qboolean vr_vm_fists, vr_vm_oneh;	// nothing in the right hand (fists), or a one handed item: the left hand can punch
static qboolean vr_vm_nofreeze;	// never held in the idle pose, whatever the lists say (camera, branch)
static qboolean vr_vm_static;	// the weapon in hand never animates (phone, syringe)
static qboolean vr_vm_light;	// the weapon in hand is a flashlight (the phone)
static qboolean vr_vm_melee;	// the weapon in hand is swung by hand
static qboolean vr_vm_scope;	// the weapon in hand has a scope
static char vr_tune_model[64];
static qboolean vr_vm_mirror_auto;
static qboolean vr_pose_axes_ok;	// the weapon can be drawn straight from its axes (no flip_roll)
// axes of the weapon in hand, from the last pose
static qboolean vr_pose_valid;
static vec3_t vr_pose_f, vr_pose_l, vr_pose_u;
static vec3_t vr_pose_org;	// the weapon origin of that pose
static qboolean vr_dump_bones_done;
static char vr_dump_bones_model[4][64];
static int vr_dump_bones_n;
static int vr_dbg_ent = -1;
static vec3_t vr_dbg_normal;	// the surface normal of the last VR_TraceRay hit
static float vr_dbg_fraction;
static qboolean vr_dbg_solid;

#ifndef PM_STUDIO_BOX
#define PM_STUDIO_BOX	0x00000002
#endif

// pitch and yaw (relative to base_yaw) that look from one point to another
static void VR_AimAngles( const vec3_t from, const vec3_t to, float base_yaw, float *pitch, float *yaw )
{
	vec3_t d;
	float xy;

	VectorSubtract( to, from, d );
	xy = sqrt( d[0] * d[0] + d[1] * d[1] );
	*pitch = RAD2DEG( atan2( -d[2], xy ));
	*yaw = RAD2DEG( atan2( d[1], d[0] )) - base_yaw;

	while( *yaw > 180.0f ) *yaw -= 360.0f;
	while( *yaw < -180.0f ) *yaw += 360.0f;
}

// where does a ray from start along dir hit the world, up to dist? out is the hit point, or the end of the ray
static qboolean VR_TraceRay( const vec3_t start, const vec3_t dir, float dist, const vec3_t eye, vec3_t out )
{
	pmtrace_t hit;
	vec3_t end, to_hit;

	VectorMA( start, dist, dir, end );
	hit = gEngfuncs.CL_TraceLine( (float *)start, end, PM_STUDIO_BOX );

	vr_dbg_ent = hit.ent;
	vr_dbg_fraction = hit.fraction;
	vr_dbg_solid = hit.startsolid;
	VectorCopy( hit.plane.normal, vr_dbg_normal );

	VectorCopy( end, out );

	if( hit.startsolid || hit.fraction >= 1.0f )
		return false;

	// a hit right at the eye would make the aim jump around
	VectorSubtract( hit.endpos, eye, to_hit );

	if( DotProduct( to_hit, to_hit ) < 16.0f * 16.0f )
		return false;

	VectorCopy( hit.endpos, out );
	return true;
}

// the game aims, uses and shoots along angles we send it. The server fires from the player's own eye,
// so work out the angles from there to the point the hand ray hits (or far along the ray if it hits nothing).
// Also: how fast the hand swings and where, for melee.
static qboolean VR_TwoHandBasis( vec3_t f, vec3_t l, vec3_t u );

// the game's crosshair has no place in VR: the laser and the red cross are the aim
static void VR_HideCrosshair( void )
{
	static const char *names[] = { "crosshair", "cl_crosshair", "hud_crosshair" };
	int i;

	if( !vr_hide_crosshair.value )
		return;

	for( i = 0; i < 3; i++ )
	{
		cvar_t *cv = gEngfuncs.pfnGetCvarPointer( names[i] );

		if( cv && cv->value != 0.0f )
			gEngfuncs.Cvar_SetValue( names[i], 0.0f );
	}
}

static void VR_RotateAxis( vec3_t v, const vec3_t axis, float degrees );
static void VR_PublishDual( const ref_viewpass_t *game );

// How fast a hand moves (m/s, relative to the head, from the controller's own velocity: no smoothing, so a swing is seen
// at once). Used for the sounds and the pistol whip checks; what a weapon hits is decided by its collider (gl_vr_melee.c)
static float VR_HandSpeed( int hand )
{
	uint32_t dev = VR_InputGetDevice( hand );

	if( !vr.hand[hand].valid || dev >= VR_MAX_DEVICES || !vr.poses[dev].bPoseIsValid )
		return 0.0f;

	{
		const float *hv = vr.poses[dev].vVelocity.v;
		const float *kv = vr.poses[VR_HMD_INDEX].vVelocity.v;
		float rel[3] = { hv[0] - kv[0], hv[1] - kv[1], hv[2] - kv[2] };

		return sqrt( rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2] );
	}
}

static vec3_t vr_game_origin;
static qboolean vr_game_origin_ok;

// What may be drawn is decided from several places at once, not from one: the eye being drawn, the middle of your head
// and the game's own view point. In roomscale (or when you crouch, or lean over a low wall) these can sit in different
// leaves of the map, and a surface that is only visible from one of them used to be skipped: textures that vanish in
// one eye, parts of the world that disappear at random. The renderer merges the visibility of all of them
int VR_GetPvsOrigins( vec3_t out[3] )
{
	if( !vr.in_eye_pass )
		return 0;

	VectorCopy( vr.head_game, out[0] );

	if( vr_game_origin_ok )
	{
		VectorCopy( vr_game_origin, out[1] );
		return 2;
	}

	return 1;
}

static void VR_PublishAim( const ref_viewpass_t *game )
{
	VectorCopy( game->vieworigin, vr_game_origin );
	vr_game_origin_ok = true;

	float d = game->viewangles[YAW] - vr.ref_yaw;
	vec3_t eye, target, tmp, swing_dir, swing_target, aimdir;
	float pitch, yaw, speed = 0.0f;
	uint32_t dev;

	vr_aim_hit = false;

	if( !vr.hand[1].valid )
	{
		gEngfuncs.Cvar_SetValue( "vr_in_hand_valid", 0.0f );
		gEngfuncs.Cvar_SetValue( "vr_in_hand_speed", 0.0f );
		return;
	}

	VectorCopy( game->vieworigin, eye );

	{
		vec3_t tf, tl, tu;

		if( !VR_TwoHandBasis( tf, tl, tu ))
		{
			VectorCopy( vr.hand[1].fwd, tf );
			VectorCopy( vr.hand[1].left, tl );
			VectorCopy( vr.hand[1].up, tu );
		}

		// vr_aim_pitch / vr_aim_yaw: where the weapon really shoots, when the way you hold it differs from the way it points
		VR_RotateAxis( tf, tu, vr_aim_yaw.value );
		VR_RotateAxis( tl, tu, vr_aim_yaw.value );
		VR_RotateAxis( tf, tl, vr_aim_pitch.value );
		VectorCopy( tf, aimdir );
	}

	if( vr_aim_trace.value )
	{
		vr_aim_hit = VR_TraceRay( vr.hand[1].pos, aimdir, 8192.0f, eye, target );
	}
	else
	{
		VectorScale( aimdir, vr_aim_converge.value, tmp );
		VectorAdd( vr.hand[1].pos, tmp, target );
	}

	VectorCopy( target, vr_aim_target );

	gEngfuncs.Cvar_SetValue( "vr_in_hit_x", target[0] );
	gEngfuncs.Cvar_SetValue( "vr_in_hit_y", target[1] );
	gEngfuncs.Cvar_SetValue( "vr_in_hit_z", target[2] );
	gEngfuncs.Cvar_SetValue( "vr_in_hit_ok", ( vr_aim_hit && vr_dbg_ent == 0 ) ? 1.0f : 0.0f );

	VR_AimAngles( eye, target, game->viewangles[YAW], &pitch, &yaw );

	gEngfuncs.Cvar_SetValue( "vr_in_hand_pitch", pitch );
	gEngfuncs.Cvar_SetValue( "vr_in_hand_yaw", yaw );
	gEngfuncs.Cvar_SetValue( "vr_in_hand_valid", 1.0f );

	// the plain direction the hand points, used by the use key
	{
		float dpitch, dyaw;

		VR_AimAngles( vec3_origin, vr.hand[1].fwd, game->viewangles[YAW], &dpitch, &dyaw );
		gEngfuncs.Cvar_SetValue( "vr_in_dir_pitch", dpitch );
		gEngfuncs.Cvar_SetValue( "vr_in_dir_yaw", dyaw );
	}

	// where the left hand (the wand) points, always: the left stick can walk along it
	if( vr.hand[0].valid )
	{
		float wpitch, wyaw;

		VR_AimAngles( vec3_origin, vr.hand[0].fwd, game->viewangles[YAW], &wpitch, &wyaw );
		gEngfuncs.Cvar_SetValue( "vr_in_wand_yaw", wyaw );
	}

	// for the flashlight, which lives in the engine
	gEngfuncs.Cvar_SetValue( "vr_in_ray_x", vr.hand[1].pos[0] );
	gEngfuncs.Cvar_SetValue( "vr_in_ray_y", vr.hand[1].pos[1] );
	gEngfuncs.Cvar_SetValue( "vr_in_ray_z", vr.hand[1].pos[2] );
	gEngfuncs.Cvar_SetValue( "vr_in_ray_dx", vr.hand[1].fwd[0] );
	gEngfuncs.Cvar_SetValue( "vr_in_ray_dy", vr.hand[1].fwd[1] );
	gEngfuncs.Cvar_SetValue( "vr_in_ray_dz", vr.hand[1].fwd[2] );

	// swing: hand velocity relative to the head, so walking around does not count. Both hands: the right one swings the
	// weapon you hold, the left one throws punches or swings the weapon in the left hand
	speed = VR_HandSpeed( 1 );
	gEngfuncs.Cvar_SetValue( "vr_in_hand_speed", speed );
	gEngfuncs.Cvar_SetValue( "vr_in_lhand_speed", VR_HandSpeed( 0 ));
	VR_PublishDual( game );

	// the weapon colliders: sweep, hit, block
	VR_MeleeFrame();

	if( vr_aim_debug.value && ++vr.aim_debug_frames >= 72 )
	{
		vr.aim_debug_frames = 0;
		gEngfuncs.Con_Printf( "VR aim: hit %d, fraction %.3f, startsolid %d, ent %d, pitch %.1f, yaw %.1f, hand speed %.2f m/s, melee %d\n",
			vr_aim_hit, vr_dbg_fraction, vr_dbg_solid, vr_dbg_ent, pitch, yaw, speed, vr_vm_melee );
	}
}


// does the right hand point at the UI panel? if so, tell the engine where, so it can move the cursor
static void VR_PublishUI( void )
{
	float u = 0.0f, v = 0.0f, dist = 0.0f;

	static cvar_t *menu_var;

	// the scripted ladder climb of the game is running: the engine presses forward and back by the stick then (in_vr.c)
	{
		static char last_anim[40];
		char anim[40];
		qboolean on = VR_CofLadderActive( anim, sizeof( anim ));

		gEngfuncs.Cvar_SetValue( "vr_in_ladder", on ? 1.0f : 0.0f );

		// (what the climb plays, for vr_debug_move)
		if( Q_strcmp( anim, last_anim ))
		{
			Q_strncpy( last_anim, anim, sizeof( last_anim ));
			gEngfuncs.Cvar_Set( "vr_in_ladder_anim", anim );
		}

		// (and where it is, who sees it and how often it was drawn, twice a second while vr_debug_move is on)
		if( on )
		{
			static cvar_t *dbg;
			static double next;
			static int draws;
			double now = gp_host ? gp_host->realtime : 0.0;

			if( !dbg ) dbg = gEngfuncs.pfnGetCvarPointer( "vr_debug_move" );

			draws += R_StudioCamDraws();

			if( dbg && dbg->value && now >= next )
			{
				char info[256], full[400];

				next = now + 0.5;
				VR_CofLadderInfo( info, sizeof( info ));
				Q_snprintf( full, sizeof( full ), "%s | you see it from %.0f %.0f %.0f, drawn %d times", info, vr.head_game[0], vr.head_game[1], vr.head_game[2], draws );
				draws = 0;
				gEngfuncs.Cvar_Set( "vr_in_ladder_info", full );
			}
		}
	}

	if( !menu_var )
		menu_var = gEngfuncs.pfnGetCvarPointer( "vr_in_menu" );

	// the panel only matters while a menu is open, in the game you aim at the world
	vr.ui_hit = ( !menu_var || menu_var->value > 0.5f ) && vr.hand[1].valid
		&& VR_UIRayHit( vr.hand[1].origin_t, vr.hand[1].dir_t, &u, &v, &dist );
	vr.ui_dist = dist;

	// the floating keyboard of the computer is in front of the panel: a hand that points at it types on it, not on the panel
	{
		static cvar_t *kbshow;
		int rk = -1;
		float ku = 0.0f, kv = 0.0f, kd = 0.0f;
		qboolean rkb;

		if( !kbshow ) kbshow = gEngfuncs.pfnGetCvarPointer( "vr_in_kb_show" );

		rkb = kbshow && kbshow->value > 0.5f && vr.hand[1].valid && VR_UIKbdRayHit( vr.hand[1].origin_t, vr.hand[1].dir_t, &rk, &ku, &kv, &kd )
			&& !( vr.ui_hit && dist < kd );

		if( rkb )
			vr.ui_hit = false;

		gEngfuncs.Cvar_SetValue( "vr_in_kb_rkey", rkb ? (float)rk : -1.0f );

		if( rkb )
			VR_UISetPointerKb( 0, true, ku, kv );
		else VR_UISetPointer( vr.ui_hit, u, v );
	}

	gEngfuncs.Cvar_SetValue( "vr_in_ui_hit", vr.ui_hit ? 1.0f : 0.0f );

	if( vr.ui_hit )
	{
		// (the panel can show only the middle of the window, scaled up: the cursor is where that point of the window is)
		VR_UIMapToWindow( &u, &v );
		gEngfuncs.Cvar_SetValue( "vr_in_ui_x", u );
		gEngfuncs.Cvar_SetValue( "vr_in_ui_y", 1.0f - v );	// window coordinates start at the top
	}

	// the left hand points at the panel too (a second cursor)
	{
		float lu = 0.0f, lv = 0.0f, ld = 0.0f;
		qboolean lhit = ( !menu_var || menu_var->value > 0.5f ) && vr.hand[0].valid
			&& VR_UIRayHit( vr.hand[0].origin_t, vr.hand[0].dir_t, &lu, &lv, &ld );

		// the left hand has a cursor only on the floating keyboard of the computer
		{
			static cvar_t *kbshow;
			int lk = -1;
			float ku = 0.0f, kv = 0.0f, kd = 0.0f;
			qboolean lkb;

			if( !kbshow ) kbshow = gEngfuncs.pfnGetCvarPointer( "vr_in_kb_show" );

			lkb = kbshow && kbshow->value > 0.5f && vr.hand[0].valid && VR_UIKbdRayHit( vr.hand[0].origin_t, vr.hand[0].dir_t, &lk, &ku, &kv, &kd )
				&& !( lhit && ld < kd );

			if( lkb )
				lhit = false;

			gEngfuncs.Cvar_SetValue( "vr_in_kb_lkey", lkb ? (float)lk : -1.0f );

			if( lkb )
				VR_UISetPointerKb( 1, true, ku, kv );
			else VR_UISetPointerLeft( false, 0.0f, 0.0f );
		}

		gEngfuncs.Cvar_SetValue( "vr_in_ui_lhit", lhit ? 1.0f : 0.0f );

		if( lhit )
		{
			VR_UIMapToWindow( &lu, &lv );
			gEngfuncs.Cvar_SetValue( "vr_in_ui_lx", lu );
			gEngfuncs.Cvar_SetValue( "vr_in_ui_ly", 1.0f - lv );
		}
	}
}

/*
=================
The weapon model (viewmodel) is drawn where the right hand is. Called by the renderer while it draws an eye.
The model's origin is around the player's eye, so shift it by where the hand grips the model.
=================
*/
// turn v around the unit axis by this many degrees (right hand rule)
static void VR_RotateAxis( vec3_t v, const vec3_t axis, float degrees )
{
	float c = cos( DEG2RAD( degrees )), s = sin( DEG2RAD( degrees ));
	vec3_t cr, out;

	if( degrees == 0.0f )
		return;

	CrossProduct( axis, v, cr );
	VectorScale( v, c, out );
	VectorMA( out, s, cr, out );
	VectorMA( out, DotProduct( axis, v ) * ( 1.0f - c ), axis, out );
	VectorCopy( out, v );
}

// two hands on a long gun: it points from the right hand to the left hand. returns the gun's axes
static qboolean VR_TwoHandBasis( vec3_t f, vec3_t l, vec3_t u )
{
	vec3_t d;
	float len;

	if( VR_HolsterSupport() || !VR_ReloadTwoHandAim() || !vr.hand[0].valid || !vr.hand[1].valid )
		return false;

	VectorSubtract( vr.hand[0].pos, vr.hand[1].pos, d );
	len = VectorLength( d );

	if( len < 6.0f )
		return false;

	VectorScale( d, 1.0f / len, f );

	// keep the right hand's roll: its up direction, made square with the new barrel direction
	VectorMA( vr.hand[1].up, -DotProduct( vr.hand[1].up, f ), f, u );

	if( VectorLength( u ) < 0.1f )
		return false;

	VectorNormalize( u );
	CrossProduct( u, f, l );
	VectorNormalize( l );
	return true;
}

// on a ladder or a boat the hands are not shown
qboolean VR_ClimbHide( void )
{
	static cvar_t *c;

	if( !c ) c = gEngfuncs.pfnGetCvarPointer( "vr_in_climb" );
	return c && c->value > 0.5f;
}

// where the gun points while both hands hold it
qboolean VR_TwoHandAim( vec3_t f )
{
	vec3_t l, u;

	return VR_TwoHandBasis( f, l, u );
}

qboolean VR_TwoHandActive( void )
{
	vec3_t f, l, u;

	return VR_TwoHandBasis( f, l, u );
}

static qboolean vr_kick_pass;	// the pose asked for is the one that is drawn: the recoil kick is in it (not in the aim or the collider)

void VR_SetKickPass( qboolean on )
{
	vr_kick_pass = on;
}

qboolean VR_GetViewModelPose( vec3_t origin, vec3_t angles )
{
	float xy, pitch, yaw, roll;
	float gx, gy, gz, rp, ry, rr;
	vec3_t bf, bl, bu;

	vr.vm_asked++;
	VR_UpdateWeaponProfile();

	if( !vr.in_eye_pass || !vr_hand_weapon.value || !vr.hand[1].valid )
		return false;

	vr.vm_applied++;
	vr_pose_valid = false;

	{
		// extra offsets while a manual reload is going on (vr_rl_tune 2)
		const float *rlo = VR_ReloadRightOffsets();

		gx = vr_vm_grip_x.value + rlo[0];
		gy = vr_vm_grip_y.value + rlo[1];
		gz = vr_vm_grip_z.value + rlo[2];
		rp = rlo[3]; ry = rlo[4]; rr = rlo[5];
	}

	// saved numbers from old experiments (grips of 100+ units) fling a weapon far away from the hand
	gx = bound( -40.0f, gx, 40.0f );
	gy = bound( -40.0f, gy, 40.0f );
	gz = bound( -40.0f, gz, 40.0f );

	if( !VR_TwoHandBasis( bf, bl, bu ))
	{
		VectorCopy( vr.hand[1].fwd, bf );
		VectorCopy( vr.hand[1].left, bl );
		VectorCopy( vr.hand[1].up, bu );
	}

	// the weapon's own yaw / pitch / roll are turned in the hand's own axes (adding them to world angles goes
	// wild when the hand is tilted): yaw around the hand's up, then pitch around its side, then roll along it
	if( vr_vm_rot_local.value )
	{
	VR_RotateAxis( bf, bu, vr_vm_yaw.value + ry );
	VR_RotateAxis( bl, bu, vr_vm_yaw.value + ry );
	VR_RotateAxis( bf, bl, vr_vm_pitch.value + rp );
	VR_RotateAxis( bu, bl, vr_vm_pitch.value + rp );
	}

	if( vr_vm_rot_local.value )
	{
		float rolloff = vr_vm_roll.value + rr;

		if( vr_vm_flip_roll.value )
			rolloff = -rolloff;

		VR_RotateAxis( bl, bf, rolloff );
		VR_RotateAxis( bu, bf, rolloff );
	}

	// a shot of the shotgun or the rifle: the muzzle jumps up around your hand and the gun comes back a little
	float kick_back = 0.0f, kick_pitch = 0.0f;

	if( vr_kick_pass && VR_ReloadKick( &kick_back, &kick_pitch ))
	{
		float c = cos( DEG2RAD( kick_pitch )), s = sin( DEG2RAD( kick_pitch ));
		vec3_t f0, u0;

		VectorCopy( bf, f0 );
		VectorCopy( bu, u0 );
		VectorScale( f0, c, bf );
		VectorMA( bf, s, u0, bf );
		VectorScale( u0, c, bu );
		VectorMA( bu, -s, f0, bu );
	}

	// the grip offsets are in the weapon's own frame, so yaw / pitch / roll turn the weapon around the spot you
	// hold it, not around the model's origin (that swung it away from the hand when the angle was large)
	VectorCopy( vr.hand[1].pos, origin );
	VectorMA( origin, -gx, bf, origin );
	VectorMA( origin, -gy, bl, origin );
	VectorMA( origin, -gz, bu, origin );
	VectorMA( origin, -kick_back, bf, origin );

	// the weapon cannot go through walls: when its front would be inside one, it is pushed back along its own axis.
	// Only what you see moves, the aim still comes from the controller, so shots go where you point
	if( vr_hand_collide.value )
	{
		vec3_t reach_end;
		pmtrace_t wall;

		VectorMA( vr.hand[1].pos, vr_hand_reach.value, bf, reach_end );
		wall = gEngfuncs.CL_TraceLine( vr.hand[1].pos, reach_end, 0x00000008 /* PM_WORLD_ONLY */ );

		if( !wall.startsolid && wall.fraction < 1.0f )
			VectorMA( origin, -( 1.0f - wall.fraction ) * vr_hand_reach.value, bf, origin );
	}

	// the weapon collider pushes the weapon back out of walls, doors, planks and monsters, and bounces it off what it hits
	{
		vec3_t pb;

		VR_MeleePushback( 1, pb );
		VectorAdd( origin, pb, origin );
	}

	xy = sqrt( bf[0] * bf[0] + bf[1] * bf[1] );
	pitch = RAD2DEG( atan2( -bf[2], xy ));
	yaw = RAD2DEG( atan2( bf[1], bf[0] ));
	roll = RAD2DEG( atan2( bl[2], bu[2] ));

	if( vr_vm_flip_roll.value )
		roll = -roll;

	// the game stores the viewmodel's pitch negated, the studio renderer undoes that
	if( vr_vm_rot_local.value )
	{
		angles[PITCH] = -pitch;
		angles[YAW] = yaw;
		angles[ROLL] = roll;
	}
	else
	{
		angles[PITCH] = -( pitch + vr_vm_pitch.value + rp );
		angles[YAW] = yaw + vr_vm_yaw.value + ry;
		angles[ROLL] = roll + vr_vm_roll.value + rr;
	}

	VectorCopy( bf, vr_pose_f );
	VectorCopy( bl, vr_pose_l );
	VectorCopy( bu, vr_pose_u );
	VectorCopy( origin, vr_pose_org );
	vr_pose_valid = true;
	vr_pose_axes_ok = vr_vm_rot_local.value && !vr_vm_flip_roll.value;

	return true;
}

// ---- vr_vm_center: put the middle of the weapon in your hand, and optionally size it
static qboolean vr_center_wanted;
static float vr_center_fit;
static vec3_t vr_center_sum, vr_center_min, vr_center_max;
static int vr_center_n;

static void VR_Center_f( void )
{
	vr_center_wanted = true;
	vr_center_fit = gEngfuncs.Cmd_Argc() > 1 ? Q_atof( gEngfuncs.Cmd_Argv( 1 )) : 0.0f;
	vr_center_n = 0;
	VectorClear( vr_center_sum );
	gEngfuncs.Con_Printf( "VR: centering the weapon in your hand (run vr_weapon_save afterwards to keep it)\n" );
}

int VR_EyePrepass( void )
{
	int v = bound( 0, (int)vr_eye_prepass.value, 2 );

	// drawing an eye twice was a workaround for the DLL's one-shot pass; with the re-arm it only costs frame rate
	if( v && VR_CofFrameArmed() && !VR_CofKeepPrepass())
		return 0;

	return v;
}

qboolean VR_SkyModelsOn( void )
{
	// our own sky dome fights with the sky the game's client.dll draws (it clears the picture and ignores depth)
	if( VR_CofActive())
		return false;

	return vr_sky_dome.value != 0.0f;
}

qboolean VR_CenterWanted( void )
{
	return vr_center_wanted;
}

void VR_CenterAccum( const float *p )
{
	int i;

	if( !vr_center_n )
	{
		VectorCopy( p, vr_center_min );
		VectorCopy( p, vr_center_max );
	}

	for( i = 0; i < 3; i++ )
	{
		if( p[i] < vr_center_min[i] ) vr_center_min[i] = p[i];
		if( p[i] > vr_center_max[i] ) vr_center_max[i] = p[i];
	}

	VectorAdd( vr_center_sum, p, vr_center_sum );
	vr_center_n++;
}

void VR_CenterFinish( void )
{
	vec3_t c, d, ext;
	float size;

	if( !vr_center_wanted || vr_center_n < 8 || !vr.hand[1].valid )
		return;

	VectorScale( vr_center_sum, 1.0f / vr_center_n, c );
	VectorSubtract( vr.hand[1].pos, c, d );

	gEngfuncs.Cvar_SetValue( "vr_vm_grip_x", vr_vm_grip_x.value - DotProduct( d, vr.hand[1].fwd ));
	gEngfuncs.Cvar_SetValue( "vr_vm_grip_y", vr_vm_grip_y.value - DotProduct( d, vr.hand[1].left ));
	gEngfuncs.Cvar_SetValue( "vr_vm_grip_z", vr_vm_grip_z.value - DotProduct( d, vr.hand[1].up ));

	VectorSubtract( vr_center_max, vr_center_min, ext );
	size = VectorLength( ext );

	if( vr_center_fit > 0.0f && size > 0.1f )
	{
		gEngfuncs.Cvar_SetValue( "vr_vm_scale", bound( 0.02f, vr_vm_scale.value * vr_center_fit / size, 4.0f ));
		gEngfuncs.Con_Printf( "VR: weapon was %.1f units long, scale set. run vr_vm_center again once to re-center it\n", size );
	}
	else
	{
		gEngfuncs.Con_Printf( "VR: weapon centered (it is %.1f units across). vr_vm_center <size> also resizes it\n", size );
	}

	vr_center_wanted = false;
	vr_center_n = 0;
}

float VR_GetViewModelScale( void )
{
	// down to 0.002: some models (the camera) are hundreds of units large
	return bound( 0.002f, vr_vm_scale.value, 2.0f );
}

// the weapon's axes as they were set by the last pose: drawing from these avoids the trouble Euler angles
// give when the weapon points up or down (gimbal lock: it spins wildly when you move your hand)
void VR_MuzzleOffset( vec3_t att, const vec3_t f, const vec3_t l, const vec3_t u )
{
	VectorMA( att, vr_muzzle_x.value, f, att );
	VectorMA( att, vr_muzzle_y.value, l, att );
	VectorMA( att, vr_muzzle_z.value, u, att );
}

qboolean VR_GetViewModelAxes( vec3_t f, vec3_t l, vec3_t u )
{
	if( !vr_pose_valid || !vr_pose_axes_ok )
		return false;

	VectorCopy( vr_pose_f, f );
	VectorCopy( vr_pose_l, l );
	VectorCopy( vr_pose_u, u );
	return true;
}

// the same axes, whatever the rotation mode is (the muzzle offset must not depend on how the weapon is drawn)
// the game's own picture of the left weapon is only hidden while we draw one on the hand ourselves
// the game's own picture of its left weapon (it sits in front of the body) is never wanted while VR is active, also when the
// weapon is not drawn at the hand: for a moment after a weapon is switched, and after a save was loaded
// the viewmodel of the weapon in the right hand
const char *VR_CurrentWeaponModel( void )
{
	return vr_tune_model;
}

qboolean vr_dual_hide_any( void )
{
	return vr_dual.value && vr_dual_own.value;
}

qboolean vr_dual_hide_game_copy( void )
{
	char dualmodel[64];

	return vr_dual.value && vr_dual_own.value && VR_CofDualModel( dualmodel, sizeof( dualmodel ));
}

qboolean VR_GetPoseAxes( vec3_t f, vec3_t l, vec3_t u )
{
	if( !vr_pose_valid )
		return false;

	VectorCopy( vr_pose_f, f );
	VectorCopy( vr_pose_l, l );
	VectorCopy( vr_pose_u, u );
	return true;
}

qboolean VR_ViewModelMirror( void )
{
	return vr_vm_mirror.value > 0.5f || ( vr_vm_mirror.value < 0.0f && vr_vm_mirror_auto );
}


static qboolean VR_ContainsNoCase( const char *s, const char *frag )
{
	size_t n = strlen( frag ), i;

	for( ; *s; s++ )
	{
		for( i = 0; i < n && s[i]; i++ )
		{
			if( tolower( (unsigned char)s[i] ) != tolower( (unsigned char)frag[i] ))
				break;
		}

		if( i == n )
			return true;
	}

	return false;
}

// The animations of a gun with no bullet left are named like the normal ones with "noshot" added (draw_noshot, holster_noshot,
// sprint_to_noshot, idle1_noshot...). That "shot" inside "noshot" made every one of them match the list of animations that
// play (shoot+fire+shot), so after the last bullet the draw, holster and sprint animations came back. The word is taken out of
// a name before it is compared with any list: draw_noshot is a draw, shoot_noshot is still a shot (the dry fire), reload_noshot
// is still a reload
static void VR_LabelWithoutNoshot( const char *label, char *out, size_t size )
{
	size_t n = 0;

	while( label && *label && n + 1 < size )
	{
		if( !Q_strnicmp( label, "noshot", 6 ))
		{
			label += 6;
			continue;
		}

		out[n++] = *label++;
	}

	out[n] = 0;
}

static qboolean VR_ListMatches( const char *list, const char *name, qboolean split_on_space )
{
	const char *p = list;

#define VR_IS_SEP( c ) ( (c) == '+' || (c) == '|' || (c) == ',' || (c) == ';' || ( split_on_space && (c) == ' ' ))

	while( p && *p )
	{
		char frag[64];
		int n = 0;

		while( *p && VR_IS_SEP( *p )) p++;
		while( *p && !VR_IS_SEP( *p ) && n < 63 ) frag[n++] = *p++;
		frag[n] = 0;

		if( !n )
			continue;

		if( frag[0] == '^' )
		{
			// ^name: the name must start with it
			if( n > 1 && !Q_strnicmp( name, frag + 1, n - 1 ))
				return true;
		}
		else if( VR_ContainsNoCase( name, frag ))
		{
			return true;
		}
	}

#undef VR_IS_SEP
	return false;
}

static qboolean vr_left_pass;	// the universal left hand is being drawn
static qboolean vr_lfist_pass;	// the mirrored fist on the left hand is being drawn (vr_left_pass is on too)
static float VR_FistNumber( const char *key, float def );

void VR_SetLeftFistPass( qboolean on )
{
	vr_lfist_pass = on;
}
static double vr_dual_flash_until;
static qboolean vr_dual_pass;	// the weapon of the left hand (dual wield) is being drawn
static char vr_dual_model[64];

void VR_SetDualPass( qboolean on )
{
	vr_dual_pass = on;
}

static void VR_ModelBaseName( const char *modelname, char *out, size_t size );

qboolean VR_DualAnimPlays( const char *label )
{
	static char last[64];
	static int seen;
	qboolean plays;
	char base[48], clean[64];

	if( !label || !label[0] )
		return false;

	VR_LabelWithoutNoshot( label, clean, sizeof( clean ));

	// the animations named in vr_dual_anim_play always play
	plays = VR_ListMatches( vr_dual_anim_play.string, clean, false );

	// a gun on the left hand also plays every animation that is not idle, drawing or reloading (the name of its firing
	// animation is not known for every weapon). A weapon that is swung by hand never plays any
	if( !plays && vr_dual_model[0] )
	{
		VR_ModelBaseName( vr_dual_model, base, sizeof( base ));

		if( !VR_ListMatches( vr_melee_models.string, base, true ))
			plays = !VR_ListMatches( vr_dual_anim_hold.string, clean, false );
	}

	// a shot of the left gun starts: the muzzle flash is drawn for a moment
	{
		static char lastshot[64];

		if( Q_strncmp( lastshot, label, sizeof( lastshot ) - 1 ))
		{
			Q_strncpy( lastshot, label, sizeof( lastshot ));

			if( plays && ( VR_ContainsNoCase( clean, "shoot" ) || VR_ContainsNoCase( clean, "fire" ) || VR_ContainsNoCase( clean, "shot" )))
				vr_dual_flash_until = ( gp_cl ? gp_cl->time : 0.0 ) + 0.07;
		}
	}

	if( vr_dual_debug.value && Q_strncmp( last, label, sizeof( last ) - 1 ))
	{
		Q_strncpy( last, label, sizeof( last ));
		gEngfuncs.Con_Printf( "VR dual: left weapon '%s' animation '%s' -> %s\n", vr_dual_model, label, plays ? "plays" : "held still" );
		seen++;
	}

	return plays;
}

// The left weapon of a dual wield is drawn by the game itself (the game's own renderer, which has no idea of vr_vm_hide_tex), so
// its sleeve could not be hidden by the mesh by mesh hiding that the right hand has. Both hands draw their meshes from the same
// list of triangle commands in the model, and every drawing of it, the game's and ours, stops at the first command that is 0.
// So the parts of the model whose texture matches vr_vm_hide_tex (the sleeve) get a 0 as their first command: the game's own
// drawing finds nothing to draw there, whichever hand it draws for. Nothing is moved or freed, and doing it again is harmless,
// so it is simply done for the model of the left weapon every frame. A model that is loaded again comes back whole.
void VR_HideModelMeshes( studiohdr_t *hdr )
{
	const mstudiotexture_t *tex;
	const short *skinref;
	int b, m, k, hidden = 0;

	if( !hdr || !vr_vm_hide_tex.string[0] || !hdr->textureindex || !hdr->skinindex || hdr->numskinref <= 0 )
		return;

	tex = (const mstudiotexture_t *)((const byte *)hdr + hdr->textureindex );
	skinref = (const short *)((const byte *)hdr + hdr->skinindex );

	for( b = 0; b < hdr->numbodyparts; b++ )
	{
		const mstudiobodyparts_t *bp = (const mstudiobodyparts_t *)((const byte *)hdr + hdr->bodypartindex ) + b;

		for( m = 0; m < bp->nummodels; m++ )
		{
			const mstudiomodel_t *sub = (const mstudiomodel_t *)((const byte *)hdr + bp->modelindex ) + m;
			const mstudiomesh_t *mesh = (const mstudiomesh_t *)((const byte *)hdr + sub->meshindex );

			for( k = 0; k < sub->nummesh; k++, mesh++ )
			{
				short *cmds;
				int skin = mesh->skinref;

				if( skin < 0 || skin >= hdr->numskinref || mesh->triindex <= 0 || mesh->triindex > hdr->length - 2 )
					continue;

				if( skinref[skin] < 0 || skinref[skin] >= hdr->numtextures )
					continue;

				if( !VR_ListMatches( vr_vm_hide_tex.string, tex[skinref[skin]].name, true ))
					continue;

				cmds = (short *)((byte *)hdr + mesh->triindex );

				if( *cmds != 0 )
				{
					*cmds = 0;
					hidden++;
				}
			}
		}
	}

	if( hidden && vr_dual_debug.value )
		gEngfuncs.Con_Printf( "VR dual: %d mesh(es) of the left weapon model hidden (vr_vm_hide_tex '%s')\n", hidden, vr_vm_hide_tex.string );
}

// called by the studio renderer for every mesh of the weapon model while it is drawn at the hand
int VR_ViewModelMeshMode( int mesh, const char *texname )
{
	if( vr_vm_dump_tex.value )
	{
		gEngfuncs.Con_Printf( "VR %s weapon '%s' mesh %d: texture '%s'\n", vr_dual_pass ? "LEFT (dual)" : "right hand",
			vr_dual_pass ? vr_dual_model : (( tr.viewent && tr.viewent->model ) ? tr.viewent->model->name : "?" ), mesh, texname );
		vr_dump_done = true;
	}

	if( VR_ListMatches( vr_vm_hide_tex.string, texname, true ))
		return 1;

	if( VR_ListMatches( vr_vm_clip_tex.string, texname, true ))
		return 2;

	if( vr_dual_pass && vr_dual_clip_tex.string[0] && VR_ListMatches( vr_dual_clip_tex.string, texname, true ))
		return 2;

	return 0;
}

// everything in front of a plane just behind the hand is drawn, the arm behind it is cut off
// where the wrist of the weapon model is this frame, and which way the arm runs (from the elbow to the wrist)
static double vr_follow_time[3];	// when the follow point of each was last made
static vec3_t vr_dual_draw_origin;	// the left weapon is drawn scaled around this point, by this much (VR_DrawDualWeapon)
static float vr_dual_draw_scale = 1.0f;
static qboolean vr_follow_valid[3];	// 0 = the right hand's weapon, 1 = the universal left hand, 2 = the left weapon of a dual wield
static vec3_t vr_follow_pt[3], vr_follow_dir[3];

qboolean VR_CutFollowWanted( void )
{
	return vr_cut_follow.value != 0.0f;
}

// the universal left hand is the one shown (it is only drawn in an eye pass, but this can be asked at any time)
// ---- vr_hand_debug: which things were drawn at the left hand (finds the extra hand) ----
static double vr_hand_dbg_until, vr_hand_dbg_start;
static int vr_hand_dbg_count[4];

static void VR_HandDebug_f( void )
{
	memset( vr_hand_dbg_count, 0, sizeof( vr_hand_dbg_count ));
	vr_hand_dbg_start = gp_host ? gp_host->realtime : 0.0;
	vr_hand_dbg_until = vr_hand_dbg_start + 2.0;
	gEngfuncs.Con_Printf( "VR hand debug: counting for 2 seconds, keep the dual wield in your hands...\n" );
}

// kind: 0 = the universal left hand, 1 = the mirrored fist, 2 = the left hand from the weapon (manual reload), 3 = the left weapon of a dual wield
void VR_NoteLeftDraw( int kind )
{
	double now = gp_host ? gp_host->realtime : 0.0;

	if( vr_hand_dbg_until <= 0.0 )
		return;

	if( now >= vr_hand_dbg_until )
	{
		char model[64] = "";

		VR_CofDualModel( model, sizeof( model ));
		gEngfuncs.Con_Printf( "VR hand debug (2 s): universal left hand %d, mirrored fist %d, left hand from the weapon %d, left weapon of the dual wield %d | dual wield counted: %s, vr_in_dual %g, vr_lhand %g, vr_lfist %g\n",
			vr_hand_dbg_count[0], vr_hand_dbg_count[1], vr_hand_dbg_count[2], vr_hand_dbg_count[3], model[0] ? model : "no",
			gEngfuncs.pfnGetCvarFloat( "vr_in_dual" ), vr_lhand.value, vr_lfist.value );
		vr_hand_dbg_until = 0.0;
		return;
	}

	if( kind >= 0 && kind < 4 )
		vr_hand_dbg_count[kind]++;
}

qboolean VR_LeftHandShown( void )
{
	return vr_lhand.value != 0.0f && vr.hand[0].valid;
}

qboolean VR_DualCutFollowWanted( void )
{
	return vr_dual_follow.value != 0.0f;
}

qboolean VR_CutBoneMatch( int side, const char *bonename )
{
	return VR_ListMatches( side ? vr_lh_cut_bone.string : vr_cut_bone.string, bonename, true );
}

void VR_ViewModelCutFollow( int side, qboolean valid, const vec3_t wrist, const vec3_t dir )
{
	side = bound( 0, side, 2 );
	vr_follow_valid[side] = valid;
	vr_follow_time[side] = gp_host ? gp_host->realtime : 0.0;

	if( valid )
	{
		VectorCopy( wrist, vr_follow_pt[side] );
		VectorCopy( dir, vr_follow_dir[side] );
	}
}

// A cut across the forearm of a model: behind units behind its wrist (bigger = more arm), tilted by pitch / yaw. c = a point of the
// plane, n = the way towards the hand. It is made from the bones, so it moves with the hand and never depends on the controller
void VR_ForearmPlane( const vec3_t wrist, const vec3_t elbow, float behind, float pitch, float yaw, vec3_t c, vec3_t n )
{
	float cp = DEG2RAD( pitch ), cy = DEG2RAD( yaw );
	vec3_t dir, side, up, t;

	VectorSubtract( wrist, elbow, dir );

	if( VectorNormalizeLength( dir ) < 0.01f )
		VectorCopy( vr_pose_f, dir );

	CrossProduct( dir, vr_pose_u, side );

	if( VectorNormalizeLength( side ) < 0.01f )
		VectorCopy( vr_pose_l, side );

	CrossProduct( side, dir, up );
	VectorScale( dir, cos( cy ), t );
	VectorMA( t, sin( cy ), side, t );
	VectorScale( t, cos( cp ), n );
	VectorMA( n, sin( cp ), up, n );
	VectorNormalize( n );
	VectorMA( wrist, -behind, dir, c );
}

// the weapon model's own left arm (the hand gripping the weapon): cut on ITS wrist, so it never cuts the other arm
void VR_GripArmPlane( const vec3_t wrist, const vec3_t elbow, vec3_t c, vec3_t n )
{
	VR_ForearmPlane( wrist, elbow, vr_grip_arm_cut.value, vr_grip_arm_cut_pitch.value, vr_grip_arm_cut_yaw.value, c, n );
}

// the left weapon of a dual wield: the same kind of cut, on the wrist of its own model. vr_dual_cut 5 (its default) is one unit
// behind the wrist; more = more arm, less = less
void VR_DualForearmPlane( const vec3_t wrist, const vec3_t elbow, vec3_t c, vec3_t n )
{
	VR_ForearmPlane( wrist, elbow, bound( 0.0f, vr_dual_cut.value - 4.0f, 4.0f ), vr_dual_cut_pitch.value, vr_dual_cut_yaw.value, c, n );
}

// The plane behind which the arm of the left weapon of a dual wield is cut off (vr_dual_cut, vr_dual_cut_pitch, vr_dual_cut_yaw), in the
// space the model's vertices are in while they are worked on (the weapon is drawn scaled around its hand, so the point is mapped back).
// The arm is cut vertex by vertex with it (gl_studio.c), so it does not depend on which meshes or clip planes the draw goes through
float VR_DualMirrorForced( void )
{
	return vr_dual_mirror.value < -0.5f ? -1.0f : ( vr_dual_mirror.value > 0.5f ? 1.0f : 0.0f );
}

qboolean VR_DualDebugWanted( void )
{
	return vr_dual_debug.value != 0.0f;
}

qboolean VR_CutEndWanted( void )
{
	return vr_cut_end.value != 0.0f;
}

qboolean VR_DualCuffCut( float *offset )
{
	*offset = vr_dual_cuff.value;
	return vr_dual_cuff_cut.value != 0.0f;
}

// is a mesh with this texture drawn, and cut off behind the wrist?
qboolean VR_ArmTexture( const char *texname, qboolean dual )
{
	if( VR_ListMatches( vr_vm_hide_tex.string, texname, true ))
		return false;

	if( dual )	// the left weapon of a dual wield tells its arm by the bones
		return true;

	return VR_ListMatches( vr_vm_clip_tex.string, texname, true );
}

float VR_DualWristCut( void )
{
	return vr_dual_wrist.value < 0.0f ? -1.0f : Q_max( 0.0f, vr_dual_keep.value + vr_dual_wrist.value );
}

qboolean VR_DualCutPlane( vec3_t n, vec3_t c )
{
	float cp = DEG2RAD( vr_dual_cut_pitch.value ), cy = DEG2RAD( vr_dual_cut_yaw.value ), sc = vr_dual_draw_scale;
	vec3_t t, pb, w;

	if( !vr.hand[0].valid )
		return false;

	if( sc < 0.05f )
		sc = 1.0f;

	VectorScale( vr.hand[0].fwd, cos( cy ), t );
	VectorMA( t, sin( cy ), vr.hand[0].left, t );
	VectorScale( t, cos( cp ), n );
	VectorMA( n, sin( cp ), vr.hand[0].up, n );
	VectorNormalize( n );
	VectorMA( vr.hand[0].pos, -vr_dual_cut.value, n, w );

	VR_MeleePushback( 0, pb );
	VectorAdd( w, pb, w );

	VectorSubtract( w, vr_dual_draw_origin, t );
	VectorMA( vr_dual_draw_origin, 1.0f / sc, t, c );
	return true;
}

static vec3_t vr_rl_cut_f, vr_rl_cut_l, vr_rl_cut_u;	// the basis of the weapon, for the cut of the left hand on the slide
static vec3_t vr_rl_cut_pos;	// and the point of it the plane sits on (the slide), instead of the controller
static qboolean vr_rl_cut_basis, vr_rl_cut_pos_ok;

// the left weapon of a dual wield is drawn scaled around its origin
qboolean VR_DualScaleInfo( vec3_t origin, float *scale )
{
	VectorCopy( vr_dual_draw_origin, origin );
	*scale = vr_dual_draw_scale;
	return vr_dual_pass && vr_dual_draw_scale > 0.01f;
}

static float VR_ModelNumber( const char *model, const char *key, float def );

// Where the arm of the hand being drawn is cut off, as set up with the controller: a point c and the way n towards the hand. What is
// behind it is not drawn. The renderer then fixes it to the wrist of the model (R_VRWeld), so it moves with the hand in animations
qboolean VR_ArmPlane( vec3_t c, vec3_t n )
{
	float cut, cp, cy;
	vec3_t t;
	int hnd = ( vr_left_pass || vr_dual_pass ) ? 0 : 1;

	if( !vr.hand[hnd].valid )
		return false;

	cut = vr_dual_pass ? vr_dual_cut.value : ( vr_left_pass ? vr_lh_arm_cut.value : vr_vm_arm_cut.value );
	cp = DEG2RAD( vr_dual_pass ? vr_dual_cut_pitch.value : ( vr_left_pass ? vr_lh_cut_pitch.value : vr_vm_cut_pitch.value ));
	cy = DEG2RAD( vr_dual_pass ? vr_dual_cut_yaw.value : ( vr_left_pass ? vr_lh_cut_yaw.value : vr_vm_cut_yaw.value ));

	// dual wield: exactly the right hand's cut of the same weapon, mirrored
	if( vr_dual_pass )
	{
		char mine[64], right[64];

		VR_ModelBaseName( vr_dual_model, mine, sizeof( mine ));
		VR_ModelBaseName( tr.viewent && tr.viewent->model ? tr.viewent->model->name : "", right, sizeof( right ));

		if( !Q_stricmp( mine, right ))
		{
			cut = vr_vm_arm_cut.value;	// (the same weapon in both hands: whatever the right one has now)
			cp = DEG2RAD( vr_vm_cut_pitch.value );
			cy = DEG2RAD( -vr_vm_cut_yaw.value );
		}
		else
		{
			cut = VR_ModelNumber( vr_dual_model, "vr_vm_arm_cut", vr_vm_arm_cut.value );
			cp = DEG2RAD( VR_ModelNumber( vr_dual_model, "vr_vm_cut_pitch", 0.0f ));
			cy = DEG2RAD( -VR_ModelNumber( vr_dual_model, "vr_vm_cut_yaw", 0.0f ));
		}
	}

	// the left hand drawn from the weapon's model by the manual reload: its own cut, and no cut at all for a magazine that fell
	{
		float rcut, rcp, rcy;
		qboolean roff, rbasis, rpos;

		vr_rl_cut_pos_ok = false;

		if( vr_left_pass && !vr_lfist_pass && VR_ReloadCut( &rcut, &rcp, &rcy, &roff, &rbasis, vr_rl_cut_f, vr_rl_cut_l, vr_rl_cut_u, vr_rl_cut_pos, &rpos ))
		{
			if( roff )
				return false;

			cut = rcut;
			cp = DEG2RAD( rcp );
			cy = DEG2RAD( rcy );
			vr_rl_cut_basis = rbasis;
			vr_rl_cut_pos_ok = rpos;
		}
		else vr_rl_cut_basis = false;
	}

	// the mirrored fist: the cut of the right fist, reflected (the yaw turns the other way)
	if( vr_lfist_pass )
	{
		cut = VR_FistNumber( "vr_vm_arm_cut", 6.0f ) + vr_lfist_cut.value;
		cp = DEG2RAD( VR_FistNumber( "vr_vm_cut_pitch", 0.0f ));
		cy = DEG2RAD( -VR_FistNumber( "vr_vm_cut_yaw", 0.0f ));
	}

	// the cut plane faces along the hand, tilted by yaw (toward the left) and pitch (toward up)
	{
		vec3_t hf, hl, hu;

		VectorCopy( vr.hand[hnd].fwd, hf );
		VectorCopy( vr.hand[hnd].left, hl );
		VectorCopy( vr.hand[hnd].up, hu );

		// the hand on the slide: the arm cut follows the weapon it is glued to
		if( vr_rl_cut_basis )
		{
			VectorCopy( vr_rl_cut_f, hf );
			VectorCopy( vr_rl_cut_l, hl );
			VectorCopy( vr_rl_cut_u, hu );
		}

		// While the left hand grips the weapon, the weapon is turned by both hands and the arm turns with it. The cut then
		// follows the weapon (its two-hand direction), not the controller, which can point anywhere meanwhile
		if( hnd == 1 && !vr_left_pass && !vr_dual_pass && VR_TwoHandBasis( hf, hl, hu ))
			;

		VectorScale( hf, cos( cy ), t );
		VectorMA( t, sin( cy ), hl, t );
		VectorScale( t, cos( cp ), n );
		VectorMA( n, sin( cp ), hu, n );
	}
	VectorMA( vr_rl_cut_pos_ok ? vr_rl_cut_pos : vr.hand[hnd].pos, -cut, n, c );

	// the weapon can be pushed back by a wall or by the other hand (gl_vr_melee.c): the cut goes with it, so the arm stays cut
	// (not the hand on the slide: its plane is on the weapon, which is pushed back itself)
	if( !vr_rl_cut_pos_ok )
	{
		vec3_t pb;

		VR_MeleePushback( hnd, pb );
		VectorAdd( c, pb, c );
	}

	return true;
}

// switch the cut on (world space: kept where x*eq0 + y*eq1 + z*eq2 + eq3 >= 0) or off (NULL)
void VR_ArmClipApply( const float *plane )
{
	GLdouble eq[4];
	float view[16];

	if( !plane )
	{
		pglDisable( GL_CLIP_PLANE0 );
		return;
	}

	for( int k = 0; k < 4; k++ )
		eq[k] = plane[k];

	Matrix4x4_ToArrayFloatGL( RI.worldviewMatrix, view );
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadMatrixf( view );
	pglClipPlane( GL_CLIP_PLANE0, eq );
	pglEnable( GL_CLIP_PLANE0 );
	pglPopMatrix();
}

// the clip plane around the whole draw of the left weapon, for a game that draws it by itself
void VR_DualOuterClip( qboolean on )
{
	vec3_t c, n;
	float eq[4];

	if( !on || !vr_dual_pass || ( vr_dual_plane.value == 0.0f && vr_dual_clip_all.value == 0.0f ) || !VR_ArmPlane( c, n ))
	{
		VR_ArmClipApply( NULL );
		return;
	}

	VectorCopy( n, eq );
	eq[3] = -DotProduct( n, c );
	VR_ArmClipApply( eq );
}

// bones: the left arm is found by bone name. vr_vm_dump_tex 2 prints them
// vr_vm_dump_tex 2: the bones of each model that is drawn as a viewmodel, once per model
qboolean VR_WantBoneDump( const char *modelname )
{
	int i;

	if( vr_vm_dump_tex.value < 2.0f )
		return false;

	for( i = 0; i < vr_dump_bones_n; i++ )
	{
		if( !Q_stricmp( vr_dump_bones_model[i], modelname ))
			return false;
	}

	if( vr_dump_bones_n < 4 )
		Q_strncpy( vr_dump_bones_model[vr_dump_bones_n++], modelname, sizeof( vr_dump_bones_model[0] ));

	vr_dump_bones_done = true;
	vr_dump_done = true;
	gEngfuncs.Con_Printf( "VR bones of %s:\n", modelname );
	return true;
}

void VR_SetHandPass( qboolean left )
{
	vr_left_pass = left;
}

qboolean VR_ViewModelBoneHidden( const char *bonename )
{
	// the weapon of the left hand in a dual wield: its right arm is hidden, the left arm holds it
	if( vr_dual_pass )
	{
		if( !Q_stricmp( bonename, "lolshel" ))
			return true;

		return VR_ListMatches( vr_dual_hide_bones.string, bonename, false );
	}

	// the right hand let go of the weapon: its arm is not on it
	if( !vr_left_pass && VR_HolsterSupport() && !Q_strnicmp( bonename, "r_", 2 ))
		return true;

	// the mirrored fist: the same parts are hidden as on the right fist (its other arm)
	if( vr_lfist_pass )
		return VR_ListMatches( vr_vm_hide_bones.string, bonename, false );

	qboolean hidden = VR_ListMatches( vr_left_pass ? vr_lhand_hide_bones.string : vr_vm_hide_bones.string, bonename, false );

	// a loose shell part of the shotgun model
	if( !Q_stricmp( bonename, "lolshel" ))
		return true;

	// the flare model has a loose part (Object01) that floats beside it
	if( VR_ContainsNoCase( vr_tune_model, "flare" ) && !Q_stricmp( bonename, "Object01" ))
		return true;

	// a weapon the game holds in the left hand: show its left arm (mirrored it becomes the right one), hide the other.
	// What you put in vr_vm_hide_bones still hides those parts, only the default left arm entry is left out here
	if( !vr_left_pass && VR_ViewModelMirror( ))
	{
		char list[256], *p;

		Q_strncpy( list, vr_vm_hide_bones.string, sizeof( list ));
		while(( p = Q_strstr( list, "^l_" )) != NULL )
			memmove( p, p + 3, Q_strlen( p + 3 ) + 1 );

		hidden = !Q_strnicmp( bonename, "r_", 2 ) || ( list[0] && list[0] != '+' && VR_ListMatches( list, bonename, false ));
	}

	return VR_ReloadBoneHidden( vr_left_pass, bonename, hidden );
}

const char *VR_LeftHandModel( void )
{
	return vr_lhand_model.string;
}

float VR_GetLeftHandScale( void )
{
	return bound( 0.1f, vr_lh_scale.value, 4.0f );
}

// the universal left hand: the left arm of a viewmodel, at the left controller
/*
===============
VR_TurnFrame

Turns a frame (forward, left, up) around its own axes, and every vector in carried[] with it: first yaw around its up axis, then pitch
around its left axis, then roll around its forward axis. The order and the signs are those of the weapon in the right hand
(vr_vm_pitch / yaw / roll): positive pitch is the nose going down, positive yaw turns to the left, positive roll lifts the left side.

Adding pitch / yaw / roll to the Euler angles of the controller turns the object around the axes of the WORLD instead: a yaw added to
a hand that points downwards swings it around in a circle, and the more the hand is tilted the less the numbers mean what they say.
===============
*/
void VR_TurnFrame( vec3_t frame[3], vec3_t carried[3], float pitch, float yaw, float roll )
{
	int i;

	if( yaw )
	{
		for( i = 0; i < 2; i++ ) VR_RotateAxis( frame[i], frame[2], yaw );
		for( i = 0; i < 3; i++ ) VR_RotateAxis( carried[i], frame[2], yaw );
	}

	if( pitch )
	{
		VR_RotateAxis( frame[0], frame[1], pitch );
		VR_RotateAxis( frame[2], frame[1], pitch );
		for( i = 0; i < 3; i++ ) VR_RotateAxis( carried[i], frame[1], pitch );
	}

	if( roll )
	{
		VR_RotateAxis( frame[1], frame[0], roll );
		VR_RotateAxis( frame[2], frame[0], roll );
		for( i = 0; i < 3; i++ ) VR_RotateAxis( carried[i], frame[0], roll );
	}
}

// entity angles of an orientation. the game stores the pitch of a model negated
void VR_AxesToAngles( const vec3_t f, const vec3_t l, const vec3_t u, vec3_t angles )
{
	float xy = sqrt( f[0] * f[0] + f[1] * f[1] );

	angles[PITCH] = -RAD2DEG( atan2( -f[2], xy ));
	angles[YAW] = xy > 0.0001f ? RAD2DEG( atan2( f[1], f[0] )) : RAD2DEG( atan2( -l[0], l[1] ));
	angles[ROLL] = RAD2DEG( atan2( l[2], u[2] ));
}

/*
===============
VR_GetLeftHandPoseAxes

The universal left hand: the left arm of a viewmodel, at the left controller. ofs = the offsets of a pose (manual reload): x y z along
the hand, then pitch yaw roll.

The pose turns the hand around the CONTROLLER: the grip offsets (the base ones and the pose's x y z) are measured in the turned frame
of the controller, so the hand pivots at the spot where it is held and stays on the controller whatever pitch and yaw are, the way
the weapon in the right hand does. With no turn the result is exactly what it always was. The hand is then drawn straight from
axes (Euler angles can not tell a hand that points up or down from a roll).
===============
*/
static qboolean vr_lh_anchor_on;
static vec3_t vr_lh_anchor;
static float vr_lh_anchor_ofs[10];
static qboolean vr_lh_frame_on;
static vec3_t vr_lh_frame[3];

/*
===============
VR_SetLeftHandAnchor

While the left hand works the bolt of a rifle it must stay on the bolt: it sits at this point (the controller's place in the pose
below is replaced by it), turns with the controller, and ofs (the pose of the "slide", vr_rl_adjust slide) puts it right on the handle.
===============
*/
void VR_SetLeftHandAnchor( const vec3_t pos, const float *ofs, const vec3_t frame[3] )
{
	if( !pos )
	{
		vr_lh_anchor_on = false;
		vr_lh_frame_on = false;
		return;
	}

	vr_lh_anchor_on = true;
	VectorCopy( pos, vr_lh_anchor );

	// with a frame (forward, left, up) the hand turns with that (the weapon), not with the wrist: on a bolt it goes with the bolt
	vr_lh_frame_on = frame != NULL;

	if( frame )
	{
		VectorCopy( frame[0], vr_lh_frame[0] );
		VectorCopy( frame[1], vr_lh_frame[1] );
		VectorCopy( frame[2], vr_lh_frame[2] );
	}

	if( ofs )
		memcpy( vr_lh_anchor_ofs, ofs, sizeof( vr_lh_anchor_ofs ));
	else memset( vr_lh_anchor_ofs, 0, sizeof( vr_lh_anchor_ofs ));
}

qboolean VR_GetLeftHandPoseAxes( vec3_t origin, vec3_t angles, const float *ofs, vec3_t axes[3] )
{
	const float *at = vr_lh_anchor_on ? vr_lh_anchor : vr.hand[0].pos;
	const float *hf = vr_lh_frame_on ? vr_lh_frame[0] : vr.hand[0].fwd;
	const float *hl = vr_lh_frame_on ? vr_lh_frame[1] : vr.hand[0].left;
	const float *hu = vr_lh_frame_on ? vr_lh_frame[2] : vr.hand[0].up;

	vec3_t C[3], M[3], q, r;
	float xy, pitch, yaw, roll;
	float o[6] = { 0, 0, 0, 0, 0, 0 };

	if( !ofs && vr_lh_anchor_on )
		ofs = vr_lh_anchor_ofs;

	if( ofs )
		memcpy( o, ofs, sizeof( o ));

	if( !vr_lhand.value || !vr.in_eye_pass || !vr.hand[0].valid )
		return false;

	// dual wielding: the left hand holds its own weapon, the universal hand would sit on top of it
	if( vr_dual.value && !VR_HolsterHidesDual( ))
	{
		char dualmodel[64];

		if( VR_CofDualModel( dualmodel, sizeof( dualmodel )))
			return false;
	}

	xy = sqrt( hf[0] * hf[0] + hf[1] * hf[1] );
	pitch = RAD2DEG( atan2( -hf[2], xy ));
	yaw = RAD2DEG( atan2( hf[1], hf[0] ));
	roll = RAD2DEG( atan2( hl[2], hu[2] ));

	if( vr_lh_flip_roll.value )
		roll = -roll;

	// how the hand model is oriented when the pose does not turn it (Quake angles: pitch positive = down)
	VectorSet( q, pitch + vr_lh_pitch.value, yaw + vr_lh_yaw.value, roll + vr_lh_roll.value );
	AngleVectors( q, M[0], r, M[2] );
	VectorNegate( r, M[1] );

	// the controller's frame, which the pose turns the hand around
	VectorCopy( hf, C[0] );
	VectorCopy( hl, C[1] );
	VectorCopy( hu, C[2] );

	VR_TurnFrame( C, M, o[3], o[4], o[5] );

	VectorMA( at, -( vr_lh_grip_x.value + o[0] ), C[0], origin );
	VectorMA( origin, -( vr_lh_grip_y.value + o[1] ), C[1], origin );
	VectorMA( origin, -( vr_lh_grip_z.value + o[2] ), C[2], origin );

	VectorCopy( M[0], axes[0] );
	VectorCopy( M[1], axes[1] );
	VectorCopy( M[2], axes[2] );

	if( o[3] || o[4] || o[5] )
		VR_AxesToAngles( M[0], M[1], M[2], angles );
	else VectorSet( angles, -q[PITCH], q[YAW], q[ROLL] );

	// the hand is stopped by walls and pushed by the other hand (gl_vr_melee.c); on a bolt it goes with the weapon, which is pushed itself
	if( !vr_lh_anchor_on )
	{
		vec3_t pb;

		VR_MeleePushback( 0, pb );
		VectorAdd( origin, pb, origin );
	}

	return true;
}

/*
===============
VR_LeftHandPoseAt

The same pose as VR_GetLeftHandPoseAxes, for a hand at a place of our choosing (at), turned like a frame (forward, left, up): where the
model of the left hand sits then. The magazine that was thrown out of the gun is drawn in the pose of a hand that holds it, and that hand is at the magazine well.
===============
*/
void VR_LeftHandPoseAt( const vec3_t at, const vec3_t frame[3], const float *ofs, vec3_t origin, vec3_t angles )
{
	vec3_t C[3], M[3], q, r;
	float o[6] = { 0, 0, 0, 0, 0, 0 }, xy, pitch, yaw, roll;

	if( ofs )
		memcpy( o, ofs, sizeof( o ));

	xy = sqrt( frame[0][0] * frame[0][0] + frame[0][1] * frame[0][1] );
	pitch = RAD2DEG( atan2( -frame[0][2], xy ));
	yaw = RAD2DEG( atan2( frame[0][1], frame[0][0] ));
	roll = RAD2DEG( atan2( frame[1][2], frame[2][2] ));

	if( vr_lh_flip_roll.value )
		roll = -roll;

	VectorSet( q, pitch + vr_lh_pitch.value, yaw + vr_lh_yaw.value, roll + vr_lh_roll.value );
	AngleVectors( q, M[0], r, M[2] );
	VectorNegate( r, M[1] );

	VectorCopy( frame[0], C[0] );
	VectorCopy( frame[1], C[1] );
	VectorCopy( frame[2], C[2] );
	VR_TurnFrame( C, M, o[3], o[4], o[5] );

	VectorMA( at, -( vr_lh_grip_x.value + o[0] ), C[0], origin );
	VectorMA( origin, -( vr_lh_grip_y.value + o[1] ), C[1], origin );
	VectorMA( origin, -( vr_lh_grip_z.value + o[2] ), C[2], origin );

	if( o[3] || o[4] || o[5] )
		VR_AxesToAngles( M[0], M[1], M[2], angles );
	else VectorSet( angles, -q[PITCH], q[YAW], q[ROLL] );
}

qboolean VR_GetLeftHandPoseOfs( vec3_t origin, vec3_t angles, const float *ofs )
{
	vec3_t axes[3];

	return VR_GetLeftHandPoseAxes( origin, angles, ofs, axes );
}

// the left hand model as a right hand: the same grip and turn numbers, mirrored. The left controller is stood in for by the
// mirrored right one meanwhile, so that the arm is cut where it belongs
static vr_hand_t vr_right_saved;

qboolean VR_RightEmptyBegin( vec3_t origin, vec3_t angles, vec3_t axes[3] )
{
	const vr_hand_t *h = &vr_real_right;
	vec3_t q, right;
	float pitch, yaw, roll;

	if( !vr_lhand.value || !vr.in_eye_pass || !h->valid )
		return false;

	pitch = RAD2DEG( atan2( -h->fwd[2], sqrt( h->fwd[0] * h->fwd[0] + h->fwd[1] * h->fwd[1] )));
	yaw = RAD2DEG( atan2( h->fwd[1], h->fwd[0] ));
	roll = RAD2DEG( atan2( h->left[2], h->up[2] ));
	VectorSet( q, pitch + vr_lh_pitch.value, yaw - vr_lh_yaw.value,
		( vr_lh_flip_roll.value ? -roll : roll ) - vr_lh_roll.value );
	AngleVectors( q, axes[0], right, axes[2] );
	VectorNegate( right, axes[1] );

	VectorMA( h->pos, -vr_lh_grip_x.value, h->fwd, origin );
	VectorMA( origin, vr_lh_grip_y.value, h->left, origin );
	VectorMA( origin, -vr_lh_grip_z.value, h->up, origin );
	VectorSet( angles, -q[PITCH], q[YAW], q[ROLL] );

	vr_right_saved = vr.hand[0];
	vr.hand[0] = *h;
	VectorNegate( h->left, vr.hand[0].left );
	return true;
}

// the left fist's hold worked out from the right controller and reflected in that hand's own middle plane: a right fist
qboolean VR_RightFistBegin( vec3_t origin, vec3_t angles, vec3_t axes[3], float *scale )
{
	const vr_hand_t h = vr_real_right, left = vr.hand[0];
	vec3_t d;
	qboolean ok;

	if( !vr.in_eye_pass || !h.valid )
		return false;

	vr.hand[0] = h;
	ok = VR_GetLeftFistPose( origin, axes[0], axes[1], axes[2], scale );
	vr.hand[0] = left;

	if( !ok )
		return false;

	VectorSubtract( origin, h.pos, d );
	VectorMA( origin, -2.0f * DotProduct( d, h.left ), h.left, origin );

	for( int i = 0; i < 3; i++ )
		VectorMA( axes[i], -2.0f * DotProduct( axes[i], h.left ), h.left, axes[i] );

	VectorSet( angles, RAD2DEG( atan2( -axes[0][2], sqrt( axes[0][0] * axes[0][0] + axes[0][1] * axes[0][1] ))),
		RAD2DEG( atan2( axes[0][1], axes[0][0] )), RAD2DEG( atan2( axes[1][2], axes[2][2] )));

	// for the arm's cut, as with the open hand
	vr_right_saved = left;
	vr.hand[0] = h;
	VectorNegate( h.left, vr.hand[0].left );
	return true;
}

void VR_RightEmptyEnd( void )
{
	vr.hand[0] = vr_right_saved;
}

qboolean VR_GetLeftHandPose( vec3_t origin, vec3_t angles )
{
	return VR_GetLeftHandPoseOfs( origin, angles, NULL );
}

// a controller's position and basis in the game world (game units), for the reload system
qboolean VR_GetHandBasis( int hand, vec3_t pos, vec3_t fwd, vec3_t left, vec3_t up )
{
	if( hand < 0 || hand > 1 || !vr.hand[hand].valid )
		return false;

	VectorCopy( vr.hand[hand].pos, pos );
	VectorCopy( vr.hand[hand].fwd, fwd );
	VectorCopy( vr.hand[hand].left, left );
	VectorCopy( vr.hand[hand].up, up );
	return true;
}

qboolean VR_GetRealHandBasis( int hand, vec3_t pos, vec3_t fwd, vec3_t left, vec3_t up )
{
	const vr_hand_t *h = hand == 1 ? &vr_real_right : &vr.hand[0];

	if( hand < 0 || hand > 1 || !h->valid )
		return false;

	VectorCopy( h->pos, pos );
	VectorCopy( h->fwd, fwd );
	VectorCopy( h->left, left );
	VectorCopy( h->up, up );
	return true;
}

// how the weapon sits in relation to the left hand, seen from that hand: [0] where the right hand is, [1..3] the
// directions that turn the weapon
qboolean VR_SupportCapture( vec3_t rel[4] )
{
	vec3_t axis[3], d;

	if( !vr.hand[0].valid || !vr.hand[1].valid )
		return false;

	VectorCopy( vr.hand[1].fwd, axis[0] );
	VectorCopy( vr.hand[1].left, axis[1] );
	VectorCopy( vr.hand[1].up, axis[2] );
	VR_TwoHandBasis( axis[0], axis[1], axis[2] );
	VectorSubtract( vr.hand[1].pos, vr.hand[0].pos, d );
	VectorSet( rel[0], DotProduct( d, vr.hand[0].fwd ), DotProduct( d, vr.hand[0].left ), DotProduct( d, vr.hand[0].up ));

	for( int k = 0; k < 3; k++ )
		VectorSet( rel[k + 1], DotProduct( axis[k], vr.hand[0].fwd ), DotProduct( axis[k], vr.hand[0].left ), DotProduct( axis[k], vr.hand[0].up ));

	return true;
}

void VR_GetHeadGame( vec3_t pos, float *yaw )
{
	VectorCopy( vr.head_game, pos );
	*yaw = vr.head_game_yaw;
}

qboolean VR_ViewModelFrozen( void )
{
	static cvar_t *whip;

	if( !whip )
		whip = gEngfuncs.pfnGetCvarPointer( "vr_in_whip" );

	// melee weapons, and any weapon while you pistol whip: your own arm does the swinging
	if( vr_vm_nofreeze )
		return whip && whip->value > 0.5f;

	return ( vr_vm_melee && vr_melee_freeze.value ) || vr_vm_static || ( whip && whip->value > 0.5f );
}

qboolean VR_ViewModelLock( int *seq, float *frame )
{
	if( vr_vm_lock_seq.value < 0.0f )
	{
		// empty hand: the fist is shown in one fixed pose, not in whatever frame its animation is on
		if( vr_empty_hand_seq.value >= 0.0f && VR_ContainsNoCase( vr_tune_model, "v_actions" ))
		{
			*seq = (int)vr_empty_hand_seq.value;
			*frame = vr_empty_hand_frame.value;
			return true;
		}

		return false;
	}

	*seq = (int)vr_vm_lock_seq.value;
	*frame = vr_vm_lock_frame.value;
	return true;
}

// weapons that hold still are shown in their idle pose: the same hand position every time
qboolean VR_IsIdleLabel( const char *label )
{
	return VR_ContainsNoCase( label, "idle" );
}

// some GL calls made on our behalf (SteamVR) can leave an error behind, which the engine then blames on the next texture it loads
void VR_DrainGLErrors( void )
{
	int i;

	for( i = 0; i < 8; i++ )
	{
		if( pglGetError() == GL_NO_ERROR )
			break;
	}
}

qboolean VR_FrameDone( void )
{
	return vr.frame_done;
}

qboolean VR_GetHandPose( int hand, float m[3][4], uint32_t *device )
{
	uint32_t dev = VR_InputGetDevice( hand );

	if( dev >= VR_MAX_DEVICES || !vr.poses[dev].bPoseIsValid )
		return false;

	memcpy( m, vr.poses[dev].mDeviceToAbsoluteTracking.m, sizeof( float ) * 12 );
	*device = dev;
	return true;
}

/*
=================
Per-weapon settings. The values of the weapon cvars when the first weapon shows up are the defaults.
When you switch weapons they are restored, then vr_weapon_<model>.cfg is run if it exists.
"vr_weapon_save" writes that file for the weapon you are holding.
=================
*/
extern convar_t vr_rl_grip_radius, vr_rl_grip_x, vr_rl_grip_y, vr_rl_grip_z;

static convar_t *vr_tune_vars[] =
{
	&vr_vm_grip_x, &vr_vm_grip_y, &vr_vm_grip_z, &vr_vm_pitch, &vr_vm_yaw,
	&vr_vm_roll, &vr_vm_flip_roll, &vr_vm_scale, &vr_hand_pitch, &vr_vm_arm_cut, &vr_vm_cut_pitch, &vr_vm_cut_yaw, &vr_cut_end,
	&vr_light_x, &vr_light_y, &vr_light_z, &vr_scope_x, &vr_scope_y, &vr_scope_z, &vr_scope_radius, &vr_scope_fov,
	&vr_light_pitch, &vr_light_yaw, &vr_vm_mirror, &vr_aim_pitch, &vr_aim_yaw, &vr_anim_mask, &vr_rl_grip_radius, &vr_rl_grip_x, &vr_rl_grip_y, &vr_rl_grip_z, &vr_muzzle_x, &vr_muzzle_y, &vr_muzzle_z,
	// the cut of the left hand gripping the weapon (sniper rifle, M4...): saved per weapon with vr_weapon_save
	&vr_lh_arm_cut, &vr_lh_cut_pitch, &vr_lh_cut_yaw,
	&vr_grip_arm_cut, &vr_grip_arm_cut_pitch, &vr_grip_arm_cut_yaw,
	// the weapon collider (gl_vr_melee.c): saved per weapon, pistol whip boxes of guns included
	&vr_hb_x, &vr_hb_y, &vr_hb_z, &vr_hb_sx, &vr_hb_sy, &vr_hb_sz, &vr_hb_pitch, &vr_hb_yaw, &vr_hb_roll, &vr_hb_dmg, &vr_hb_melee
};

#define VR_TUNE_COUNT ( (int)( sizeof( vr_tune_vars ) / sizeof( vr_tune_vars[0] )))

static float vr_tune_base[64];
static qboolean vr_tune_have_base;

// "models/weapons/glock/v_glock.mdl" -> "v_glock"
static void VR_ModelBaseName( const char *modelname, char *out, size_t size )
{
	const char *base = modelname, *p;
	size_t n = 0;

	for( p = modelname; *p; p++ )
	{
		if( *p == '/' || *p == '\\' )
			base = p + 1;
	}

	while( *base && *base != '.' && n < size - 1 )
		out[n++] = *base++;

	out[n] = 0;
}

static void VR_WeaponFileName( const char *modelname, char *out, size_t size )
{
	char name[48];

	VR_ModelBaseName( modelname, name, sizeof( name ));
	Q_snprintf( out, size, "vr_weapon_%s.cfg", name );
}

// the settings every weapon starts from: the defaults in this file. a weapon without a saved file gets exactly these
static void VR_CaptureTuneDefaults( void )
{
	int i;

	if( vr_tune_have_base )
		return;

	for( i = 0; i < VR_TUNE_COUNT; i++ )
		vr_tune_base[i] = Q_atof( vr_tune_vars[i]->string );

	vr_tune_have_base = true;
}

// built-in weapon profiles (the defaults for every install). A file vr_weapon_<model>.cfg in the game folder still overrides them.
static const char *vr_builtin_profiles[][2] =
{
	{ "v_actions", "vr_vm_grip_x -12\nvr_vm_grip_y -20\nvr_vm_grip_z -11\nvr_vm_pitch -70\nvr_vm_yaw 80\nvr_vm_roll -10\nvr_vm_flip_roll 0\nvr_vm_scale 0.19\nvr_hand_pitch 60\nvr_vm_arm_cut 5.6\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 12\nvr_rl_grip_x 6\nvr_rl_grip_y 0\nvr_rl_grip_z 0\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_grip_arm_cut 1\nvr_grip_arm_cut_pitch 0\nvr_grip_arm_cut_yaw 0\nvr_hb_x -2.5\nvr_hb_y 2\nvr_hb_z 0\nvr_hb_sx 5\nvr_hb_sy 5\nvr_hb_sz 5\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_axe", "vr_vm_grip_x 10\nvr_vm_grip_y -6\nvr_vm_grip_z -1\nvr_vm_pitch 40\nvr_vm_yaw 20\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.65\nvr_hand_pitch 60\nvr_vm_arm_cut 6\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 6\nvr_rl_grip_x 12\nvr_rl_grip_y -6\nvr_rl_grip_z -8\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_hb_x 2\nvr_hb_y -0.673873\nvr_hb_z -3\nvr_hb_sx 6.96356\nvr_hb_sy 3.38315\nvr_hb_sz 15.2843\nvr_hb_pitch -20\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_booklazer", "vr_vm_grip_x 14\nvr_vm_grip_y -8\nvr_vm_grip_z -7\nvr_vm_pitch 40\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.45\nvr_hand_pitch 60\nvr_vm_arm_cut 5\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 40\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 8\nvr_rl_grip_x 12\nvr_rl_grip_y 4\nvr_rl_grip_z -7\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_hb_x 1\nvr_hb_y 8.24962\nvr_hb_z 0\nvr_hb_sx 3\nvr_hb_sy 14\nvr_hb_sz 10\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_branch", "vr_vm_grip_x 13\nvr_vm_grip_y -6.5\nvr_vm_grip_z -8\nvr_vm_pitch 7\nvr_vm_yaw 0\nvr_vm_roll 70\nvr_vm_flip_roll 0\nvr_vm_scale 0.18\nvr_hand_pitch 60\nvr_vm_arm_cut 6\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0\nvr_scope_y 0\nvr_scope_z 3\nvr_scope_radius 1.2\nvr_scope_fov 10\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\n" },
	{ "v_camera", "vr_vm_grip_x 10\nvr_vm_grip_y -5\nvr_vm_grip_z -3\nvr_vm_pitch 60\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_aim_pitch 70\nvr_vm_scale 0.02\nvr_hand_pitch 60\nvr_vm_arm_cut 7\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_rl_grip_radius 10\nvr_rl_grip_x 12\nvr_rl_grip_y 0\nvr_rl_grip_z -4\n\nvr_anim_mask 8\n" },
	{ "v_flare", "vr_vm_grip_x 12\nvr_vm_grip_y -4\nvr_vm_grip_z -5\nvr_vm_pitch 0\nvr_vm_yaw 10\nvr_vm_roll 60\nvr_vm_flip_roll 0\nvr_vm_scale 0.5\nvr_hand_pitch 60\nvr_vm_arm_cut 7\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_muzzle_x -4\nvr_muzzle_y 2\nvr_muzzle_z -12\n" },
	{ "v_flashlight", "vr_vm_grip_x 8\nvr_vm_grip_y -4\nvr_vm_grip_z -5\nvr_vm_pitch 100\nvr_vm_yaw 0\nvr_vm_roll 70\nvr_vm_flip_roll 0\nvr_vm_scale 1.2\nvr_hand_pitch 60\nvr_vm_arm_cut 6\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 100\nvr_light_yaw 0\nvr_vm_mirror -1\n" },
	{ "v_famas", "vr_vm_grip_x 9\nvr_vm_grip_y -3\nvr_vm_grip_z -3\nvr_vm_pitch -2\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.5\nvr_hand_pitch 60\nvr_vm_arm_cut 5.9\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 30\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 8\nvr_rl_grip_x 14\nvr_rl_grip_y -4\nvr_rl_grip_z -4\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_grip_arm_cut 1\nvr_grip_arm_cut_pitch 0\nvr_grip_arm_cut_yaw 0\nvr_hb_x 0\nvr_hb_y 0\nvr_hb_z 0\nvr_hb_sx 28.4114\nvr_hb_sy 2.52061\nvr_hb_sz 5\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_g43", "vr_vm_grip_x 4\nvr_vm_grip_y -1.5\nvr_vm_grip_z -2\nvr_vm_pitch 0\nvr_vm_yaw 2.3\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.45\nvr_hand_pitch 60\nvr_vm_arm_cut 5.9\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 30\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 8\nvr_rl_grip_x 16\nvr_rl_grip_y 0\nvr_rl_grip_z 0\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_grip_arm_cut 0.9\nvr_grip_arm_cut_pitch 0\nvr_grip_arm_cut_yaw 0\nvr_hb_x 8.59874\nvr_hb_y -0.225109\nvr_hb_z -1.04299\nvr_hb_sx 41.605\nvr_hb_sy 3.24977\nvr_hb_sz 7.259\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_glock", "vr_vm_grip_x 13\nvr_vm_grip_y -4\nvr_vm_grip_z -3\nvr_vm_pitch 0\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.5\nvr_hand_pitch 60\nvr_vm_arm_cut 5.9\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 10\nvr_rl_grip_x 12\nvr_rl_grip_y -4\nvr_rl_grip_z -4\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_grip_arm_cut 1\nvr_grip_arm_cut_pitch 0\nvr_grip_arm_cut_yaw 0\nvr_hb_x 1.92536\nvr_hb_y -0.007073\nvr_hb_z -2.10038\nvr_hb_sx 9.35443\nvr_hb_sy 2.5\nvr_hb_sz 6.74982\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_lantern", "vr_vm_grip_x 9\nvr_vm_grip_y 3\nvr_vm_grip_z -2\nvr_vm_pitch 20\nvr_vm_yaw 10\nvr_vm_roll 20\nvr_vm_flip_roll 0\nvr_vm_scale 0.45\nvr_hand_pitch 60\nvr_vm_arm_cut 7\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\n\nvr_hb_x -3.4797\nvr_hb_y 3.72992\nvr_hb_z -6.46334\nvr_hb_sx 6\nvr_hb_sy 6\nvr_hb_sz 10\nvr_hb_pitch 55\nvr_hb_yaw 0\nvr_hb_roll 45" },
	{ "v_m16", "vr_vm_grip_x 6\nvr_vm_grip_y -2.5\nvr_vm_grip_z -4\nvr_vm_pitch 0\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.45\nvr_hand_pitch 60\nvr_vm_arm_cut 5\nvr_vm_cut_pitch 30\nvr_vm_cut_yaw 0\nvr_cut_end 1\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 8\nvr_rl_grip_x 18\nvr_rl_grip_y 0\nvr_rl_grip_z 0\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_grip_arm_cut 1\nvr_grip_arm_cut_pitch 0\nvr_grip_arm_cut_yaw 0\nvr_hb_x 7.12818\nvr_hb_y -0.127651\nvr_hb_z 1.6\nvr_hb_sx 38.8224\nvr_hb_sy 3.1589\nvr_hb_sz 3\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_mobile", "vr_vm_grip_x 8\nvr_vm_grip_y -4\nvr_vm_grip_z 2\nvr_vm_pitch 0\nvr_vm_yaw -60\nvr_vm_roll -40\nvr_vm_flip_roll 0\nvr_vm_scale 0.6\nvr_hand_pitch 60\nvr_vm_arm_cut 6\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch -10\nvr_light_yaw -80\nvr_vm_mirror -1\n\nvr_hb_x 0\nvr_hb_y 0\nvr_hb_z -4\nvr_hb_sx 4\nvr_hb_sy 4\nvr_hb_sz 5\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0" },
	{ "v_mp5", "vr_vm_grip_x 10\nvr_vm_grip_y -4\nvr_vm_grip_z -5\nvr_vm_pitch 5\nvr_vm_yaw -4\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.4\nvr_hand_pitch 60\nvr_vm_arm_cut 5\nvr_vm_cut_pitch 20\nvr_vm_cut_yaw 50\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 8\nvr_rl_grip_x 20\nvr_rl_grip_y -4\nvr_rl_grip_z -4\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_grip_arm_cut 1\nvr_grip_arm_cut_pitch 0\nvr_grip_arm_cut_yaw 0\nvr_hb_x 3.97768\nvr_hb_y 0.991284\nvr_hb_z 1\nvr_hb_sx 20.4295\nvr_hb_sy 3.40648\nvr_hb_sz 5\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_nightstick", "vr_vm_grip_x 8\nvr_vm_grip_y -3\nvr_vm_grip_z -3\nvr_vm_pitch 95\nvr_vm_yaw -150\nvr_vm_roll -90\nvr_vm_flip_roll 0\nvr_vm_scale 0.45\nvr_hand_pitch 60\nvr_vm_arm_cut 5\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\n\nvr_hb_x 3\nvr_hb_y -5\nvr_hb_z -2\nvr_hb_sx 18\nvr_hb_sy 5\nvr_hb_sz 3\nvr_hb_pitch 30\nvr_hb_yaw -110\nvr_hb_roll 0" },
	{ "v_p345", "vr_vm_grip_x 14\nvr_vm_grip_y -4\nvr_vm_grip_z -3\nvr_vm_pitch 0\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.5\nvr_hand_pitch 60\nvr_vm_arm_cut 6\nvr_rl_grip_radius 10\nvr_rl_grip_x 12\nvr_rl_grip_y -4\nvr_rl_grip_z -4\n" },
	{ "v_revolver", "vr_vm_grip_x 13\nvr_vm_grip_y -4\nvr_vm_grip_z -3\nvr_vm_pitch 0\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.5\nvr_hand_pitch 60\nvr_vm_arm_cut 6\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_rl_grip_radius 10\nvr_rl_grip_x 12\nvr_rl_grip_y -4\nvr_rl_grip_z -4\n" },
	{ "v_rifle", "vr_vm_grip_x 3\nvr_vm_grip_y -2\nvr_vm_grip_z -3\nvr_vm_pitch 0\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.3\nvr_hand_pitch 60\nvr_vm_arm_cut 5.2\nvr_vm_cut_pitch 30\nvr_vm_cut_yaw 30\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 10\nvr_rl_grip_x 14\nvr_rl_grip_y -2\nvr_rl_grip_z 0\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_grip_arm_cut 1\nvr_grip_arm_cut_pitch 0\nvr_grip_arm_cut_yaw 0\nvr_hb_x 10.5231\nvr_hb_y -0.607044\nvr_hb_z 0\nvr_hb_sx 44.4722\nvr_hb_sy 2.94202\nvr_hb_sz 3\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_shotgun", "vr_vm_grip_x 5\nvr_vm_grip_y -3\nvr_vm_grip_z -4\nvr_vm_pitch 0\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.5\nvr_hand_pitch 60\nvr_vm_arm_cut 6\nvr_vm_cut_pitch 10\nvr_vm_cut_yaw 40\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 10\nvr_rl_grip_x 20\nvr_rl_grip_y -4\nvr_rl_grip_z 0\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_grip_arm_cut 1\nvr_grip_arm_cut_pitch 0\nvr_grip_arm_cut_yaw 0\nvr_hb_x 6.6\nvr_hb_y -0.4\nvr_hb_z 0\nvr_hb_sx 36.9664\nvr_hb_sy 2.5\nvr_hb_sz 2\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_sledgehammer", "vr_vm_grip_x 11\nvr_vm_grip_y -6\nvr_vm_grip_z -3\nvr_vm_pitch 40\nvr_vm_yaw 0\nvr_vm_roll -40\nvr_vm_flip_roll 0\nvr_vm_scale 0.6\nvr_hand_pitch 60\nvr_vm_arm_cut 7\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_rl_grip_radius 8\nvr_rl_grip_x 12\nvr_rl_grip_y 0\nvr_rl_grip_z -6\n\nvr_hb_x -0.700295\nvr_hb_y 2.93128\nvr_hb_z -1.80988\nvr_hb_sx 8.38541\nvr_hb_sy 4\nvr_hb_sz 14.5358\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 40" },
	{ "v_switchblade", "vr_vm_grip_x 12\nvr_vm_grip_y -3\nvr_vm_grip_z -4.5\nvr_vm_pitch 0\nvr_vm_yaw 20\nvr_vm_roll 70\nvr_vm_flip_roll 0\nvr_vm_scale 0.45\nvr_hand_pitch 60\nvr_vm_arm_cut 5\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\n" },
	{ "v_syringe", "vr_vm_grip_x 13\nvr_vm_grip_y -3\nvr_vm_grip_z -3\nvr_vm_pitch 50\nvr_vm_yaw 20\nvr_vm_roll 70\nvr_vm_flip_roll 0\nvr_vm_scale 0.7\nvr_hand_pitch 60\nvr_vm_arm_cut 6\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 0\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\n" },
	{ "v_vp70", "vr_vm_grip_x 16\nvr_vm_grip_y -4\nvr_vm_grip_z -3\nvr_vm_pitch 0\nvr_vm_yaw 0\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.5\nvr_hand_pitch 60\nvr_vm_arm_cut 6\nvr_vm_cut_pitch 0\nvr_vm_cut_yaw 20\nvr_light_x 6\nvr_light_y 0\nvr_light_z 0\nvr_scope_x 0.4\nvr_scope_y -0.3\nvr_scope_z 2.5\nvr_scope_radius 0.4\nvr_scope_fov 2\nvr_light_pitch 0\nvr_light_yaw 0\nvr_vm_mirror -1\nvr_aim_pitch 0\nvr_aim_yaw 0\nvr_anim_mask 0\nvr_rl_grip_radius 10\nvr_rl_grip_x 16\nvr_rl_grip_y -4\nvr_rl_grip_z -4\nvr_muzzle_x 0\nvr_muzzle_y 0\nvr_muzzle_z 0\nvr_lh_arm_cut 6.6\nvr_lh_cut_pitch 30\nvr_lh_cut_yaw 0\nvr_grip_arm_cut 1\nvr_grip_arm_cut_pitch 0\nvr_grip_arm_cut_yaw 0\nvr_hb_x -6.06775\nvr_hb_y -0.349733\nvr_hb_z -2.39412\nvr_hb_sx 24.1243\nvr_hb_sy 2.5\nvr_hb_sz 6.96905\nvr_hb_pitch 0\nvr_hb_yaw 0\nvr_hb_roll 0\nvr_hb_dmg 1\nvr_hb_melee -1\n" },
	{ "v_wheelchair_browning", "vr_vm_grip_x 17\nvr_vm_grip_y -4\nvr_vm_grip_z -4\nvr_vm_pitch 0\nvr_vm_yaw -10\nvr_vm_roll 0\nvr_vm_flip_roll 0\nvr_vm_scale 0.7\nvr_hand_pitch 60\nvr_vm_arm_cut 6\n" },
};

// set the numbers of a built-in profile (cvar name and value per line)

// ---- dual wielding: the weapon in the left hand
// The game draws it itself (client.dll, its "secondary view"), so all we do is give it the pose of the left hand,
// worked out from the numbers of that weapon (the built in profile), mirrored for the left hand, plus vr_dual_*.
// Applies a saved settings file (lines of: cvar value) right away. "exec" only queues the commands, and loading a save or a
// map clears that queue, so the left and right hand positions of a weapon that was already in hand were lost after a load
static void VR_ApplyCfgFile( const char *file )
{
	fs_offset_t len = 0;
	char *data = (char *)gEngfuncs.fsapi->LoadFileMalloc( file, &len, false ), *p;

	if( !data )
		return;

	p = data;

	while( p < data + len )
	{
		char name[64], value[64];
		int n = 0;

		while( *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' ) p++;

		while( p < data + len && *p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && n < (int)sizeof( name ) - 1 )
			name[n++] = *p++;

		name[n] = 0;
		n = 0;

		while( *p == ' ' || *p == '\t' || *p == '"' ) p++;

		while( p < data + len && *p && *p != '"' && *p != '\r' && *p != '\n' && n < (int)sizeof( value ) - 1 )
			value[n++] = *p++;

		value[n] = 0;

		while( p < data + len && *p && *p != '\n' ) p++;

		if( !Q_strncmp( name, "vr_", 3 ) && value[0] && gEngfuncs.pfnGetCvarPointer( name ))
			gEngfuncs.Cvar_Set( name, value );
	}

	free( data );
}

static qboolean VR_TextNumber( const char *text, const char *key, float *out )
{
	const char *p = text;
	int n = (int)Q_strlen( key );

	while( p && *p )
	{
		if( !Q_strncmp( p, key, n ) && ( p[n] == ' ' || p[n] == '\t' ))
		{
			p += n;
			while( *p == ' ' || *p == '\t' || *p == '"' ) p++;
			*out = Q_atof( p );
			return true;
		}

		while( *p && *p != '\n' ) p++;
		while( *p == '\n' || *p == '\r' ) p++;
	}

	return false;
}

static float VR_WeaponNumber( const char *base, const char *key, float def )
{
	float v = def;
	int i;

	for( i = 0; i < (int)( sizeof( vr_builtin_profiles ) / sizeof( vr_builtin_profiles[0] )); i++ )
	{
		if( !Q_stricmp( vr_builtin_profiles[i][0], base ))
		{
			VR_TextNumber( vr_builtin_profiles[i][1], key, &v );
			break;
		}
	}

	return v;
}

// one setting of any weapon (not only the held one): from your saved file for it, else from its built-in settings
static float VR_ModelNumber( const char *model, const char *key, float def )
{
	char base[64], file[96], want[64];
	const char *p;
	byte *text;

	VR_ModelBaseName( model, base, sizeof( base ));
	def = VR_WeaponNumber( base, key, def );
	VR_WeaponFileName( model, file, sizeof( file ));

	if( !( text = gEngfuncs.fsapi->LoadFile( file, NULL, false )))
		return def;

	Q_snprintf( want, sizeof( want ), "%s ", key );

	if(( p = Q_strstr( (const char *)text, want )))
	{
		p += Q_strlen( want );

		while( *p == ' ' || *p == '"' )
			p++;

		def = Q_atof( p );
	}

	Mem_Free( text );
	return def;
}

// the left hand weapon of a dual wield has its own settings per weapon (vr_dual_x ... vr_dual_scale), saved with
// vr_weapon_save_left in vr_weaponleft_<weapon>.cfg and loaded again whenever that weapon is in the left hand

static const char *vr_dual_keys[] = { "vr_dual_x", "vr_dual_y", "vr_dual_z", "vr_dual_pitch", "vr_dual_yaw", "vr_dual_roll", "vr_dual_scale", "vr_dual_cut", "vr_dual_cut_pitch", "vr_dual_cut_yaw",
	"vr_hbl_x", "vr_hbl_y", "vr_hbl_z", "vr_hbl_sx", "vr_hbl_sy", "vr_hbl_sz", "vr_hbl_pitch", "vr_hbl_yaw", "vr_hbl_roll" };

static void VR_DualFileName( const char *model, char *out, size_t size )
{
	char base[48];

	VR_ModelBaseName( model, base, sizeof( base ));
	Q_snprintf( out, size, "vr_weaponleft_%s.cfg", base );
}

static void VR_DualLoadSettings( const char *model )
{
	char file[96], fbase[48];
	int i;

	Q_strncpy( vr_dual_model, model, sizeof( vr_dual_model ));

	// (x y z pitch yaw roll scale cut cut_pitch cut_yaw, then the box: x y z sx sy sz pitch yaw roll) the arm cut starts at 6
	// behind the wrist, and there is no box until the weapon says what it starts with (gl_vr_melee.c)
	for( i = 0; i < ARRAYSIZE( vr_dual_keys ); i++ )
		gEngfuncs.Cvar_SetValue( vr_dual_keys[i], ( i == 6 ) ? 1.0f : ( i == 7 ? 6.0f : 0.0f ));

	VR_DualFileName( model, file, sizeof( file ));
	VR_ModelBaseName( model, fbase, sizeof( fbase ));

	if( gEngfuncs.fsapi->FileExists( file, false ))
		VR_ApplyCfgFile( file );
	else
	{
		// the built-in settings of the weapons that are held differently in the left hand. The others start from the box of
		// the same weapon in the right hand
		static const struct { const char *name; float v[19]; } defaults[] =
		{
			{ "v_branch", { -2, -2, 3, 30, 0, -50, 1, 3.5f, -40, 0, -1, -2, 3, 20, 3, 3, 60, 60, 0 } },
			{ "v_nightstick", { 0, 0, 0, 0, 0, 0, 1, 5, 0, 0, 4, 4, -2, 18, 5, 3, 30, 105, 0 } },
			{ "v_switchblade", { -5, -1, 3.5f, 40, -100, -90, 1, 5, 0, 0, 2.5f, 0, -4, 10, 3, 3, 50, 10, 0 } },
		};

		for( i = 0; i < ARRAYSIZE( defaults ); i++ )
		{
			int k;

			if( Q_stricmp( fbase, defaults[i].name ))
				continue;

			for( k = 0; k < ARRAYSIZE( vr_dual_keys ) && k < 19; k++ )
				gEngfuncs.Cvar_SetValue( vr_dual_keys[k], defaults[i].v[k] );
		}
	}
}

static void VR_WeaponSaveLeft_f( void )
{
	char text[1536], file[96];
	int i, len = 0;

	if( !vr_dual_model[0] )
	{
		gEngfuncs.Con_Printf( "VR: dual wield a weapon first\n" );
		return;
	}

	for( i = 0; i < ARRAYSIZE( vr_dual_keys ); i++ )
	{
		cvar_t *cv = gEngfuncs.pfnGetCvarPointer( vr_dual_keys[i] );

		len += Q_snprintf( text + len, sizeof( text ) - len, "%s %g\n", vr_dual_keys[i], cv ? cv->value : 0.0f );
	}

	VR_DualFileName( vr_dual_model, file, sizeof( file ));

	if( gEngfuncs.fsapi->WriteFile( file, text, len ))
		gEngfuncs.Con_Printf( "VR: saved the left hand settings of %s to %s\n", vr_dual_model, file );
	else gEngfuncs.Con_Printf( S_ERROR "VR: can't write %s\n", file );
}

// ---- the left fist: a free left hand that can throw a punch is the right fist (v_actions) mirrored ----
// A number of the settings of the right fist: its saved file if there is one, else its built-in profile. The file is read
// again every two seconds at most, so a vr_weapon_save of the fist shows up without a restart
static float VR_FistNumber( const char *key, float def )
{
	static char *text;
	static double read_at = -100.0;
	double now = gp_host ? gp_host->realtime : 0.0;
	char base[48];
	float v;

	VR_ModelBaseName( vr_empty_hand.string, base, sizeof( base ));
	v = VR_WeaponNumber( base, key, def );

	if( now - read_at > 2.0 || now < read_at )
	{
		char file[96];
		fs_offset_t len = 0;

		read_at = now;
		free( text );
		VR_WeaponFileName( vr_empty_hand.string, file, sizeof( file ));
		text = (char *)gEngfuncs.fsapi->LoadFileMalloc( file, &len, false );
	}

	if( text )
		VR_TextNumber( text, key, &v );

	return v;
}

qboolean VR_LeftFistWanted( void )
{
	char model[64];

	if( !vr_lfist.value || !vr.hand[0].valid || !VR_EmptyHandName()[0] )
		return false;

	// nothing in the right hand, or one handed item (phone, flare, lantern): the left hand has nothing to do but punch
	if( !vr_vm_fists && !vr_vm_oneh )
		return false;

	// not while a weapon is in the left hand. Not whenever the game says dual wield either, whatever the mod makes of it
	if( VR_CofDualModel( model, sizeof( model )) || VR_CofDualRaw( ))
		return false;

	return true;
}

// the right fist's hold, reflected across the middle of the body, on the left controller. f, l, u are the axes of the fist
// model (the model itself is drawn mirrored: the studio renderer flips it), origin is where its origin goes
static qboolean VR_LeftFistFrame( vec3_t origin, vec3_t bf, vec3_t bl, vec3_t bu, float *scale )
{
	float gx, gy, gz, wp, wy, wr;

	if( !vr.hand[0].valid )
		return false;

	gx = bound( -40.0f, VR_FistNumber( "vr_vm_grip_x", 0.0f ) + vr_lfist_x.value, 40.0f );
	gy = bound( -40.0f, -VR_FistNumber( "vr_vm_grip_y", 0.0f ) + vr_lfist_y.value, 40.0f );
	gz = bound( -40.0f, VR_FistNumber( "vr_vm_grip_z", 0.0f ) + vr_lfist_z.value, 40.0f );
	wp = VR_FistNumber( "vr_vm_pitch", 0.0f ) + vr_lfist_pitch.value;
	wy = -VR_FistNumber( "vr_vm_yaw", 0.0f ) + vr_lfist_yaw.value;
	wr = -VR_FistNumber( "vr_vm_roll", 0.0f ) + vr_lfist_roll.value;
	*scale = VR_FistNumber( "vr_vm_scale", 0.19f ) * bound( 0.2f, vr_lfist_scale.value, 4.0f );

	VectorCopy( vr.hand[0].fwd, bf );
	VectorCopy( vr.hand[0].left, bl );
	VectorCopy( vr.hand[0].up, bu );
	VR_RotateAxis( bf, bu, wy );
	VR_RotateAxis( bl, bu, wy );
	VR_RotateAxis( bf, bl, wp );
	VR_RotateAxis( bu, bl, wp );
	VR_RotateAxis( bl, bf, wr );
	VR_RotateAxis( bu, bf, wr );

	VectorCopy( vr.hand[0].pos, origin );
	VectorMA( origin, -gx, bf, origin );
	VectorMA( origin, -gy, bl, origin );
	VectorMA( origin, -gz, bu, origin );
	return true;
}

qboolean VR_GetLeftFistPose( vec3_t origin, vec3_t f, vec3_t l, vec3_t u, float *scale )
{
	vec3_t pb;

	if( !VR_LeftFistFrame( origin, f, l, u, scale ))
		return false;

	// pushed back by the wall, bounced by what it hit (gl_vr_melee.c)
	VR_MeleePushback( 0, pb );
	VectorAdd( origin, pb, origin );
	return true;
}

// where the left fist is held and its axes, for the collider
qboolean VR_LeftFistBasis( vec3_t grip, vec3_t f, vec3_t l, vec3_t u )
{
	vec3_t origin;
	float scale;

	if( !VR_LeftFistFrame( origin, f, l, u, &scale ))
		return false;

	VectorCopy( vr.hand[0].pos, grip );
	return true;
}

int VR_EmptyHandSeq( void )
{
	return vr_empty_hand_seq.value >= 0.0f ? (int)vr_empty_hand_seq.value : 0;
}

static qboolean VR_GetDualPose( const char *model, vec3_t origin, float *vang, float *scale )
{
	char base[48];
	float gx, gy, gz, wp, wy, wr, xy, pitch, yaw, roll;
	vec3_t bf, bl, bu;

	if( !vr.in_eye_pass || !vr.hand[0].valid )
		return false;

	VR_ModelBaseName( model, base, sizeof( base ));

	gx = bound( -40.0f, VR_WeaponNumber( base, "vr_vm_grip_x", 0.0f ) + vr_dual_x.value, 40.0f );
	gy = bound( -40.0f, VR_WeaponNumber( base, "vr_vm_grip_y", 0.0f ) + vr_dual_y.value, 40.0f );
	gz = bound( -40.0f, VR_WeaponNumber( base, "vr_vm_grip_z", 0.0f ) + vr_dual_z.value, 40.0f );
	wp = VR_WeaponNumber( base, "vr_vm_pitch", 0.0f ) + vr_dual_pitch.value;
	wy = VR_WeaponNumber( base, "vr_vm_yaw", 0.0f ) + vr_dual_yaw.value;
	wr = VR_WeaponNumber( base, "vr_vm_roll", 0.0f ) + vr_dual_roll.value;

	// the other hand: the same hold, reflected across the body's middle plane (as it always was; the left hand settings
	// vr_dual_* are part of the hold that is reflected)
	gy = -gy;
	wy = -wy;
	wr = -wr;
	*scale = VR_WeaponNumber( base, "vr_vm_scale", 0.5f ) * vr_dual_scale.value;

	VectorCopy( vr.hand[0].fwd, bf );
	VectorCopy( vr.hand[0].left, bl );
	VectorCopy( vr.hand[0].up, bu );

	VR_RotateAxis( bf, bu, wy );
	VR_RotateAxis( bl, bu, wy );
	VR_RotateAxis( bf, bl, wp );
	VR_RotateAxis( bu, bl, wp );
	VR_RotateAxis( bl, bf, wr );
	VR_RotateAxis( bu, bf, wr );

	VectorCopy( vr.hand[0].pos, origin );
	VectorMA( origin, -gx, bf, origin );
	VectorMA( origin, -gy, bl, origin );
	VectorMA( origin, -gz, bu, origin );

	{
		vec3_t pb;

		VR_MeleePushback( 0, pb );
		VectorAdd( origin, pb, origin );
	}

	xy = sqrt( bf[0] * bf[0] + bf[1] * bf[1] );
	pitch = RAD2DEG( atan2( -bf[2], xy ));
	yaw = RAD2DEG( atan2( bf[1], bf[0] ));
	roll = RAD2DEG( atan2( bl[2], bu[2] ));

	// the game's view angles: pitch positive looks down. It turns them into the entity angles itself
	vang[0] = pitch;
	vang[1] = yaw;
	vang[2] = roll;
	return true;
}

// the axes of the weapon in a hand, and where the hand holds it (the collider is measured from there). hand 1 = right,
// hand 0 = the weapon of the left hand in a dual wield. Same rotations as the weapon is drawn with
qboolean VR_WeaponBasis( int hand, vec3_t grip, vec3_t f, vec3_t l, vec3_t u )
{
	if( hand == 1 )
	{
		float rp, ry, rr;
		const float *rlo = VR_ReloadRightOffsets();

		if( !vr.hand[1].valid )
			return false;

		rp = rlo[3]; ry = rlo[4]; rr = rlo[5];

		if( !VR_TwoHandBasis( f, l, u ))
		{
			VectorCopy( vr.hand[1].fwd, f );
			VectorCopy( vr.hand[1].left, l );
			VectorCopy( vr.hand[1].up, u );
		}

		if( vr_vm_rot_local.value )
		{
			float rolloff = vr_vm_roll.value + rr;

			VR_RotateAxis( f, u, vr_vm_yaw.value + ry );
			VR_RotateAxis( l, u, vr_vm_yaw.value + ry );
			VR_RotateAxis( f, l, vr_vm_pitch.value + rp );
			VR_RotateAxis( u, l, vr_vm_pitch.value + rp );

			if( vr_vm_flip_roll.value )
				rolloff = -rolloff;

			VR_RotateAxis( l, f, rolloff );
			VR_RotateAxis( u, f, rolloff );
		}

		VectorCopy( vr.hand[1].pos, grip );
		return true;
	}
	else
	{
		char model[64], base[48];
		float wp, wy, wr;

		if( !vr.hand[0].valid || !VR_CofDualModel( model, sizeof( model )))
			return false;

		VR_ModelBaseName( model, base, sizeof( base ));
		wp = VR_WeaponNumber( base, "vr_vm_pitch", 0.0f ) + vr_dual_pitch.value;
		wy = -( VR_WeaponNumber( base, "vr_vm_yaw", 0.0f ) + vr_dual_yaw.value );
		wr = -( VR_WeaponNumber( base, "vr_vm_roll", 0.0f ) + vr_dual_roll.value );

		VectorCopy( vr.hand[0].fwd, f );
		VectorCopy( vr.hand[0].left, l );
		VectorCopy( vr.hand[0].up, u );
		VR_RotateAxis( f, u, wy );
		VR_RotateAxis( l, u, wy );
		VR_RotateAxis( f, l, wp );
		VR_RotateAxis( u, l, wp );
		VR_RotateAxis( l, f, wr );
		VR_RotateAxis( u, f, wr );
		VectorCopy( vr.hand[0].pos, grip );
		return true;
	}
}

float VR_WorldScale( void )
{
	return vr_worldscale.value;
}

qboolean VR_IsMeleeModel( const char *base )
{
	return VR_ListMatches( vr_melee_models.string, base, true );
}

// the muzzle flash of the left gun: the game draws none for it, so a short soft star is drawn in front of the left hand
static void VR_DrawDualFlash( void )
{
	float proj[16], view[16], k;
	double now = gp_cl ? gp_cl->time : 0.0;
	vec3_t c, p;
	int i;

	if( now > vr_dual_flash_until || !vr.hand[0].valid )
		return;

	k = bound( 0.0f, (float)( vr_dual_flash_until - now ) / 0.07f, 1.0f );
	VectorMA( vr.hand[0].pos, vr_dual_muzzle.value, vr.hand[0].fwd, c );

	Matrix4x4_ToArrayFloatGL( RI.projectionMatrix, proj );
	Matrix4x4_ToArrayFloatGL( RI.worldviewMatrix, view );

	pglPushAttrib( GL_ALL_ATTRIB_BITS );

	// the game's renderer leaves its shader programs and textures on: with them the flash was drawn invisibly
	pglDisable( 0x8620 );	// GL_VERTEX_PROGRAM_ARB
	pglDisable( 0x8804 );	// GL_FRAGMENT_PROGRAM_ARB

	if( pglUseProgramObjectARB )
		pglUseProgramObjectARB( 0 );

	GL_CleanupAllTextureUnits();
	pglDisable( GL_CLIP_PLANE0 );
	pglDisable( GL_STENCIL_TEST );
	pglDisable( GL_FOG );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

	pglMatrixMode( GL_PROJECTION );
	pglPushMatrix();
	pglLoadMatrixf( proj );
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadMatrixf( view );

	pglDisable( GL_TEXTURE_2D );
	pglDisable( GL_CULL_FACE );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_DEPTH_TEST );
	pglEnable( GL_BLEND );
	pglBlendFunc( GL_SRC_ALPHA, GL_ONE );
	pglDepthMask( GL_FALSE );

	pglBegin( GL_TRIANGLE_FAN );
	pglColor4f( 1.0f, 0.95f, 0.65f, k );
	pglVertex3fv( c );

	for( i = 0; i <= 16; i++ )
	{
		float a = (float)i * ( M_PI_F * 2.0f / 16.0f ), r = ( i & 1 ) ? 1.5f : 4.5f;

		VectorMA( c, cos( a ) * r, RI.vright, p );
		VectorMA( p, sin( a ) * r, RI.vup, p );
		pglColor4f( 1.0f, 0.55f, 0.15f, 0.0f );
		pglVertex3fv( p );
	}

	pglEnd();

	pglMatrixMode( GL_MODELVIEW );
	pglPopMatrix();
	pglMatrixMode( GL_PROJECTION );
	pglPopMatrix();
	pglMatrixMode( GL_MODELVIEW );
	pglPopAttrib();
}


// vr_ui_probe: run it while the UI is black. It prints what the window holds (alpha 0 = transparent, as it should be) and
// the GL state, so the cause can be found
static int vr_probe_frames;

static void VR_UIProbe_f( void )
{
	vr_probe_frames = 500;
	gEngfuncs.Con_Printf( "VR probe: close the console; in about five seconds the window is measured\n" );
}

void VR_UIProbe( void )
{
	static const float at[5][2] = { { 0.5f, 0.5f }, { 0.1f, 0.1f }, { 0.9f, 0.1f }, { 0.1f, 0.9f }, { 0.9f, 0.9f } };
	GLubyte px[4];
	GLint fbo = 0, prog = 0, tmu = 0, rb = 0, db = 0;
	GLboolean mask[4], blend, scissor, depth;
	GLfloat clear[4];
	int i, w = gpGlobals->width, h = gpGlobals->height;

	if( vr_probe_frames <= 0 || --vr_probe_frames > 0 )
		return;

	if( !pglGetBooleanv || !pglGetFloatv || !pglIsEnabled || !pglReadPixels )
	{
		gEngfuncs.Con_Printf( "VR probe: this OpenGL does not offer what the probe needs\n" );
		return;
	}

	pglGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
	pglGetIntegerv( 0x8B8D, &prog );	// GL_CURRENT_PROGRAM
	pglGetIntegerv( GL_ACTIVE_TEXTURE_ARB, &tmu );
	pglGetIntegerv( GL_READ_BUFFER, &rb );
	pglGetIntegerv( GL_DRAW_BUFFER, &db );
	pglGetBooleanv( GL_COLOR_WRITEMASK, mask );
	pglGetFloatv( GL_COLOR_CLEAR_VALUE, clear );
	blend = pglIsEnabled( GL_BLEND );
	scissor = pglIsEnabled( GL_SCISSOR_TEST );
	depth = pglIsEnabled( GL_DEPTH_TEST );

	gEngfuncs.Con_Printf( "VR probe: framebuffer %d, program %d, texture unit %d, read buffer 0x%x, draw buffer 0x%x\n", fbo, prog, tmu - GL_TEXTURE0_ARB, rb, db );
	gEngfuncs.Con_Printf( "VR probe: color mask %d%d%d%d, clear color %.2f %.2f %.2f %.2f, blend %d, scissor %d, depth test %d\n",
		mask[0], mask[1], mask[2], mask[3], clear[0], clear[1], clear[2], clear[3], blend, scissor, depth );
	gEngfuncs.Con_Printf( "VR probe: dual wield %s, window %dx%d\n", vr_dual_model[0] ? vr_dual_model : "none", w, h );

	for( i = 0; i < 5; i++ )
	{
		px[0] = px[1] = px[2] = px[3] = 77;
		pglReadPixels( (int)( at[i][0] * ( w - 1 )), (int)( at[i][1] * ( h - 1 )), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px );
		gEngfuncs.Con_Printf( "VR probe: window pixel at %.1f %.1f = r%d g%d b%d alpha %d\n", at[i][0], at[i][1], px[0], px[1], px[2], px[3] );
	}
}

// The window holds the HUD and the menus and is shown as a floating panel, so what it holds must be see-through where
// nothing is drawn. If the game covers the whole window with opaque black (the cause is not known, vr_ui_trace 1 looks for it),
// the alpha of every pixel is made from its brightness instead: black becomes see-through, the UI stays.

static struct
{
	GLuint prog, tex;
	GLint u_win, u_gain;
	int tw, th;
	qboolean tried, ok;
} key;

static const char *key_vs =
	"void main()\n"
	"{\n"
	"\tgl_TexCoord[0] = gl_MultiTexCoord0;\n"
	"\tgl_Position = ftransform();\n"
	"}\n";

// the window was drawn over opaque black: its colour is already "colour times coverage", so the coverage is the brightest channel
static const char *key_fs =
	"uniform sampler2D uWin;\n"
	"uniform float uGain;\n"
	"void main()\n"
	"{\n"
	"\tvec3 c = texture2D( uWin, gl_TexCoord[0].st ).rgb;\n"
	"\tfloat m = max( c.r, max( c.g, c.b ));\n"
	"\tfloat a = clamp( m * uGain, 0.0, 1.0 );\n"
	"\tgl_FragColor = vec4( c / max( m, 0.004 ), a );\n"
	"}\n";

static GLuint VR_KeyCompile( GLenum type, const char *src )
{
	GLuint sh = pglCreateShaderObjectARB( type );
	GLint ok = 0;

	pglShaderSourceARB( sh, 1, &src, NULL );
	pglCompileShaderARB( sh );
	pglGetObjectParameterivARB( sh, 0x8B81, &ok );

	if( !ok )
	{
		pglDeleteObjectARB( sh );
		return 0;
	}

	return sh;
}

static void VR_KeyBuild( void )
{
	GLuint vs, fs;

	key.tried = true;

	if( !GL_Support( GL_SHADER_GLSL100_EXT ) || !pglCreateProgramObjectARB || !pglUseProgramObjectARB || !pglUniform1iARB || !pglUniform1fARB )
		return;

	vs = VR_KeyCompile( GL_VERTEX_SHADER_ARB, key_vs );
	fs = VR_KeyCompile( GL_FRAGMENT_SHADER_ARB, key_fs );

	if( !vs || !fs )
		return;

	key.prog = pglCreateProgramObjectARB();
	pglAttachObjectARB( key.prog, vs );
	pglAttachObjectARB( key.prog, fs );
	pglLinkProgramARB( key.prog );
	key.u_win = pglGetUniformLocationARB( key.prog, "uWin" );
	key.u_gain = pglGetUniformLocationARB( key.prog, "uGain" );
	key.ok = key.u_win >= 0 && key.u_gain >= 0;
}

static qboolean VR_WindowPixelBlack( int x, int y )
{
	GLubyte px[4] = { 0, 0, 0, 0 };

	pglReadPixels( x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px );
	return px[3] > 250 && px[0] + px[1] + px[2] < 12;
}

// the HUD strips are in the bottom corners, so only the middle of the window is looked at
static qboolean VR_WindowCovered( void )
{
	int w = gpGlobals->width, h = gpGlobals->height;

	return VR_WindowPixelBlack( w / 2, h / 2 ) && VR_WindowPixelBlack( w * 3 / 10, h * 6 / 10 )
		&& VR_WindowPixelBlack( w * 7 / 10, h * 6 / 10 ) && VR_WindowPixelBlack( w / 2, h * 8 / 10 );
}

// called by the renderer at points of the 2D drawing (vr_ui_trace)
void VR_UITrace( const char *what )
{
	static qboolean was;
	static int frame_marker;
	qboolean now;

	if( vr_ui_trace.value <= 0.0f || !VR_IsActive( ) || !pglReadPixels )
		return;

	now = VR_WindowPixelBlack( gpGlobals->width / 2, gpGlobals->height / 2 );

	if( now != was )
	{
		was = now;
		gEngfuncs.Con_Printf( "VR ui trace: the middle of the window %s at: %s (frame %d)\n", now ? "became opaque black" : "became see-through", what, frame_marker );
	}

	frame_marker++;
}

// is the whole window covered with opaque black right now (a black screen with a text on it)? Looked at before the black is keyed out
qboolean VR_UIWindowCovered( void )
{
	return VR_WindowCovered();
}

void VR_KeyWindowAlpha( void )
{
	int w = gpGlobals->width, h = gpGlobals->height;

	if( vr_ui_key.value <= 0.0f || !VR_IsActive( ) || !pglCopyTexSubImage2D || !pglReadPixels )
		return;

	if( vr_ui_key.value < 2.0f && !VR_WindowCovered( ))
		return;

	if( !key.tried )
		VR_KeyBuild();

	if( key.ok )
	{
		int saved_prog = 0;

		pglPushAttrib( GL_ALL_ATTRIB_BITS );

		if( pglActiveTextureARB )
			pglActiveTextureARB( GL_TEXTURE0_ARB );

		if( !key.tex || key.tw != w || key.th != h )
		{
			if( !key.tex )
				pglGenTextures( 1, &key.tex );

			pglBindTexture( GL_TEXTURE_2D, key.tex );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP );
			pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
			key.tw = w;
			key.th = h;
		}

		pglBindTexture( GL_TEXTURE_2D, key.tex );
		pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h );

		pglMatrixMode( GL_PROJECTION );
		pglPushMatrix();
		pglLoadIdentity();
		pglOrtho( 0.0, 1.0, 0.0, 1.0, -1.0, 1.0 );
		pglMatrixMode( GL_MODELVIEW );
		pglPushMatrix();
		pglLoadIdentity();

		pglDisable( GL_BLEND );
		pglDisable( GL_DEPTH_TEST );
		pglDisable( GL_CULL_FACE );
		pglDisable( GL_ALPHA_TEST );
		pglDisable( GL_SCISSOR_TEST );
		pglEnable( GL_TEXTURE_2D );
		pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

		pglGetIntegerv( 0x8B8D, &saved_prog );	// GL_CURRENT_PROGRAM
		pglUseProgramObjectARB( key.prog );
		pglUniform1iARB( key.u_win, 0 );
		pglUniform1fARB( key.u_gain, bound( 1.0f, vr_ui_key_boost.value, 4.0f ));

		pglBegin( GL_QUADS );
		pglTexCoord2f( 0.0f, 0.0f ); pglVertex2f( 0.0f, 0.0f );
		pglTexCoord2f( 1.0f, 0.0f ); pglVertex2f( 1.0f, 0.0f );
		pglTexCoord2f( 1.0f, 1.0f ); pglVertex2f( 1.0f, 1.0f );
		pglTexCoord2f( 0.0f, 1.0f ); pglVertex2f( 0.0f, 1.0f );
		pglEnd();

		pglUseProgramObjectARB( saved_prog );

		pglMatrixMode( GL_MODELVIEW );
		pglPopMatrix();
		pglMatrixMode( GL_PROJECTION );
		pglPopMatrix();
		pglMatrixMode( GL_MODELVIEW );
		pglPopAttrib();

		glState.currentTextures[glState.activeTMU] = -1;
		glState.currentTexturesIndex[glState.activeTMU] = -1;
		return;
	}

	// no shaders: the alpha comes from the red channel (an intensity texture), which is good enough for white and orange UI
	{
		static GLuint tex;
		static int tw, th;

		if( !pglTexEnvi )
			return;

		pglPushAttrib( GL_ALL_ATTRIB_BITS );

		if( pglActiveTextureARB )
			pglActiveTextureARB( GL_TEXTURE0_ARB );

		if( !tex || tw != w || th != h )
		{
			if( !tex )
				pglGenTextures( 1, &tex );

			pglBindTexture( GL_TEXTURE_2D, tex );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP );
			pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP );
			pglTexImage2D( GL_TEXTURE_2D, 0, GL_INTENSITY, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
			tw = w;
			th = h;
		}

		pglBindTexture( GL_TEXTURE_2D, tex );
		pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h );

		pglMatrixMode( GL_PROJECTION );
		pglPushMatrix();
		pglLoadIdentity();
		pglOrtho( 0.0, 1.0, 0.0, 1.0, -1.0, 1.0 );
		pglMatrixMode( GL_MODELVIEW );
		pglPushMatrix();
		pglLoadIdentity();

		pglDisable( GL_BLEND );
		pglDisable( GL_DEPTH_TEST );
		pglDisable( GL_CULL_FACE );
		pglDisable( GL_ALPHA_TEST );
		pglDisable( GL_SCISSOR_TEST );
		pglEnable( GL_TEXTURE_2D );
		pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE );
		pglColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE );

		pglBegin( GL_QUADS );
		pglTexCoord2f( 0.0f, 0.0f ); pglVertex2f( 0.0f, 0.0f );
		pglTexCoord2f( 1.0f, 0.0f ); pglVertex2f( 1.0f, 0.0f );
		pglTexCoord2f( 1.0f, 1.0f ); pglVertex2f( 1.0f, 1.0f );
		pglTexCoord2f( 0.0f, 1.0f ); pglVertex2f( 0.0f, 1.0f );
		pglEnd();

		pglMatrixMode( GL_MODELVIEW );
		pglPopMatrix();
		pglMatrixMode( GL_PROJECTION );
		pglPopMatrix();
		pglMatrixMode( GL_MODELVIEW );
		pglPopAttrib();
	}
}

void VR_DrawDualWeapon( void )
{
	char model[64];
	vec3_t origin;
	float vang[3], scale;
	qboolean drew_self = false, wrote;

	static qboolean was_active;
	static double reload_at;
	double now = gp_host ? gp_host->realtime : 0.0;

	if( !vr_dual.value || !vr.in_eye_pass || VR_HolsterHidesDual( ))
		return;

	if( !VR_CofDualModel( model, sizeof( model )))
	{
		was_active = false;
		return;
	}

	// the left hand grips the weapon in the right hand (a shotgun, a rifle): there is no hand left for the other weapon
	if( VR_TwoHandActive( ))
		return;

	// the settings of the left weapon are loaded every time a dual wield begins (also when it is already running after a save
	// was loaded), and once more a moment later, in case something else set the values in between
	if( !was_active || Q_stricmp( vr_dual_model, model ))
	{
		was_active = true;
		VR_DualLoadSettings( model );
		reload_at = now + 1.5;
	}
	else if( reload_at > 0.0 && now >= reload_at )
	{
		reload_at = 0.0;
		VR_DualLoadSettings( model );
	}

	if( !VR_GetDualPose( model, origin, vang, &scale ))
		return;

	// like the weapon in the right hand: it is drawn in front of the world, so it does not go into walls
	pglDepthRange( gldepthmin, gldepthmin + 0.3f * ( gldepthmax - gldepthmin ));
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglTranslatef( origin[0], origin[1], origin[2] );
	pglScalef( scale, scale, scale );
	pglTranslatef( -origin[0], -origin[1], -origin[2] );

	// the engine's own studio renderer honours the angles we give; the game's renderer for this second weapon
	// followed the arm but did not turn with the hand
	// the game draws this weapon with its own programs and states; nothing of that may reach the screens drawn later
	pglPushAttrib( GL_ALL_ATTRIB_BITS );
	VectorCopy( origin, vr_dual_draw_origin );
	vr_dual_draw_scale = scale;
	R_StudioForceBuiltin( vr_dual_builtin.value != 0.0f );
	R_StudioSetDualPose( true, model, origin, vang );

	// the arm and sleeve behind the wrist are cut off with a clip plane around the whole weapon (the game draws this weapon
	// itself, so the mesh by mesh cut of the right hand cannot be used). vr_dual_cut, vr_dual_cut_pitch, vr_dual_cut_yaw
	VR_NoteLeftDraw( 3 );

	// drawn by our own renderer: the arm is cut by its bones at the wrist (gl_studio.c). Otherwise (or if that is not possible) the
	// game draws it, and the arm is cut by a clip plane around the whole draw
	if( vr_dual_experimental.value != 0.0f )
	{
		// The game's own drawing of the left weapon runs first, with nothing written to the screen. It is not only a drawing: the game
		// keeps its weapons going in there (muzzle flashes, the flare, the click of the flashlight), for BOTH hands, and without it
		// they stop working while a weapon is dual wielded. Then this renderer draws the weapon that is seen
		pglColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE );
		pglDepthMask( GL_FALSE );
		VR_CofDrawDual( origin, vang );
		pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		pglDepthMask( GL_TRUE );

		wrote = VR_CofDrawDualSelf( origin, vang, model );
		drew_self = wrote;
	}

	qboolean native = true;	// the meshes were drawn by the game's own code, not by gl_studio.c

	if( !drew_self )
	{
		if( R_VRDualSplit( model, true ))
		{
			// the weapon, whole: no clip plane anywhere near it
			wrote = VR_CofDrawDual( origin, vang );
			R_VRDualRestore();

			// (the arm is not drawn by the game at all: this renderer draws it further down, cut and closed in one go)
		}
		else
		{
			// arm and weapon can not be told apart in this model: it is drawn once, uncut rather than with a cut weapon
			wrote = VR_CofDrawDual( origin, vang );
			native = false;

			if( vr_dual_debug.value )
				gEngfuncs.Con_Printf( "VR dual: %s has no separate arm and weapon meshes, so it is drawn uncut\n", model );
		}
	}

	// a shot: the left gun has a round less (the game's own draw of it does not tell us its animation)
	{
		static int had = -1;
		int has = (int)gEngfuncs.pfnGetCvarFloat( "vr_in_dl_clip" );

		if( had > 0 && has >= 0 && has < had && had - has <= 2 )
			vr_dual_flash_until = ( gp_cl ? gp_cl->time : 0.0 ) + 0.07;

		had = has;

		// and the trigger itself: a left trigger pull on a gun that is not empty
		static qboolean held;
		qboolean down = ((int)gEngfuncs.pfnGetCvarFloat( "vr_in_buttons" ) & ( 1 << 1 )) != 0;

		if( down && !held && has != 0 && !gEngfuncs.pfnGetCvarFloat( "vr_in_dual_lmelee" ))
		{
			vr_dual_flash_until = ( gp_cl ? gp_cl->time : 0.0 ) + 0.07;

			if( vr_dual_debug.value )
				gEngfuncs.Con_Printf( "VR dual: left muzzle flash (rounds %d)\n", has );
		}

		held = down;
	}

	R_StudioSetDualPose( false, model, origin, vang );
	R_StudioForceBuiltin( false );

	pglDisable( GL_CLIP_PLANE0 );
	pglDisable( 0x8620 );	// GL_VERTEX_PROGRAM_ARB
	pglDisable( 0x8804 );	// GL_FRAGMENT_PROGRAM_ARB

	if( pglUseProgramObjectARB )
		pglUseProgramObjectARB( 0 );

	pglPopAttrib();
	pglDepthMask( GL_TRUE );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );

	// the game drew the left gun without its arm: draw the arm now, from the same entity, pose and animation
	if( !drew_self && native && wrote )
	{
		VR_SetDualPass( true );
		VR_CofDualCap( origin, vang, model );
		VR_SetDualPass( false );
	}

	if( vr_dual_debug.value )
	{
		static double next;
		static int hits, points, all;

		hits += R_StudioDualHits();
		points += R_StudioDualPoints();
		all += R_StudioDualAll();

		if( ( gp_cl ? gp_cl->time : 0.0 ) >= next )
		{
			gEngfuncs.Con_Printf( "VR dual: model %s, hand origin %.0f %.0f %.0f, angles %.0f %.0f %.0f, entity pose %s, drawn by %s, studio hook %d, meshes drawn %d, of them taken for the left weapon %d\n",
				model, origin[0], origin[1], origin[2], vang[0], vang[1], vang[2], wrote ? "written" : "NOT written (address check failed)", drew_self ? "this renderer" : "the game", hits, all, points );
			hits = points = all = 0;
			next = ( gp_cl ? gp_cl->time : 0.0 ) + 1.0;
		}
	}

	pglPopMatrix();
	pglDepthRange( gldepthmin, gldepthmax );

	VR_DrawDualFlash();
}

// tell the engine whether we are dual wielding, and where the left hand shoots
static void VR_PublishDual( const ref_viewpass_t *game )
{
	char model[64], base[48];
	qboolean dual = VR_CofDualModel( model, sizeof( model ));

	gEngfuncs.Cvar_SetValue( "vr_in_dual", dual ? 1.0f : 0.0f );

	// where the left hand points: the left weapon of a dual wield shoots there, and the left grip uses what is there
	gEngfuncs.Cvar_SetValue( "vr_in_lhand_valid", vr.hand[0].valid ? 1.0f : 0.0f );

	if( vr.hand[0].valid )
	{
		vec3_t eye, target;
		float p, y;

		VectorCopy( game->vieworigin, eye );
		VR_TraceRay( vr.hand[0].pos, vr.hand[0].fwd, 8192.0f, eye, target );
		VR_AimAngles( eye, target, game->viewangles[YAW], &p, &y );
		gEngfuncs.Cvar_SetValue( "vr_in_lhand_pitch", p );
		gEngfuncs.Cvar_SetValue( "vr_in_lhand_yaw", y );
	}

	if( dual )
	{
		vec3_t eye, target;
		float p, y;

		VR_ModelBaseName( model, base, sizeof( base ));
		gEngfuncs.Cvar_SetValue( "vr_in_dual_lmelee", VR_ListMatches( vr_melee_models.string, base, true ) ? 1.0f : 0.0f );

		if( vr.hand[0].valid )
		{
			// about where the left weapon's muzzle is (the engine makes its muzzle flash there)
			gEngfuncs.Cvar_SetValue( "vr_in_lmuz_x", vr.hand[0].pos[0] + vr.hand[0].fwd[0] * 12.0f );
			gEngfuncs.Cvar_SetValue( "vr_in_lmuz_y", vr.hand[0].pos[1] + vr.hand[0].fwd[1] * 12.0f );
			gEngfuncs.Cvar_SetValue( "vr_in_lmuz_z", vr.hand[0].pos[2] + vr.hand[0].fwd[2] * 12.0f );
		}
	}
	else
	{
		gEngfuncs.Cvar_SetValue( "vr_in_dual_lmelee", 0.0f );
	}
}


static void VR_ApplyBuiltinProfile( const char *base )
{
	int i;

	for( i = 0; i < (int)( sizeof( vr_builtin_profiles ) / sizeof( vr_builtin_profiles[0] )); i++ )
	{
		const char *p;

		if( Q_stricmp( vr_builtin_profiles[i][0], base ))
			continue;

		p = vr_builtin_profiles[i][1];

		while( *p )
		{
			char name[48], value[24];
			int n = 0, m = 0;

			while( *p && *p != ' ' && n < 47 ) name[n++] = *p++;
			name[n] = 0;
			while( *p == ' ' ) p++;
			while( *p && *p != '\n' && m < 23 ) value[m++] = *p++;
			value[m] = 0;
			while( *p == '\n' ) p++;

			if( n && m )
				gEngfuncs.Cvar_SetValue( name, Q_atof( value ));
		}

		return;
	}
}

// does this animation play? Only shooting and reloading do, unless the weapon has its own list (vr_anim_mask)
qboolean VR_AnimPlays( int seq, const char *label )
{
	int mask = (int)vr_anim_mask.value;
	char clean[64];

	VR_LabelWithoutNoshot( label, clean, sizeof( clean ));

	if( vr_vm_camera && label && VR_ContainsNoCase( clean, "shoot" ))
		return true;

	if( mask != 0 )
		return seq >= 0 && seq < 24 && FBitSet( mask, 1 << seq );

	return label && label[0] && VR_ListMatches( vr_anim_play.string, clean, true );
}

int VR_AnimMask( void )
{
	return (int)vr_anim_mask.value;
}

void VR_AnimSetMask( int mask )
{
	gEngfuncs.Cvar_SetValue( "vr_anim_mask", mask );
}

// 0 = play the animation, 1 = hold its first frame, 2 = show its last frame
int VR_AnimOverride( const char *label )
{
	if( !label || !label[0] )
		return 0;

	if( VR_ListMatches( vr_anim_still.string, label, true ))
		return 1;

	if( VR_ListMatches( vr_anim_end.string, label, true ))
		return 2;

	return 0;
}

qboolean VR_HandReady( void )
{
	return vr.in_eye_pass && vr.hand[1].valid && vr_hand_weapon.value;
}

const char *VR_EmptyHandName( void )
{
	return vr_empty_hand.string;
}

static void VR_UpdateWeaponProfile( void )
{
	const char *model;
	char file[96], cmd[128];
	int i;

	if( !tr.viewent || !tr.viewent->model )
	{
		// nothing in hand (new map, menu): forget the weapon, so a stale light cannot stay on
		vr_tune_model[0] = 0;
		vr_vm_light = vr_vm_omni = vr_vm_flare = vr_vm_scope = vr_vm_fists = vr_vm_oneh = false;
		return;
	}

	model = tr.viewent->model->name;

	if( !vr_tune_have_base )
	{
		for( i = 0; i < VR_TUNE_COUNT; i++ )
		{
			vr_tune_base[i] = vr_tune_vars[i]->value;

			// the animation list is only ever what a weapon's own file says: the base of every other weapon is "by name"
			// (shooting and reloading play, drawing and holstering hold still). A stray value here made every weapon
			// that had no file of its own play its draw and holster animations again
			// the tilt of the weapon hand's arm cut likewise starts level: these are kept in config.cfg with whatever the last gun
			// of the previous session had, and guns whose settings do not name them (M16, P345) were then cut at that slant
			if( vr_tune_vars[i] == &vr_vm_cut_pitch || vr_tune_vars[i] == &vr_vm_cut_yaw || vr_tune_vars[i] == &vr_cut_end )
			{
				vr_tune_base[i] = 0.0f;
				gEngfuncs.Cvar_SetValue( vr_tune_vars[i]->name, 0.0f );
			}

			if( vr_tune_vars[i] == &vr_anim_mask )
			{
				vr_tune_base[i] = 0.0f;
				gEngfuncs.Cvar_SetValue( "vr_anim_mask", 0.0f );
			}
		}

		vr_tune_have_base = true;
	}
	else if( !Q_strcmp( model, vr_tune_model ))
	{
		return;
	}
	else
	{
		for( i = 0; i < VR_TUNE_COUNT; i++ )
			gEngfuncs.Cvar_SetValue( vr_tune_vars[i]->name, vr_tune_base[i] );
	}

	Q_strncpy( vr_tune_model, model, sizeof( vr_tune_model ));

	{
		char base[48];

		VR_ModelBaseName( model, base, sizeof( base ));
		vr_vm_melee = VR_ListMatches( vr_melee_models.string, base, true );
		vr_vm_light = VR_ListMatches( vr_light_models.string, base, true );
		vr_vm_static = VR_ListMatches( vr_static_models.string, base, true );
		vr_vm_nofreeze = VR_ListMatches( vr_nofreeze_models.string, base, true );
		vr_vm_omni = VR_ListMatches( vr_omni_models.string, base, true );
		vr_vm_flare = VR_ContainsNoCase( base, "flare" );
		vr_vm_camera = VR_ContainsNoCase( base, "camera" );
		vr_vm_scope = VR_ListMatches( vr_scope_models.string, base, true );
		vr_vm_mirror_auto = VR_ListMatches( vr_mirror_models.string, base, true );
		VR_ApplyBuiltinProfile( base );
		gEngfuncs.Cvar_SetValue( "vr_in_melee", vr_vm_melee ? 1.0f : 0.0f );
		vr_vm_fists = VR_ContainsNoCase( base, "v_actions" );
		vr_vm_oneh = VR_ContainsNoCase( base, "mobile" ) || vr_vm_omni;
		gEngfuncs.Cvar_SetValue( "vr_in_fists", VR_ContainsNoCase( base, "v_actions" ) ? 1.0f : 0.0f );
		// the left hand throws the punches when the right hand holds a one handed item or nothing
		gEngfuncs.Cvar_SetValue( "vr_in_oneh", ( VR_ContainsNoCase( base, "mobile" ) || vr_vm_omni ) ? 1.0f : 0.0f );
	}

	VR_WeaponFileName( model, file, sizeof( file ));

	if( gEngfuncs.fsapi->FileExists( file, false ))
		VR_ApplyCfgFile( file );
}

static void VR_WeaponSave_f( void )
{
	char text[3072], file[96];
	int i, len = 0;

	if( !vr_tune_model[0] )
	{
		gEngfuncs.Con_Printf( "VR: hold a weapon first\n" );
		return;
	}

	VR_WeaponFileName( vr_tune_model, file, sizeof( file ));

	for( i = 0; i < VR_TUNE_COUNT; i++ )
		len += Q_snprintf( text + len, sizeof( text ) - len, "%s %g\n", vr_tune_vars[i]->name, vr_tune_vars[i]->value );

	if( gEngfuncs.fsapi->WriteFile( file, text, len ))
		gEngfuncs.Con_Printf( "VR: saved settings for %s to %s\n", vr_tune_model, file );
	else gEngfuncs.Con_Printf( S_ERROR "VR: can't write %s\n", file );
}

static void VR_WeaponReset_f( void )
{
	char text[3072], file[96];
	int i, len = 0;

	if( !vr_tune_model[0] )
	{
		gEngfuncs.Con_Printf( "VR: hold a weapon first\n" );
		return;
	}

	// back to the defaults, and overwrite the saved file so old (broken) numbers are gone
	for( i = 0; i < VR_TUNE_COUNT; i++ )
		gEngfuncs.Cvar_SetValue( vr_tune_vars[i]->name, vr_tune_base[i] );

	VR_WeaponFileName( vr_tune_model, file, sizeof( file ));

	for( i = 0; i < VR_TUNE_COUNT; i++ )
		len += Q_snprintf( text + len, sizeof( text ) - len, "%s %g\n", vr_tune_vars[i]->name, vr_tune_base[i] );

	gEngfuncs.fsapi->WriteFile( file, text, len );
	gEngfuncs.Con_Printf( "VR: %s is back to the defaults (and %s was overwritten)\n", vr_tune_model, file );
}

static void VR_VMInfo_f( void )
{
	cl_entity_t *v = tr.viewent;

	if( !v || !v->model )
	{
		gEngfuncs.Con_Printf( "VR: no weapon model\n" );
		return;
	}

	gEngfuncs.Con_Printf( "weapon model %s: bone-space size %.1f (glock is 24), scale used %.3f, mirror %s\n", v->model->name,
		R_StudioModelRadius( v->model ), VR_GetViewModelScale(), VR_ViewModelMirror() ? "yes" : "no" );
}

// entities that are not drawn: by model name (vr_hide_models) or render fx number (vr_hide_renderfx)
qboolean VR_EntityHidden( const cl_entity_t *e )
{
	const char *p;

	if( !e || ( !vr_hide_models.string[0] && !vr_hide_renderfx.string[0] ))
		return false;

	if( e->model && vr_hide_models.string[0] && VR_ListMatches( vr_hide_models.string, e->model->name, true ))
		return true;

	p = vr_hide_renderfx.string;

	while( *p )
	{
		while( *p == '+' || *p == ' ' || *p == ',' ) p++;

		if( *p >= '0' && *p <= '9' )
		{
			int v = atoi( p );

			while( *p >= '0' && *p <= '9' ) p++;

			if( e->curstate.renderfx == v && e != tr.viewent )
				return true;
		}
		else if( *p ) p++;
	}

	return false;
}

// what the game keeps for a hotkey slot is a file name like "inventoryitems/weapons/weapon_p345.txt":
// the weapon's name is what is left without the folders, the "weapon_" and the ".txt"
static void VR_SlotWeaponName( const char *raw, char *out, size_t size )
{
	const char *p = raw, *q;
	char *dot;

	for( q = raw; *q; q++ )
		if( *q == '/' || *q == '\\' ) p = q + 1;

	Q_strncpy( out, p, size );

	if( !Q_strnicmp( out, "weapon_", 7 ))
		memmove( out, out + 7, Q_strlen( out + 7 ) + 1 );

	dot = Q_strrchr( out, '.' );

	if( dot ) *dot = 0;
}

// gfx/vgui/weapons/<name>/640_<name>_slot.tga (the tactical glock keeps the normal glock's picture)
static qboolean VR_SlotLogoPath( const char *raw, char *path, size_t size )
{
	char name[64], alt[64];
	int n;

	VR_SlotWeaponName( raw, name, sizeof( name ));

	if( !name[0] )
		return false;

	Q_snprintf( path, size, "gfx/vgui/weapons/%s/640_%s_slot.tga", name, name );

	if( gEngfuncs.fsapi->FileExists( path, false ))
		return true;

	Q_strncpy( alt, name, sizeof( alt ));
	n = Q_strlen( alt );

	if( n > 3 && !Q_stricmp( alt + n - 3, "tac" ))
	{
		alt[n - 3] = 0;
		Q_snprintf( path, size, "gfx/vgui/weapons/%s/640_%s_slot.tga", name, alt );

		if( gEngfuncs.fsapi->FileExists( path, false ))
			return true;
	}

	Q_snprintf( path, size, "gfx/vgui/weapons/%s/640_%s_slot.tga", name, name );
	return false;
}

static void VR_Slots_f( void )
{
	int i;

	for( i = 1; i <= 3; i++ )
	{
		char name[64], path[128];

		if( VR_CofSlotName( i, name, sizeof( name )))
		{
			qboolean found = VR_SlotLogoPath( name, path, sizeof( path ));

			gEngfuncs.Con_Printf( "VR slot %d: '%s' -> %s: %s\n", i, name, path, found ? "file found" : "FILE NOT FOUND" );
		}
		else gEngfuncs.Con_Printf( "VR slot %d: empty (or the game's slot memory could not be read)\n", i );
	}
}


static void VR_Ents_f( void )
{
	int n, i, shown = 0;
	qboolean all = gEngfuncs.Cmd_Argc() > 1 && !Q_stricmp( gEngfuncs.Cmd_Argv( 1 ), "all" );

	if( !tr.draw_list )
	{
		gEngfuncs.Con_Printf( "VR: nothing drawn yet\n" );
		return;
	}

	n = tr.draw_list->num_solid_entities + tr.draw_list->num_trans_entities;
	gEngfuncs.Con_Printf( "%d entities drawn (showing %s). model, render fx, render mode, distance, size\n", n, all ? "all" : "custom render fx or very big ones" );

	for( i = 0; i < n; i++ )
	{
		cl_entity_t *e = i < tr.draw_list->num_solid_entities ? tr.draw_list->solid_entities[i] : tr.draw_list->trans_entities[i - tr.draw_list->num_solid_entities];
		vec3_t d;
		float rad = 0.0f;
		int k;

		if( !e || !e->model )
			continue;

		for( k = 0; k < 3; k++ )
			rad = Q_max( rad, Q_max( fabs( e->model->mins[k] ), fabs( e->model->maxs[k] )));

		if( e->model->type == mod_studio )
			rad = Q_max( rad, R_StudioModelRadius( e->model ));

		if( !all && e->curstate.renderfx <= 21 && rad < 1500.0f )
			continue;

		VectorSubtract( e->origin, RI.rvp.vieworigin, d );
		gEngfuncs.Con_Printf( "  %s: ent %d, renderfx %d, rendermode %d, %.0f away, size %.0f\n", e->model->name, e->index,
			e->curstate.renderfx, e->curstate.rendermode, VectorLength( d ), rad );

		if( ++shown >= 120 )
			break;
	}
}

static void VR_GLInfo_f( void )
{
	gEngfuncs.Con_Printf( "GL_VENDOR: %s\nGL_RENDERER: %s\nGL_VERSION: %s\n", glConfig.vendor_string, glConfig.renderer_string, glConfig.version_string );

#if defined( _WIN32 )
	{
		char path[260] = "";
		HMODULE m = GetModuleHandleA( "opengl32.dll" );

		if( m && GetModuleFileNameA( m, path, sizeof( path )))
			gEngfuncs.Con_Printf( "opengl32.dll loaded from: %s\n", path );
		else gEngfuncs.Con_Printf( "opengl32.dll: not found in the process\n" );
	}
#endif
}

static void VR_TrackCamera( const ref_viewpass_t *game )
{
	float v[6];
	int i;

	for( i = 0; i < 3; i++ )
	{
		v[i] = game->viewangles[i];
		v[3 + i] = game->vieworigin[i];
	}

	for( i = 0; i < 6; i++ )
	{
		if( !vr_cam_have || v[i] < vr_cam_min[i] ) vr_cam_min[i] = v[i];
		if( !vr_cam_have || v[i] > vr_cam_max[i] ) vr_cam_max[i] = v[i];
	}

	vr_cam_have = true;
}

// vr_vm_ents: hold the branch or the camera and run this. lists every model near your hand
static void VR_ViewEnts_f( void )
{
	int i, n;

	if( !tr.draw_list || !vr.hand[1].valid )
		return;

	n = tr.draw_list->num_solid_entities + tr.draw_list->num_trans_entities;
	gEngfuncs.Con_Printf( "viewmodel entity: %s\n", tr.viewent && tr.viewent->model ? tr.viewent->model->name : "(none)" );

	for( i = 0; i < n; i++ )
	{
		cl_entity_t *e = i < tr.draw_list->num_solid_entities ? tr.draw_list->solid_entities[i]
			: tr.draw_list->trans_entities[i - tr.draw_list->num_solid_entities];
		vec3_t d;

		if( !e || !e->model || e->model->type != mod_studio )
			continue;

		VectorSubtract( e->origin, vr.hand[1].pos, d );

		if( VectorLength( d ) > 120.0f )
			continue;

		gEngfuncs.Con_Printf( "  %s: ent %d, %.0f units from your hand, movetype %d, aiment %d, scale %.2f, rendermode %d, renderfx %d, seq %d\n",
			e->model->name, e->index, VectorLength( d ), e->curstate.movetype, e->curstate.aiment, e->curstate.scale,
			e->curstate.rendermode, e->curstate.renderfx, e->curstate.sequence );
	}
}

// vr_skyinfo: which sky does the map ask for, and which sky models are in the scene?
static void VR_SkyInfo_f( void )
{
	int i, n, count = 0;

	gEngfuncs.Con_Printf( "sky texture asked for by the map: '%s'\n", gp_movevars->skyName );

	if( !tr.draw_list )
		return;

	n = tr.draw_list->num_solid_entities + tr.draw_list->num_trans_entities;

	for( i = 0; i < n; i++ )
	{
		cl_entity_t *e = i < tr.draw_list->num_solid_entities ? tr.draw_list->solid_entities[i]
			: tr.draw_list->trans_entities[i - tr.draw_list->num_solid_entities];

		if( !e || !e->model || !VR_ContainsNoCase( e->model->name, "sky" ))
			continue;

		count++;
		gEngfuncs.Con_Printf( "  %s: ent %d, origin %.0f %.0f %.0f, rendermode %d, renderfx %d, renderamt %d, scale %.2f\n", e->model->name, e->index,
			e->origin[0], e->origin[1], e->origin[2], e->curstate.rendermode, e->curstate.renderfx, e->curstate.renderamt, e->curstate.scale );
	}

	gEngfuncs.Con_Printf( "%d sky model entities in the scene (of %d)\n", count, n );
}

// ---- the held phone / flashlight / flare / lantern
// The game (client.dll) makes its own light for these, but at your head. Here we only work out where
// your hand puts it; gl_vr_cof.c moves the game's own light there before each picture is drawn.
static void VR_UpdateHandLight( const ref_viewpass_t *game )
{
	vec3_t start, dir, side, up, end, spot;

	if( !vr_phone_light.value || !vr.hand[1].valid
		|| !tr.viewent || !tr.viewent->model || Q_strcmp( tr.viewent->model->name, vr_tune_model ))
	{
		VR_CofSetHandLight( false, false, false, NULL, NULL, NULL );
		return;
	}

	// the light can be moved (vr_light_x/y/z) and aimed away from where the controller points (vr_light_pitch / vr_light_yaw)
	VectorCopy( vr.hand[1].fwd, dir );
	VectorCopy( vr.hand[1].left, side );
	VectorCopy( vr.hand[1].up, up );
	VR_RotateAxis( dir, up, vr_light_yaw.value );
	VR_RotateAxis( side, up, vr_light_yaw.value );
	VR_RotateAxis( dir, side, vr_light_pitch.value );

	if( vr_pose_valid )
	{
		VectorMA( vr.hand[1].pos, vr_light_x.value, vr_pose_f, start );
		VectorMA( start, vr_light_y.value, vr_pose_l, start );
		VectorMA( start, vr_light_z.value, vr_pose_u, start );
	}
	else
	{
		VectorMA( vr.hand[1].pos, vr_light_x.value, vr.hand[1].fwd, start );
		VectorMA( start, vr_light_y.value, vr.hand[1].left, start );
		VectorMA( start, vr_light_z.value, vr.hand[1].up, start );
	}

	// A hand that is inside a wall (a tight vent) would give the game's lights a position behind the wall, where the lighting is
	// that of the room on the other side (a yellow lamp, a red alarm) and the beam took its colour. The light sits where the
	// head can see it: at the wall in front of the hand
	if( vr_light_clip.value )
	{
		vec3_t to_hand;
		pmtrace_t lt;

		VectorSubtract( start, vr.head_game, to_hand );

		if( VectorLength( to_hand ) > 1.0f )
		{
			lt = gEngfuncs.CL_TraceLine( vr.head_game, start, 8 );	// 8 = PM_WORLD_ONLY

			if( !lt.startsolid && lt.fraction < 1.0f )
			{
				VectorNormalize( to_hand );
				VectorMA( lt.endpos, -2.0f, to_hand, start );
			}
		}
	}

	// where the beam lands, for the game's point lights that sit on the wall the beam hits
	if( VR_TraceRay( start, dir, vr_light_distance.value, game->vieworigin, end ))
		VectorMA( end, -8.0f, dir, spot );
	else VectorCopy( end, spot );

	VR_CofSetHandLight( true, vr_vm_omni, VR_ContainsNoCase( vr_tune_model, "mobile" ), start, dir, spot );
}

/*
=================
Roomscale: when you step away from the spot you were recentered on, your character walks there too.
The renderer measures the distance (vr_in_room_x/y, game axes), the engine turns it into walking
(in_vr.c). While your character catches up, the view is kept exactly where your head is: the part of
the walk that really happened is taken off the distance, so nothing visibly slides.
=================
*/
static void VR_RoomFollow( const ref_viewpass_t *game )
{
	static vec3_t prev_vo, last_dir;
	static qboolean prev_ok, following;
	static float last_cmd_time;
	vec3_t hp, dp;
	float d, len;

	if( !vr_roomscale.value || !vr_positional.value || !vr.have_ref )
	{
		prev_ok = following = false;
		gEngfuncs.Cvar_SetValue( "vr_in_room_x", 0.0f );
		gEngfuncs.Cvar_SetValue( "vr_in_room_y", 0.0f );
		return;
	}

	d = game->viewangles[YAW] - vr.ref_yaw;

	// the part of the walk we asked for: take it off the distance, so the view stays where the head is
	if( prev_ok && gp_cl->time < last_cmd_time + 0.35f && gp_cl->time >= last_cmd_time )
	{
		VectorSubtract( game->vieworigin, prev_vo, dp );
		dp[2] = 0.0f;

		if( VectorLength( dp ) < 80.0f )
		{
			float moved = DotProduct( dp, last_dir );

			if( moved > 0.0f )
			{
				vec3_t shift;

				VectorScale( last_dir, moved, shift );
				VR_RotateZ( shift, -d, shift );
				vr.ref_pos[0] += shift[0];
				vr.ref_pos[1] += shift[1];
			}
		}
	}

	VectorCopy( game->vieworigin, prev_vo );
	prev_ok = true;

	// how far is the head from the spot we recentered on (in game axes)?
	VR_ConvPos( vr.head_pos, hp );
	VectorSubtract( hp, vr.ref_pos, hp );
	VR_RotateZ( hp, d, hp );
	hp[2] = 0.0f;
	len = VectorLength( hp );

	// the body is stuck (a wall): the view is pulled back to a small distance from it, you cannot look through the wall
	if( vr_room_maxlag.value > 0.0f && len > vr_room_maxlag.value )
	{
		vec3_t push;

		VectorScale( hp, ( len - vr_room_maxlag.value ) / len, push );
		VR_RotateZ( push, -d, push );
		vr.ref_pos[0] += push[0];
		vr.ref_pos[1] += push[1];
		VectorScale( hp, vr_room_maxlag.value / len, hp );
		len = vr_room_maxlag.value;
	}

	if( !following && len > vr_room_deadzone.value )
		following = true;
	else if( following && len < vr_room_deadzone.value * 0.35f )
		following = false;

	if( following && len > 0.001f )
	{
		VectorScale( hp, 1.0f / len, last_dir );
		last_cmd_time = gp_cl->time;
		gEngfuncs.Cvar_SetValue( "vr_in_room_x", hp[0] );
		gEngfuncs.Cvar_SetValue( "vr_in_room_y", hp[1] );
	}
	else
	{
		gEngfuncs.Cvar_SetValue( "vr_in_room_x", 0.0f );
		gEngfuncs.Cvar_SetValue( "vr_in_room_y", 0.0f );
	}
}

qboolean VR_BeginMainPass( const ref_viewpass_t *game )
{
	const TrackedDevicePose_t *hmd;
	const HmdMatrix34_t *m;
	float p[3], back[3];
	vec3_t fwd;

	if( !vr_enable.value || vr.frame_done )
		return false;

	if( !FBitSet( game->flags, RF_DRAW_WORLD ) || FBitSet( game->flags, RF_DRAW_OVERVIEW | RF_ONLY_CLIENTDRAW | RF_DRAW_CUBEMAP ))
		return false;

	if( !vr.initialized && !vr.failed )
		VR_Init();

	if( !vr.initialized )
		return false;

	// blocks until it is time to start rendering the next frame
	{
		int wait_err = vr.compositor->WaitGetPoses( vr.poses, VR_MAX_DEVICES, NULL, 0 );

		if( wait_err != VR_COMPOSITOR_OK && vr.err_prints++ < 10 )
			gEngfuncs.Con_Printf( S_ERROR "VR: WaitGetPoses failed (code %d)\n", wait_err );
	}

	VR_UpdateEyeParams();
	hmd = &vr.poses[VR_HMD_INDEX];

	if( !hmd->bPoseIsValid )
		return false;

	VR_EnsureEyeTargets();

	m = &hmd->mDeviceToAbsoluteTracking;
	p[0] = m->m[0][3]; p[1] = m->m[1][3]; p[2] = m->m[2][3];
	VectorCopy( p, vr.head_pos );

	// head basis. OpenVR matrix columns are right, up, back
	{
		float right[3] = { m->m[0][0], m->m[1][0], m->m[2][0] };
		float up[3] = { m->m[0][1], m->m[1][1], m->m[2][1] };
		float negright[3];

		back[0] = m->m[0][2]; back[1] = m->m[1][2]; back[2] = m->m[2][2];
		negright[0] = -right[0]; negright[1] = -right[1]; negright[2] = -right[2];

		{
			float forward[3] = { -back[0], -back[1], -back[2] };
			VR_ConvDir( forward, vr.axis_fwd );
		}
		VR_ConvDir( negright, vr.axis_left );
		VR_ConvDir( up, vr.axis_up );
	}

	if( !vr.have_ref )
	{
		VectorCopy( p, vr.ref_head_ovr );
		VR_ConvPos( p, vr.ref_pos );
		VectorCopy( vr.axis_fwd, fwd );
		vr.ref_yaw = RAD2DEG( atan2( fwd[1], fwd[0] ));
		vr.have_ref = true;
	}

	VR_RoomFollow( game );

	{
		float rel = RAD2DEG( atan2( vr.axis_fwd[1], vr.axis_fwd[0] )) - vr.ref_yaw;
		float xy = sqrt( vr.axis_fwd[0] * vr.axis_fwd[0] + vr.axis_fwd[1] * vr.axis_fwd[1] );
		float pitch = RAD2DEG( atan2( -vr.axis_fwd[2], xy ));
		float below = vr.ref_head_ovr[1] - vr.head_pos[1];
		qboolean crouch;
		float target, step;

		if( !vr.crouching && below > vr_crouch_height.value )
			vr.crouching = true;
		else if( vr.crouching && below < vr_crouch_height.value * 0.6f )
			vr.crouching = false;

		crouch = vr_physical_crouch.value && vr.crouching;

		// the game lowers its view when the character crouches, in its own time. the engine measures exactly how much,
		// and we give that height back, so the view follows your real head only
		{
			static cvar_t *cv_drop;
			float drop;

			if( !cv_drop )
				cv_drop = gEngfuncs.pfnGetCvarPointer( "vr_in_duck_drop" );

			drop = cv_drop ? cv_drop->value : 0.0f;
			target = drop;
			step = 0.0f;

			// the engine keeps the game's view from moving at all while you crouch in real life (vr_crouch_source), so there is
			// nothing to give back
			if( gEngfuncs.pfnGetCvarFloat( "vr_crouch_source" ) > 0.5f )
			{
				vr.crouch_comp = 0.0f;
				goto crouch_done;
			}

			// vr_crouch_comp > 0 forces a fixed amount instead (the old way)
			if( vr_crouch_comp.value > 0.0f )
			{
				target = crouch ? vr_crouch_comp.value : 0.0f;
				step = vr_crouch_comp.value * bound( 0.001f, (float)gp_host->frametime, 0.1f ) / 0.35f;

				// The game lowers and raises its view along its own curve. The amount given back follows that curve exactly
				// (the full amount is vr_crouch_comp, the curve is the measured drop of the game's view), so what is left is
				// only your real head and nothing of the game's crouch animation. While you stand up in real life the game is
				// still low for a moment: the amount keeps following it down.
				if( vr_crouch_follow.value && cv_drop )
				{
					static qboolean episode;
					static float full, last_drop, stable;
					float dt = bound( 0.001f, (float)gp_host->frametime, 0.1f ), fullv = full > 8.0f ? full : vr_crouch_full.value;

					// the full drop of the game's view is learned when it holds still
					if( drop > 8.0f && fabs( drop - last_drop ) < 0.05f )
					{
						stable += dt;

						if( stable > 0.25f )
							full = drop;
					}
					else
						stable = 0.0f;

					last_drop = drop;

					if( crouch )
						episode = true;
					else if( drop < 0.5f )
						episode = false;

					target = episode ? vr_crouch_comp.value * bound( 0.0f, drop / fullv, 1.0f ) : 0.0f;
					vr.crouch_comp = target;
					step = 0.0f;

					// nothing else to do for the amount: it is set, skip the ramp below
					goto crouch_done;
				}
			}

			if( step > 0.0f )
				vr.crouch_comp += bound( -step, target - vr.crouch_comp, step );
			else if( crouch || vr.crouch_comp > 0.5f )
				vr.crouch_comp = target;	// while you crouch, and until the game has stood up again
			else
				vr.crouch_comp = 0.0f;

crouch_done:
			;
		}

		while( rel > 180.0f ) rel -= 360.0f;
		while( rel < -180.0f ) rel += 360.0f;

		VR_InputPoll( rel, pitch, crouch );
	}

	if( vr_debug.value )
		VR_TrackCamera( game );

	VR_UpdateHands( game );
	VR_PublishAim( game );
	vr_real_right = vr.hand[1];

	// the left hand alone holds the weapon: everything that goes with the right hand (the weapon, its scope, light and grab
	// places) goes where that hand has to be for the fore end to sit in the left one
	if( VR_HolsterSupport( ))
	{
		vec3_t p, f, l, u;

		if( VR_GetWeaponHand( p, f, l, u ))
		{
			VectorCopy( p, vr.hand[1].pos );
			VectorCopy( f, vr.hand[1].fwd );
			VectorCopy( l, vr.hand[1].left );
			VectorCopy( u, vr.hand[1].up );
			vr.hand[1].valid = true;
		}
	}
	VR_ReloadTick();
	VR_HolsterTick();
	VR_HideCrosshair();
	VR_UpdateHandLight( game );
	VR_PublishUI();

	return true;
}

void *VR_GetSystemTable( void )
{
	return vr.system;
}

qboolean VR_SymProjActive( void )
{
	return vr_sym_proj.value != 0.0f;
}

int VR_CurrentEye( void )
{
	return vr.cur_eye;
}

qboolean VR_IsActive( void )
{
	return vr.initialized && vr_enable.value;
}

void *VR_GetInterface( const char *fntable_name )
{
	int err = 0;

	if( !vr.get_interface )
		return NULL;

	return (void *)vr.get_interface( fntable_name, &err );
}

void VR_GetHeadMatrix( float m[3][4] )
{
	memcpy( m, vr.poses[VR_HMD_INDEX].mDeviceToAbsoluteTracking.m, sizeof( float ) * 12 );
}

qboolean VR_GetEyeTarget( GLuint *fbo, int *width, int *height )
{
	if( !vr.in_eye_pass || !vr.use_fbo )
		return false;

	if( fbo ) *fbo = vr.eye_fbo[vr.cur_eye & 1];
	if( width ) *width = vr.eye_w;
	if( height ) *height = vr.eye_h;
	return true;
}

// the weapon events (muzzle flash, shells, tracers) are run before the eye pictures: they need the hand pose too
qboolean VR_BeginEventPose( void )
{
	qboolean was = vr.in_eye_pass;

	if( vr.initialized && vr_enable.value )
		vr.in_eye_pass = true;

	return was;
}

void VR_EndEventPose( qboolean was )
{
	vr.in_eye_pass = was;
}

qboolean VR_GetPassSize( int *width, int *height )
{
	if( !vr.in_eye_pass || vr.eye_w <= 0 || vr.eye_h <= 0 )
		return false;

	if( width ) *width = vr.eye_w;
	if( height ) *height = vr.eye_h;
	return true;
}

static void VR_FreeEyeBuffers( void )
{
	if( !vr.eye_fbo[0] )
		return;

	pglBindFramebuffer( GL_FRAMEBUFFER, 0 );
	pglDeleteFramebuffers( 2, vr.eye_fbo );
	pglDeleteRenderbuffers( 2, vr.eye_depth );
	pglDeleteTextures( 2, vr.eye_tex );
	memset( vr.eye_fbo, 0, sizeof( vr.eye_fbo ));
	memset( vr.eye_depth, 0, sizeof( vr.eye_depth ));
	memset( vr.eye_tex, 0, sizeof( vr.eye_tex ));
	vr.have_buffers = false;
}

// one color texture plus one depth/stencil buffer per eye, made with plain GL (no engine helpers)
static qboolean VR_CreateEyeBuffers( int w, int h )
{
	int i;

	VR_FreeEyeBuffers();

	pglGenTextures( 2, vr.eye_tex );
	pglGenRenderbuffers( 2, vr.eye_depth );
	pglGenFramebuffers( 2, vr.eye_fbo );

	for( i = 0; i < 2; i++ )
	{
		GLenum status;

		pglBindTexture( GL_TEXTURE_2D, vr.eye_tex[i] );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );

		pglBindRenderbuffer( GL_RENDERBUFFER, vr.eye_depth[i] );
		pglRenderbufferStorage( GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h );

		pglBindFramebuffer( GL_FRAMEBUFFER, vr.eye_fbo[i] );
		pglFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, vr.eye_tex[i], 0 );
		pglFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, vr.eye_depth[i] );

		status = pglCheckFramebufferStatus( GL_FRAMEBUFFER );

		if( status != GL_FRAMEBUFFER_COMPLETE )
		{
			gEngfuncs.Con_Printf( S_ERROR "VR: eye buffer %d is incomplete (status 0x%x)\n", i, (unsigned int)status );
			pglBindFramebuffer( GL_FRAMEBUFFER, 0 );
			VR_FreeEyeBuffers();
			return false;
		}
	}

	pglBindFramebuffer( GL_FRAMEBUFFER, 0 );
	pglBindRenderbuffer( GL_RENDERBUFFER, 0 );
	glState.currentTextures[glState.activeTMU] = -1;
	glState.currentTexturesIndex[glState.activeTMU] = -1;
	return true;
}

static void VR_EnsureEyeTargets( void )
{
	uint32_t rw = 0, rh = 0;
	int w, h;
	qboolean need = vr_use_fbo.value || vr_testscene.value >= 3.0f;

	if( !need )
	{
		vr.use_fbo = false;
		return;
	}

	if( vr.fbo_failed )
		return;

	vr.system->GetRecommendedRenderTargetSize( &rw, &rh );
	vr.rec_w = rw;
	vr.rec_h = rh;

	w = (int)( rw * vr_render_scale.value );
	h = (int)( rh * vr_render_scale.value );
	w = bound( 256, w, 8192 ) & ~1;
	h = bound( 256, h, 8192 ) & ~1;

	if( !vr.have_buffers || vr.eye_w != w || vr.eye_h != h )
	{
		pglFinish();

		if( !VR_CreateEyeBuffers( w, h ))
		{
			gEngfuncs.Con_Printf( S_ERROR "VR: can't create %dx%d eye buffers, using the window instead (lower quality)\n", w, h );
			vr.fbo_failed = true;
			vr.use_fbo = false;
			return;
		}

		vr.eye_w = w;
		vr.eye_h = h;
		vr.have_buffers = true;
		gEngfuncs.Con_Printf( "VR: eye buffers are %dx%d\n", w, h );
	}

	vr.use_fbo = vr_use_fbo.value != 0.0f;
}

/*
=================
The sharpness of the picture. The eyes are drawn in the window's picture and copied, so they were only as sharp as the 1440
window, whatever SteamVR / Virtual Desktop asked for. The engine can draw the 3D scene in a bigger buffer than the window
(r_scene_scale: only the scene, the menus and the HUD stay at the window's size), and the eye copy reads that buffer. This sets
r_scene_scale so that the part of the picture the headset really shows has the resolution SteamVR recommends.
=================
*/
static void VR_AutoResolution( int eye )
{
	static qboolean done, started;
	cvar_t *scene = gEngfuncs.pfnGetCvarPointer( "r_scene_scale" );
	uint32_t rw = 0, rh = 0;
	float fx, fy, need;

	if( eye != 0 || !scene || !vr.system || vr.use_fbo )
		return;

	// This is only ever done once, at the start. Changing the size of the scene buffer while the game runs freezes the eyes
	// on some set-ups, so it is never done again (and by default not at all)
	if( !started )
	{
		started = true;

		// a size left over from an earlier version of this mod, which set it by itself and saved it
		if( !vr_res_boost.value && scene->value > 1.01f )
		{
			gEngfuncs.Con_Printf( "VR: r_scene_scale was %.2f (saved by an earlier version), it is back at 1\n", scene->value );
			gEngfuncs.Cvar_SetValue( "r_scene_scale", 1.0f );
		}
	}

	if( done || !vr_res_boost.value )
		return;

	vr.system->GetRecommendedRenderTargetSize( &rw, &rh );

	if( !rw || !rh || gpGlobals->width <= 0 || gpGlobals->height <= 0 )
		return;

	done = true;

	// how much of the window's picture the headset really shows
	fx = bound( 0.25f, vr.eye_bounds[0][1] - vr.eye_bounds[0][0], 1.2f );
	fy = bound( 0.25f, vr.eye_bounds[0][3] - vr.eye_bounds[0][2], 1.2f );

	need = Q_max(( rw * vr_res_scale.value ) / ( fx * gpGlobals->width ), ( rh * vr_res_scale.value ) / ( fy * gpGlobals->height ));

	// not more than 4096 pixels on a side: that is what the textures of the game's own screen effects can follow (the next
	// power of two above 2304 is 4096, above 4096 it is 8192, four times as much memory)
	need = Q_min( need, 4096.0f / (float)Q_max( gpGlobals->width, gpGlobals->height ));
	need = bound( 1.0f, need, 4.0f );
	need = floor( need * 20.0f + 0.5f ) / 20.0f;

	// (a size of an earlier session is replaced by this one, also when this one is 1)
	if( need < 1.04f )
		need = 1.0f;

	if( fabs( scene->value - need ) > 0.001f )
	{
		gEngfuncs.Cvar_SetValue( "r_scene_scale", need );

		// the scene buffer is made now, not at the start of the next frame: this first picture would otherwise be drawn at the
		// window's size and thrown away halfway (a first start looked broken until the game was started a second time)
		GL_CheckRenderTargets();
	}

	gEngfuncs.Con_Printf( "VR: the 3D picture is drawn at %.2fx the window = %dx%d (headset asks for %ux%u, the lens shows %.0f%% x %.0f%% of the picture)\n",
		need, (int)( gpGlobals->width * need + 0.5f ), (int)( gpGlobals->height * need + 0.5f ), rw, rh, fx * 100.0f, fy * 100.0f );
}

void VR_SetupEyeView( int eye, const ref_viewpass_t *game, ref_viewpass_t *out )
{
	const HmdMatrix34_t *m = &vr.poses[VR_HMD_INDEX].mDeviceToAbsoluteTracking;
	float t[3] = { vr.eye_offset[eye][0] * vr_ipd_scale.value, vr.eye_offset[eye][1] * vr_ipd_scale.value, vr.eye_offset[eye][2] * vr_ipd_scale.value };
	float ep[3];
	vec3_t eyepos, offset, fwd, left, up;
	float d, xy, tan_x, tan_y;
	int i;

	*out = *game;
	VectorCopy( game->vieworigin, vr.game_origin );

	// eye position in tracking space: head position + head rotation * eye offset
	for( i = 0; i < 3; i++ )
	{
		float head = vr_positional.value ? m->m[i][3] : vr.ref_head_ovr[i];

		ep[i] = head + m->m[i][0] * t[0] + m->m[i][1] * t[1] + m->m[i][2] * t[2];
	}

	VR_ConvPos( ep, eyepos );
	VectorSubtract( eyepos, vr.ref_pos, offset );
	offset[2] += vr.crouch_comp + vr.ceil_push;

	// the mouse/keyboard yaw turns the whole rig; the head only adds to it
	d = game->viewangles[YAW] - vr.ref_yaw;

	{
		// eye orientation = head orientation * eye-to-head rotation (identity on most headsets)
		float R[3][3], right[3], upv[3], back[3], negright[3], forward[3];
		int a, b, c;

		for( a = 0; a < 3; a++ )
			for( b = 0; b < 3; b++ )
			{
				R[a][b] = 0.0f;

				for( c = 0; c < 3; c++ )
					R[a][b] += m->m[a][c] * vr.eye_rot[eye][c][b];
			}

		right[0] = R[0][0]; right[1] = R[1][0]; right[2] = R[2][0];
		upv[0] = R[0][1]; upv[1] = R[1][1]; upv[2] = R[2][1];
		back[0] = R[0][2]; back[1] = R[1][2]; back[2] = R[2][2];
		negright[0] = -right[0]; negright[1] = -right[1]; negright[2] = -right[2];
		forward[0] = -back[0]; forward[1] = -back[1]; forward[2] = -back[2];

		VR_ConvDir( forward, fwd );
		VR_ConvDir( negright, left );
		VR_ConvDir( upv, up );
	}

	VR_RotateZ( offset, d, offset );
	VR_RotateZ( fwd, d, fwd );
	VR_RotateZ( left, d, left );
	VR_RotateZ( up, d, up );

	VectorAdd( game->vieworigin, offset, out->vieworigin );

	xy = sqrt( fwd[0] * fwd[0] + fwd[1] * fwd[1] );
	out->viewangles[PITCH] = RAD2DEG( atan2( -fwd[2], xy ));
	out->viewangles[YAW] = RAD2DEG( atan2( fwd[1], fwd[0] ));
	out->viewangles[ROLL] = RAD2DEG( atan2( left[2], up[2] ));

	if( vr_flip_roll.value )
		out->viewangles[ROLL] = -out->viewangles[ROLL];

	// asymmetric frustum from the headset; the culling frustum gets a symmetric superset
	for( i = 0; i < 4; i++ )
		vr.cur_frustum[i] = vr.tan_frustum[eye][i] * vr_fov_scale.value;

	tan_x = Q_max( -vr.cur_frustum[0], vr.cur_frustum[1] );
	tan_y = Q_max( vr.cur_frustum[2], -vr.cur_frustum[3] );
	out->fov_x = 2.0f * RAD2DEG( atan( tan_x ));
	out->fov_y = 2.0f * RAD2DEG( atan( tan_y ));

	vr.sym_tan_x = tan_x;
	vr.sym_tan_y = tan_y;

	// the part of the centred picture that is the headset's real frustum (see vr_sym_proj)
	vr.eye_bounds[eye & 1][0] = ( vr.cur_frustum[0] + tan_x ) / ( 2.0f * tan_x );
	vr.eye_bounds[eye & 1][1] = ( vr.cur_frustum[1] + tan_x ) / ( 2.0f * tan_x );
	// (vr_flip_vfov is a trick for the off-centre picture. The crop is always made from the headset's true numbers, so the
	// two settings no longer fight each other)
	vr.eye_bounds[eye & 1][2] = ( vr.raw_down[eye & 1] * vr_fov_scale.value + tan_y ) / ( 2.0f * tan_y );
	vr.eye_bounds[eye & 1][3] = ( vr.raw_up[eye & 1] * vr_fov_scale.value + tan_y ) / ( 2.0f * tan_y );

	vr.cur_eye = eye;
	vr.in_eye_pass = true;

	VR_AutoResolution( eye );

	if( vr.use_fbo )
	{
		// start from a clean buffer: nothing from the previous frame may show through
		GLfloat clear[4];
		GLboolean scissor = pglIsEnabled( GL_SCISSOR_TEST );

		pglGetFloatv( GL_COLOR_CLEAR_VALUE, clear );
		pglBindFramebuffer( GL_FRAMEBUFFER, vr.eye_fbo[eye & 1] );

		if( scissor )
			pglDisable( GL_SCISSOR_TEST );

		pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		pglDepthMask( GL_TRUE );
		pglClearColor( 0.0f, 0.0f, 0.0f, 1.0f );
		pglClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );
		pglClearColor( clear[0], clear[1], clear[2], clear[3] );

		if( scissor )
			pglEnable( GL_SCISSOR_TEST );
	}
}

qboolean VR_GetEyeFrustum( float *left, float *right, float *up, float *down )
{
	if( !vr.in_eye_pass )
		return false;

	if( vr_sym_proj.value )
	{
		*left = -vr.sym_tan_x;
		*right = vr.sym_tan_x;
		*up = vr.sym_tan_y;
		*down = -vr.sym_tan_y;
		return true;
	}

	*left = vr.cur_frustum[0];
	*right = vr.cur_frustum[1];
	*up = vr.cur_frustum[2];
	*down = vr.cur_frustum[3];
	return true;
}

static void VR_EnsureTextures( int w, int h )
{
	int i;

	if( vr.tex[0] && vr.tex_w == w && vr.tex_h == h )
		return;

	if( vr.tex[0] )
		pglDeleteTextures( 2, vr.tex );

	pglGenTextures( 2, vr.tex );

	for( i = 0; i < 2; i++ )
	{
		pglBindTexture( GL_TEXTURE_2D, vr.tex[i] );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
	}

	vr.tex_w = w;
	vr.tex_h = h;
}

static void VR_ForgetTextureBinding( void )
{
	// we bound textures behind the renderer's back, make it rebind on next use
	glState.currentTextures[glState.activeTMU] = -1;
	glState.currentTexturesIndex[glState.activeTMU] = -1;
}

/*
=================
Rifle scope. While the rifle is lifted to your eye, the scene is drawn once more from the scope
(narrow field of view, looking along the barrel) into a texture, and that texture is shown on a
round lens at the eyepiece when each eye is drawn. Only for the plain window path (no vr_use_fbo).
=================
*/
static GLuint vr_scope_tex;
static int vr_scope_tex_w, vr_scope_tex_h;
static qboolean vr_scope_in_pass;
static qboolean vr_scope_ready;
static vec3_t vr_scope_pos, vr_scope_f, vr_scope_l, vr_scope_u;
static float vr_scope_half_w = 0.28f;	// half the width of the middle square, as a fraction of the picture

// how far the gun moved from its idle pose, from the studio code (reload animation)
static float vr_scope_delta[3][4];
static qboolean vr_scope_delta_ok;
static double vr_scope_delta_time;

const char *VR_ScopeBoneName( void )
{
	return vr_scope_bone.string;
}

qboolean VR_ScopeDebug( void )
{
	return vr_scope_debug.value != 0.0f;
}

void VR_ScopeSetDelta( const float m[3][4] )
{
	vr_scope_delta_ok = m != NULL;

	if( m )
	{
		memcpy( vr_scope_delta, m, sizeof( vr_scope_delta ));
		vr_scope_delta_time = gp_cl ? gp_cl->time : 0.0;
	}
}

qboolean VR_ScopePass( void )
{
	return vr_scope_in_pass;
}

static qboolean VR_ScopeCompute( void )
{
	vec3_t org, ang, d;
	qboolean ok, old = vr.in_eye_pass;

	if( VR_HolsterHidesWeapon() || !vr_scope.value || !vr_vm_scope || vr.use_fbo || !vr.hand[1].valid )
		return false;

	vr.in_eye_pass = true;
	VR_SetKickPass( true );	// the lens jumps with the gun when it is fired
	ok = VR_GetViewModelPose( org, ang );
	VR_SetKickPass( false );
	vr.in_eye_pass = old;

	if( !ok || !vr_pose_valid )
		return false;

	VectorCopy( vr_pose_f, vr_scope_f );
	VectorCopy( vr_pose_l, vr_scope_l );
	VectorCopy( vr_pose_u, vr_scope_u );

	VectorMA( vr.hand[1].pos, vr_scope_x.value, vr_scope_f, vr_scope_pos );

	{
		float back, pitch;

		if( VR_ReloadKick( &back, &pitch ))
			VectorMA( vr_scope_pos, -back, vr_scope_f, vr_scope_pos );
	}

	// a wall or the other hand can hold the weapon back (gl_vr_melee.c): the lens stays on the gun, not on the hand
	{
		vec3_t pb;

		VR_MeleePushback( 1, pb );
		VectorAdd( vr_scope_pos, pb, vr_scope_pos );
	}
	VectorMA( vr_scope_pos, vr_scope_y.value, vr_scope_l, vr_scope_pos );
	VectorMA( vr_scope_pos, vr_scope_z.value, vr_scope_u, vr_scope_pos );

	// the lens is part of the gun: it moves with it while it reloads
	if( vr_scope_follow.value && vr_scope_delta_ok && gp_cl && gp_cl->time - vr_scope_delta_time < 0.25 )
	{
		vec3_t p, f, l, u;
		int i;

		for( i = 0; i < 3; i++ )
		{
			p[i] = vr_scope_delta[i][0] * vr_scope_pos[0] + vr_scope_delta[i][1] * vr_scope_pos[1] + vr_scope_delta[i][2] * vr_scope_pos[2] + vr_scope_delta[i][3];
			f[i] = vr_scope_delta[i][0] * vr_scope_f[0] + vr_scope_delta[i][1] * vr_scope_f[1] + vr_scope_delta[i][2] * vr_scope_f[2];
			l[i] = vr_scope_delta[i][0] * vr_scope_l[0] + vr_scope_delta[i][1] * vr_scope_l[1] + vr_scope_delta[i][2] * vr_scope_l[2];
			u[i] = vr_scope_delta[i][0] * vr_scope_u[0] + vr_scope_delta[i][1] * vr_scope_u[1] + vr_scope_delta[i][2] * vr_scope_u[2];
		}

		VectorCopy( p, vr_scope_pos );
		VectorNormalize( f );
		VectorNormalize( l );
		VectorNormalize( u );
		VectorCopy( f, vr_scope_f );
		VectorCopy( l, vr_scope_l );
		VectorCopy( u, vr_scope_u );
	}

	// the head must be close to the eyepiece, and behind it
	VectorSubtract( vr.head_game, vr_scope_pos, d );

	if( VectorLength( d ) > vr_scope_range.value || DotProduct( d, vr_scope_f ) > 0.0f )
		return false;

	return true;
}

// called before the eyes are drawn: fills "out" with the scope's view when the scope is in use.
// The picture is drawn exactly like an eye (the whole window), and the lens shows its middle square.
qboolean VR_SetupScopeView( const ref_viewpass_t *game, ref_viewpass_t *out )
{
	float xy, fov, aspect;

	vr_scope_ready = false;

	if( !VR_ScopeCompute( ))
		return false;

	fov = bound( 0.5f, vr_scope_fov.value, 60.0f );
	aspect = (float)gpGlobals->width / (float)gpGlobals->height;

	*out = *game;
	VectorMA( vr_scope_pos, vr_scope_cam.value, vr_scope_f, out->vieworigin );

	xy = sqrt( vr_scope_f[0] * vr_scope_f[0] + vr_scope_f[1] * vr_scope_f[1] );
	out->viewangles[PITCH] = RAD2DEG( atan2( -vr_scope_f[2], xy ));
	out->viewangles[YAW] = RAD2DEG( atan2( vr_scope_f[1], vr_scope_f[0] ));
	out->viewangles[ROLL] = RAD2DEG( atan2( vr_scope_l[2], vr_scope_u[2] ));

	// vr_scope_fov is the height of the picture, the engine wants the width
	out->fov_y = fov;
	out->fov_x = RAD2DEG( 2.0f * atan( tan( DEG2RAD( fov ) * 0.5f ) * aspect ));

	vr_scope_in_pass = true;
	return true;
}

// called after the scope's view was drawn: keep the picture
void VR_EndScopePass( void )
{
	int w, h;

	vr_scope_in_pass = false;

	// the scene target (or the window) is still bound from R_SetupGL, the same way the eyes copy it
	GL_GetSceneTargetSize( &w, &h );

	if( w < 16 || h < 16 )
		return;

	if( !vr_scope_tex || vr_scope_tex_w != w || vr_scope_tex_h != h )
	{
		if( vr_scope_tex )
			pglDeleteTextures( 1, &vr_scope_tex );

		pglGenTextures( 1, &vr_scope_tex );
		pglBindTexture( GL_TEXTURE_2D, vr_scope_tex );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		pglTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL );
		vr_scope_tex_w = w;
		vr_scope_tex_h = h;
	}
	else pglBindTexture( GL_TEXTURE_2D, vr_scope_tex );

	pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h );
	VR_ForgetTextureBinding();
	vr_scope_half_w = 0.5f * (float)h / (float)w;
	vr_scope_ready = true;
}

#define VR_SCOPE_SEGS	40

// the round lens at the eyepiece, drawn in the eye's own pass
void VR_DrawScopeLens( void )
{
	float proj[16], view[16], r = vr_scope_radius.value;
	vec3_t c, a, b;
	int saved_tmu, unit, i;

	if( !vr_scope_ready || !vr_scope_tex || r <= 0.0f )
		return;

	Matrix4x4_ToArrayFloatGL( RI.projectionMatrix, proj );
	Matrix4x4_ToArrayFloatGL( RI.worldviewMatrix, view );

	saved_tmu = glState.activeTMU;
	pglPushAttrib( GL_ALL_ATTRIB_BITS );

	for( unit = GL_MaxTextureUnits() - 1; unit >= 0; unit-- )
	{
		GL_SelectTexture( unit );
		pglDisable( GL_TEXTURE_2D );
	}

	GL_SelectTexture( 0 );
	pglDisable( GL_BLEND );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_CULL_FACE );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_DEPTH_TEST );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

	pglMatrixMode( GL_PROJECTION );
	pglPushMatrix();
	pglLoadMatrixf( proj );
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadMatrixf( view );

	// the black rim of the eyepiece
	VectorMA( vr_scope_pos, 0.03f, vr_scope_f, c );
	pglColor4f( 0.0f, 0.0f, 0.0f, 1.0f );
	pglBegin( GL_TRIANGLE_FAN );
	pglVertex3fv( c );

	for( i = 0; i <= VR_SCOPE_SEGS; i++ )
	{
		float ang = (float)i * ( 2.0f * M_PI_F / VR_SCOPE_SEGS ), ca = cosf( ang ) * r * 1.3f, sa = sinf( ang ) * r * 1.3f;

		VectorMA( c, ca, vr_scope_l, a );
		VectorMA( a, sa, vr_scope_u, b );
		pglVertex3fv( b );
	}

	pglEnd();

	// the picture
	pglEnable( GL_TEXTURE_2D );
	pglBindTexture( GL_TEXTURE_2D, vr_scope_tex );
	pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	pglBegin( GL_TRIANGLE_FAN );
	pglTexCoord2f( 0.5f, 0.5f );
	pglVertex3fv( vr_scope_pos );

	for( i = 0; i <= VR_SCOPE_SEGS; i++ )
	{
		float ang = (float)i * ( 2.0f * M_PI_F / VR_SCOPE_SEGS ), ca = cosf( ang ), sa = sinf( ang );

		// left of the weapon is the left of the picture
		VectorMA( vr_scope_pos, ca * r, vr_scope_l, a );
		VectorMA( a, sa * r, vr_scope_u, b );
		pglTexCoord2f( 0.5f - ca * vr_scope_half_w * 0.98f, 0.5f + sa * 0.49f );
		pglVertex3fv( b );
	}

	pglEnd();
	pglDisable( GL_TEXTURE_2D );

	// crosshair
	VectorMA( vr_scope_pos, -0.03f, vr_scope_f, c );
	pglColor4f( 0.0f, 0.0f, 0.0f, 1.0f );
	pglLineWidth( bound( 0.5f, vr_scope_line.value, 6.0f ));
	pglBegin( GL_LINES );
	VectorMA( c, r * 0.95f, vr_scope_l, a ); pglVertex3fv( a );
	VectorMA( c, -r * 0.95f, vr_scope_l, a ); pglVertex3fv( a );
	VectorMA( c, r * 0.95f, vr_scope_u, a ); pglVertex3fv( a );
	VectorMA( c, -r * 0.95f, vr_scope_u, a ); pglVertex3fv( a );
	pglEnd();

	pglMatrixMode( GL_MODELVIEW );
	pglPopMatrix();
	pglMatrixMode( GL_PROJECTION );
	pglPopMatrix();
	pglPopAttrib();

	GL_SelectTexture( saved_tmu );
	VR_ForgetTextureBinding();
}

/*
=================
Diagnostic: a wireframe room that is fixed in the world, drawn with the same matrices as the game.
If this room warps when you turn your head, the problem is in how the eye images are made or shown.
If it stays rock solid while the game world warps, the problem is in what Cry of Fear draws.
=================
*/
static void VR_DrawTestScene( void )
{
	const float half = 240.0f, step = 24.0f, height = 192.0f;
	float proj[16], view[16], clear[4], x;
	vec3_t o;
	int saved_tmu, unit;

	if( !vr_testscene.value || vr_testscene.value >= 3.0f )
	{
		vr.test_anchored = false;
		return;
	}

	if( !vr.test_anchored )
	{
		VectorCopy( vr.game_origin, vr.test_origin );
		vr.test_anchored = true;
	}

	VectorCopy( vr.test_origin, o );
	o[2] -= 64.0f;	// floor, under the eyes

	Matrix4x4_ToArrayFloatGL( RI.projectionMatrix, proj );
	Matrix4x4_ToArrayFloatGL( RI.worldviewMatrix, view );

	saved_tmu = glState.activeTMU;
	pglPushAttrib( GL_ALL_ATTRIB_BITS );

	for( unit = GL_MaxTextureUnits() - 1; unit >= 0; unit-- )
	{
		GL_SelectTexture( unit );
		pglDisable( GL_TEXTURE_2D );
	}

	pglDisable( GL_BLEND );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_CULL_FACE );
	pglDisable( GL_SCISSOR_TEST );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

	if( vr_testscene.value >= 2.0f )
	{
		pglGetFloatv( GL_COLOR_CLEAR_VALUE, clear );
		pglClearColor( 0.04f, 0.04f, 0.07f, 1.0f );
		pglClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );
		pglClearColor( clear[0], clear[1], clear[2], clear[3] );
	}

	pglMatrixMode( GL_PROJECTION );
	pglPushMatrix();
	pglLoadMatrixf( proj );
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadMatrixf( view );

	pglLineWidth( 2.0f );
	pglBegin( GL_LINES );

	for( x = -half; x <= half; x += step )
	{
		// floor grid
		pglColor3f( 0.9f, 0.3f, 0.3f );
		pglVertex3f( o[0] + x, o[1] - half, o[2] );
		pglVertex3f( o[0] + x, o[1] + half, o[2] );
		pglColor3f( 0.3f, 0.4f, 0.95f );
		pglVertex3f( o[0] - half, o[1] + x, o[2] );
		pglVertex3f( o[0] + half, o[1] + x, o[2] );

		// four walls, lines both ways
		pglColor3f( 0.3f, 0.9f, 0.4f );
		pglVertex3f( o[0] + x, o[1] + half, o[2] );
		pglVertex3f( o[0] + x, o[1] + half, o[2] + height );
		pglVertex3f( o[0] + x, o[1] - half, o[2] );
		pglVertex3f( o[0] + x, o[1] - half, o[2] + height );
		pglVertex3f( o[0] + half, o[1] + x, o[2] );
		pglVertex3f( o[0] + half, o[1] + x, o[2] + height );
		pglVertex3f( o[0] - half, o[1] + x, o[2] );
		pglVertex3f( o[0] - half, o[1] + x, o[2] + height );
	}

	for( x = 0.0f; x <= height; x += step )
	{
		pglColor3f( 0.9f, 0.9f, 0.3f );
		pglVertex3f( o[0] - half, o[1] - half, o[2] + x );
		pglVertex3f( o[0] + half, o[1] - half, o[2] + x );
		pglVertex3f( o[0] + half, o[1] - half, o[2] + x );
		pglVertex3f( o[0] + half, o[1] + half, o[2] + x );
		pglVertex3f( o[0] + half, o[1] + half, o[2] + x );
		pglVertex3f( o[0] - half, o[1] + half, o[2] + x );
		pglVertex3f( o[0] - half, o[1] + half, o[2] + x );
		pglVertex3f( o[0] - half, o[1] - half, o[2] + x );
	}

	// a white cross hair box straight ahead (world +X) at 3 m, as a fixed reference
	pglColor3f( 1.0f, 1.0f, 1.0f );
	{
		float cx = o[0] + 118.0f, cy = o[1], cz = o[2] + 64.0f, r = 12.0f;
		int sx, sy, sz;

		for( sx = -1; sx <= 1; sx += 2 )
			for( sy = -1; sy <= 1; sy += 2 )
			{
				pglVertex3f( cx + sx * r, cy + sy * r, cz - r );
				pglVertex3f( cx + sx * r, cy + sy * r, cz + r );
			}

		for( sy = -1; sy <= 1; sy += 2 )
			for( sz = -1; sz <= 1; sz += 2 )
			{
				pglVertex3f( cx - r, cy + sy * r, cz + sz * r );
				pglVertex3f( cx + r, cy + sy * r, cz + sz * r );
			}

		for( sx = -1; sx <= 1; sx += 2 )
			for( sz = -1; sz <= 1; sz += 2 )
			{
				pglVertex3f( cx + sx * r, cy - r, cz + sz * r );
				pglVertex3f( cx + sx * r, cy + r, cz + sz * r );
			}
	}

	pglEnd();

	pglMatrixMode( GL_MODELVIEW );
	pglPopMatrix();
	pglMatrixMode( GL_PROJECTION );
	pglPopMatrix();
	pglMatrixMode( GL_MODELVIEW );

	pglPopAttrib();
	GL_SelectTexture( saved_tmu );
}

/*
=================
Placeholder controllers and the laser pointer, drawn into each eye (no depth test, so always visible)
=================
*/
static void VR_DrawHands( void )
{
	float proj[16], view[16];
	int saved_tmu, unit, h;

	if( !vr_draw_hands.value || ( !vr_draw_axes.value && !vr_draw_laser.value && !VR_GripDebug( ) && !VR_HitboxDebug( ) && !VR_HolsterDebug( )) || ( !vr.hand[0].valid && !vr.hand[1].valid ))
		return;

	Matrix4x4_ToArrayFloatGL( RI.projectionMatrix, proj );
	Matrix4x4_ToArrayFloatGL( RI.worldviewMatrix, view );

	saved_tmu = glState.activeTMU;
	pglPushAttrib( GL_ALL_ATTRIB_BITS );

	for( unit = GL_MaxTextureUnits() - 1; unit >= 0; unit-- )
	{
		GL_SelectTexture( unit );
		pglDisable( GL_TEXTURE_2D );
	}

	pglDisable( GL_BLEND );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_CULL_FACE );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_DEPTH_TEST );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

	pglMatrixMode( GL_PROJECTION );
	pglPushMatrix();
	pglLoadMatrixf( proj );
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadMatrixf( view );

	pglLineWidth( 3.0f );
	pglBegin( GL_LINES );

	for( h = 0; h < 2; h++ )
	{
			vec3_t a, b;

			if( !vr.hand[h].valid )
			continue;

		// small axes: blue = pointing direction, red = sideways, green = up
		if( vr_draw_axes.value )
		{
		pglColor3f( 0.3f, 0.5f, 1.0f );
		pglVertex3f( vr.hand[h].pos[0], vr.hand[h].pos[1], vr.hand[h].pos[2] );
		VectorScale( vr.hand[h].fwd, 4.0f, a );
		VectorAdd( vr.hand[h].pos, a, b );
		pglVertex3f( b[0], b[1], b[2] );

		pglColor3f( 1.0f, 0.3f, 0.3f );
		VectorScale( vr.hand[h].left, 2.5f, a );
		VectorAdd( vr.hand[h].pos, a, b );
		pglVertex3f( b[0], b[1], b[2] );
		VectorSubtract( vr.hand[h].pos, a, b );
		pglVertex3f( b[0], b[1], b[2] );

		pglColor3f( 0.3f, 1.0f, 0.3f );
		pglVertex3f( vr.hand[h].pos[0], vr.hand[h].pos[1], vr.hand[h].pos[2] );
		VectorScale( vr.hand[h].up, 2.5f, a );
		VectorAdd( vr.hand[h].pos, a, b );
		pglVertex3f( b[0], b[1], b[2] );
		}

		if( h == 1 && vr_draw_laser.value )
		{
			// laser from the right hand: bright when it is on the UI, dim otherwise
			vec3_t to_target;
			float len = 40.0f;

			if( vr.ui_hit )
			{
				len = vr.ui_dist * vr_worldscale.value;
			}
			else if( vr_aim_hit )
			{
				VectorSubtract( vr_aim_target, vr.hand[h].pos, to_target );
				len = VectorLength( to_target );
			}

			if( vr.ui_hit ) pglColor3f( 0.2f, 1.0f, 1.0f );
			else if( vr_aim_hit ) pglColor3f( 0.3f, 1.0f, 0.3f );
			else pglColor3f( 0.35f, 0.35f, 0.45f );

			VectorScale( vr.hand[h].fwd, 5.0f, a );
			VectorAdd( vr.hand[h].pos, a, b );
			pglVertex3f( b[0], b[1], b[2] );
			VectorScale( vr.hand[h].fwd, len, a );
			VectorAdd( vr.hand[h].pos, a, b );
			pglVertex3f( b[0], b[1], b[2] );

			// a marker where the shot will land
			if( !vr.ui_hit && vr_aim_hit )
			{
				float m = 1.0f + len * 0.01f;

				pglColor3f( 1.0f, 0.2f, 0.2f );
				pglVertex3f( b[0] - m, b[1], b[2] ); pglVertex3f( b[0] + m, b[1], b[2] );
				pglVertex3f( b[0], b[1] - m, b[2] ); pglVertex3f( b[0], b[1] + m, b[2] );
				pglVertex3f( b[0], b[1], b[2] - m ); pglVertex3f( b[0], b[1], b[2] + m );
			}
		}
	}

	pglEnd();

	VR_DrawGripSphere();
	VR_HolsterDrawDebug();
	VR_DrawMeleeDebug();

	pglMatrixMode( GL_MODELVIEW );
	pglPopMatrix();
	pglMatrixMode( GL_PROJECTION );
	pglPopMatrix();
	pglMatrixMode( GL_MODELVIEW );

	pglPopAttrib();
	GL_SelectTexture( saved_tmu );
}

/*
=================
The quick slot selector: three boxes in the world, above the right hand, where the stick was pushed forward.
Move the hand over a box and let go of the stick. The box under the hand lights up.
(The engine decides which one is under the hand: left of the start = 1, above = 2, right = 3)
=================
*/
static void VR_DrawQuickSlots( void )
{
	static cvar_t *on;
	static qboolean was_open;
	static vec3_t local;	// where the hand was when the selector opened, measured from the head position (not turned with the head)
	static const float glyph[3][12] =
	{
		{ -0.25f, -0.5f, 0.0f, 0.5f, 0.0f, -0.5f, 0, 0, 0, 0, 0, 0 },	// 1: flag, then the stem
		{ -0.4f, 0.3f, -0.2f, 0.5f, 0.2f, 0.5f, 0.4f, 0.3f, 0.4f, 0.1f, -0.4f, -0.5f },	// 2
		{ -0.4f, 0.5f, 0.4f, 0.5f, 0.0f, 0.0f, 0.4f, -0.2f, 0.2f, -0.5f, -0.4f, -0.4f }	// 3 (rough)
	};
	static const int glyph_n[3] = { 3, 6, 6 };
	vec3_t start, rightv, upv = { 0, 0, 1 }, to_eye, br, bu, rel, off;
	float yaw, proj[16], view[16], len, side, up;
	int i, k, saved_tmu, unit, selected = 0;

	if( !on ) on = gEngfuncs.pfnGetCvarPointer( "vr_in_qs_on" );
	if( !on || on->value < 0.5f || !vr.hand[1].valid )
	{
		was_open = false;
		return;
	}

	// when the stick is pushed forward: remember where the hand is, measured from the head's position. The boxes stay over
	// that place of the hand, go along when you walk, and turn to face you whichever way you look
	if( !was_open )
	{
		VectorSubtract( vr.hand[1].pos, vr.head_game, local );
		was_open = true;
	}

	VectorAdd( vr.head_game, local, start );

	// the boxes face the head: their right is across the line from the hand to the eyes
	VectorSubtract( vr.head_game, start, to_eye );
	to_eye[2] = 0.0f;
	len = sqrt( to_eye[0] * to_eye[0] + to_eye[1] * to_eye[1] );

	if( len > 1.0f )
		VectorSet( rightv, -to_eye[1] / len, to_eye[0] / len, 0.0f );
	else
	{
		yaw = DEG2RAD( vr.head_game_yaw );
		VectorSet( rightv, sin( yaw ), -cos( yaw ), 0.0f );
	}

	// which box the hand is over (the engine reads this when the stick is let go)
	VectorSubtract( vr.hand[1].pos, start, rel );
	side = rel[0] * rightv[0] + rel[1] * rightv[1];
	up = rel[2];

	if( side < -4.0f ) selected = 1;
	else if( side > 4.0f ) selected = 3;
	else if( up > 5.5f ) selected = 2;

	gEngfuncs.Cvar_SetValue( "vr_in_qs_pick", (float)selected );

	// the boxes stand upright across the way you look at them: 1, 2, 3 run from the left to the right
	VectorCopy( rightv, br );
	VectorCopy( upv, bu );

	Matrix4x4_ToArrayFloatGL( RI.projectionMatrix, proj );
	Matrix4x4_ToArrayFloatGL( RI.worldviewMatrix, view );

	saved_tmu = glState.activeTMU;
	pglPushAttrib( GL_ALL_ATTRIB_BITS );

	for( unit = GL_MaxTextureUnits() - 1; unit >= 0; unit-- )
	{
		GL_SelectTexture( unit );
		pglDisable( GL_TEXTURE_2D );
	}

	pglEnable( GL_BLEND );
	pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_CULL_FACE );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_DEPTH_TEST );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

	pglMatrixMode( GL_PROJECTION );
	pglPushMatrix();
	pglLoadMatrixf( proj );
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadMatrixf( view );

	for( i = 0; i < 3; i++ )
	{
		// slot 1 left, 2 above, 3 right of the point where the stick was pushed (the engine uses the same numbers)
		static char loaded[3][64];
		static int tex[3];
		char name[64], path[128];
		float ox = ( i == 0 ) ? -8.0f : ( i == 2 ? 8.0f : 0.0f );
		float oz = ( i == 1 ) ? 8.0f : 3.0f, hw = 3.0f, hh = 3.0f;
		vec3_t c, p[4];
		int on_this = ( selected == i + 1 ), has_tex = 0;

		VectorMA( start, ox, rightv, c );
		c[2] += oz;

		for( k = 0; k < 4; k++ )
		{
			float sx = ( k == 0 || k == 3 ) ? -hw : hw, sy = ( k < 2 ) ? -hh : hh;

			VectorMA( c, sx, br, p[k] );
			VectorMA( p[k], sy, bu, p[k] );
		}

		// what the game says is in this slot: the logo of the weapon (gfx/vgui/weapons/<name>/640_<name>_slot.tga)
		if( VR_CofSlotName( i + 1, name, sizeof( name )))
		{
			if( Q_stricmp( loaded[i], name ))
			{
				Q_strncpy( loaded[i], name, sizeof( loaded[i] ));
				tex[i] = VR_SlotLogoPath( name, path, sizeof( path )) ? GL_LoadTexture( path, NULL, 0, TF_NOMIPMAP | TF_CLAMP ) : 0;
			}

			has_tex = tex[i] > 0;
		}
		else
		{
			loaded[i][0] = 0;
			tex[i] = 0;
		}

		pglBegin( GL_QUADS );
		if( on_this ) pglColor4f( 0.85f, 0.65f, 0.1f, 0.85f );
		else pglColor4f( 0.05f, 0.05f, 0.05f, 0.7f );
		for( k = 0; k < 4; k++ )
			pglVertex3f( p[k][0], p[k][1], p[k][2] );
		pglEnd();

		if( has_tex )
		{
			static const float uv[4][2] = { { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 } };

			GL_SelectTexture( 0 );
			pglEnable( GL_TEXTURE_2D );
			GL_Bind( 0, tex[i] );
			pglBegin( GL_QUADS );
			pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
			for( k = 0; k < 4; k++ )
			{
				pglTexCoord2f( uv[k][0], uv[k][1] );
				pglVertex3f( p[k][0], p[k][1], p[k][2] );
			}
			pglEnd();
			pglDisable( GL_TEXTURE_2D );
		}

		pglLineWidth( on_this ? 3.0f : 1.5f );
		pglBegin( GL_LINE_LOOP );
		pglColor4f( 1.0f, 1.0f, 1.0f, 0.9f );
		for( k = 0; k < 4; k++ )
			pglVertex3f( p[k][0], p[k][1], p[k][2] );
		pglEnd();

	}

	pglMatrixMode( GL_MODELVIEW );
	pglPopMatrix();
	pglMatrixMode( GL_PROJECTION );
	pglPopMatrix();
	pglMatrixMode( GL_MODELVIEW );

	pglPopAttrib();
	GL_SelectTexture( saved_tmu );
}

/*
=================
VR_BlitSceneToEye

Copies the finished 3D scene of an eye into the eye's texture, from the scene buffer of the engine (resolving the
multisampled one first). Returns false when there is no such buffer (the window is drawn into: the plain copy is used).
=================
*/
static GLuint vr_blit_fbo[2];

static qboolean VR_BlitSceneToEye( int eye, int w, int h )
{
	const gl_rendertarget_t *scene = &tr.targets.scene;
	GLenum status, err;
	static int dbg_count;

	eye &= 1;

	if( !GL_RenderTargetsActive( ) || !scene->fbo || !GL_Support( GL_FRAMEBUFFER_BLIT_EXT ))
		return false;

	// the multisampled buffer is resolved into the scene buffer first
	if( tr.targets.msaa.fbo )
	{
		pglBindFramebuffer( GL_READ_FRAMEBUFFER, tr.targets.msaa.fbo );
		pglBindFramebuffer( GL_DRAW_FRAMEBUFFER, scene->fbo );
		pglBlitFramebuffer( 0, 0, tr.targets.msaa.width, tr.targets.msaa.height, 0, 0, scene->width, scene->height, GL_COLOR_BUFFER_BIT, GL_NEAREST );
	}

	if( !vr_blit_fbo[eye] )
		pglGenFramebuffers( 1, &vr_blit_fbo[eye] );

	pglBindFramebuffer( GL_FRAMEBUFFER, vr_blit_fbo[eye] );
	pglFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, vr.tex[eye], 0 );
	status = pglCheckFramebufferStatus( GL_FRAMEBUFFER );

	if( status != GL_FRAMEBUFFER_COMPLETE )
	{
		if( vr_debug.value )
			gEngfuncs.Con_Printf( "VR debug: eye texture buffer incomplete (0x%x), using the plain copy\n", status );

		GL_BindSceneTarget();
		return false;
	}

	pglBindFramebuffer( GL_READ_FRAMEBUFFER, scene->fbo );
	pglBindFramebuffer( GL_DRAW_FRAMEBUFFER, vr_blit_fbo[eye] );
	pglBlitFramebuffer( 0, 0, scene->width, scene->height, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST );
	err = pglGetError();

	if( vr_debug.value && ( err != GL_NO_ERROR || ( dbg_count++ % 240 ) == 0 ))
		gEngfuncs.Con_Printf( "VR debug: eye %d scene buffer %dx%d (%dx multisampled) blitted into the eye texture %dx%d, GL error 0x%x\n",
			eye, scene->width, scene->height, tr.targets.msaa.samples, w, h, err );

	// leave the scene buffer bound like before
	GL_BindSceneTarget();
	return true;
}

void VR_EndEyePass( int eye )
{
	if( vr_eye_flush.value >= 2.0f ) pglFinish();
	else if( vr_eye_flush.value >= 1.0f ) pglFlush();

	int w, h;

	vr.in_eye_pass = false;

	if( vr_debug.value )
		pglGetIntegerv( GL_VIEWPORT, vr.dbg_viewport[eye & 1] );

	VR_DrawTestScene();
	VR_DrawHands();
	VR_DrawQuickSlots();

	if( vr.use_fbo )
		return;	// already rendered into the eye's own buffer

	GL_GetSceneTargetSize( &w, &h );
	VR_EnsureTextures( w, h );

	// The 3D scene is drawn in a buffer of its own when r_scene_scale is not 1 (a multisampled one with gl_msaa). A plain copy of
	// "what is bound" cannot read a multisampled buffer, and it only reads the right thing if the right buffer is bound, so the
	// finished scene is blitted into the eye's texture from the buffer itself
	if( VR_BlitSceneToEye( eye, w, h ))
	{
		VR_ForgetTextureBinding();
		return;
	}

	// the scene target (or the window) is still bound from R_SetupGL
	pglBindTexture( GL_TEXTURE_2D, vr.tex[eye] );
	pglCopyTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h );
	VR_ForgetTextureBinding();
}

/*
=================
Diagnostic (vr_testscene 3): a room drawn with nothing but SteamVR's own poses and field of view,
exactly the way Valve's sample does it. It bypasses the game, its camera, its projection and its
rig mapping. If THIS warps too, the problem is not in the engine at all.
Everything is in meters in SteamVR's standing space (floor at y = 0).
=================
*/
static void VR_RenderPureTest( int eye )
{
	const HmdMatrix34_t *m = &vr.poses[VR_HMD_INDEX].mDeviceToAbsoluteTracking;
	float Re[3][3], pe[3], proj[16], view[16];
	float l = vr.tan_frustum[eye][0], r = vr.tan_frustum[eye][1];
	float u = vr.tan_frustum[eye][2], dn = vr.tan_frustum[eye][3];
	const float n = 0.05f, f = 100.0f;
	int a, b, c, i, unit, saved_tmu;
	float x;

	for( a = 0; a < 3; a++ )
		for( b = 0; b < 3; b++ )
		{
			Re[a][b] = 0.0f;

			for( c = 0; c < 3; c++ )
				Re[a][b] += m->m[a][c] * vr.eye_rot[eye][c][b];
		}

	for( i = 0; i < 3; i++ )
		pe[i] = m->m[i][3] + m->m[i][0] * vr.eye_offset[eye][0] + m->m[i][1] * vr.eye_offset[eye][1] + m->m[i][2] * vr.eye_offset[eye][2];

	memset( proj, 0, sizeof( proj ));
	proj[0] = 2.0f / ( r - l );
	proj[5] = 2.0f / ( u - dn );
	proj[8] = ( r + l ) / ( r - l );
	proj[9] = ( u + dn ) / ( u - dn );
	proj[10] = -( f + n ) / ( f - n );
	proj[11] = -1.0f;
	proj[14] = -2.0f * f * n / ( f - n );

	// view = inverse of the eye's pose (rotation transposed, translation rotated back)
	memset( view, 0, sizeof( view ));

	for( i = 0; i < 3; i++ )
	{
		for( a = 0; a < 3; a++ )
			view[a * 4 + i] = Re[a][i];

		view[12 + i] = -( Re[0][i] * pe[0] + Re[1][i] * pe[1] + Re[2][i] * pe[2] );
	}

	view[15] = 1.0f;

	saved_tmu = glState.activeTMU;
	pglPushAttrib( GL_ALL_ATTRIB_BITS );

	for( unit = GL_MaxTextureUnits() - 1; unit >= 0; unit-- )
	{
		GL_SelectTexture( unit );
		pglDisable( GL_TEXTURE_2D );
	}

	pglBindFramebuffer( GL_FRAMEBUFFER, vr.eye_fbo[eye & 1] );
	pglViewport( 0, 0, vr.eye_w, vr.eye_h );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_BLEND );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_CULL_FACE );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	pglClearColor( 0.05f, 0.05f, 0.08f, 1.0f );
	pglClear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT );

	pglMatrixMode( GL_PROJECTION );
	pglPushMatrix();
	pglLoadMatrixf( proj );
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadMatrixf( view );

	pglLineWidth( 2.0f );
	pglBegin( GL_LINES );

	for( x = -3.0f; x <= 3.001f; x += 0.5f )
	{
		// floor grid
		pglColor3f( 0.45f, 0.45f, 0.6f );
		pglVertex3f( x, 0.0f, -3.0f ); pglVertex3f( x, 0.0f, 3.0f );
		pglVertex3f( -3.0f, 0.0f, x ); pglVertex3f( 3.0f, 0.0f, x );

		// four walls
		pglColor3f( 0.3f, 0.7f, 0.4f );
		pglVertex3f( x, 0.0f, -3.0f ); pglVertex3f( x, 3.0f, -3.0f );
		pglVertex3f( x, 0.0f, 3.0f ); pglVertex3f( x, 3.0f, 3.0f );
		pglVertex3f( -3.0f, 0.0f, x ); pglVertex3f( -3.0f, 3.0f, x );
		pglVertex3f( 3.0f, 0.0f, x ); pglVertex3f( 3.0f, 3.0f, x );
	}

	for( x = 0.5f; x <= 3.001f; x += 0.5f )
	{
		pglColor3f( 0.8f, 0.8f, 0.3f );
		pglVertex3f( -3.0f, x, -3.0f ); pglVertex3f( 3.0f, x, -3.0f );
		pglVertex3f( 3.0f, x, -3.0f ); pglVertex3f( 3.0f, x, 3.0f );
		pglVertex3f( 3.0f, x, 3.0f ); pglVertex3f( -3.0f, x, 3.0f );
		pglVertex3f( -3.0f, x, 3.0f ); pglVertex3f( -3.0f, x, -3.0f );
	}

	// axes at the center of the play space: red = +x, green = up, blue = +z (toward the back)
	pglColor3f( 1.0f, 0.2f, 0.2f ); pglVertex3f( 0.0f, 0.02f, 0.0f ); pglVertex3f( 1.0f, 0.02f, 0.0f );
	pglColor3f( 0.2f, 1.0f, 0.2f ); pglVertex3f( 0.0f, 0.02f, 0.0f ); pglVertex3f( 0.0f, 1.0f, 0.0f );
	pglColor3f( 0.3f, 0.4f, 1.0f ); pglVertex3f( 0.0f, 0.02f, 0.0f ); pglVertex3f( 0.0f, 0.02f, 1.0f );

	// a white cube two meters in front (-z), at head height
	pglColor3f( 1.0f, 1.0f, 1.0f );
	{
		const float cx = 0.0f, cy = 1.5f, cz = -2.0f, e = 0.25f;
		int sx, sy, sz;

		for( sx = -1; sx <= 1; sx += 2 )
			for( sy = -1; sy <= 1; sy += 2 )
			{
				pglVertex3f( cx + sx * e, cy + sy * e, cz - e ); pglVertex3f( cx + sx * e, cy + sy * e, cz + e );
			}

		for( sy = -1; sy <= 1; sy += 2 )
			for( sz = -1; sz <= 1; sz += 2 )
			{
				pglVertex3f( cx - e, cy + sy * e, cz + sz * e ); pglVertex3f( cx + e, cy + sy * e, cz + sz * e );
			}

		for( sx = -1; sx <= 1; sx += 2 )
			for( sz = -1; sz <= 1; sz += 2 )
			{
				pglVertex3f( cx + sx * e, cy - e, cz + sz * e ); pglVertex3f( cx + sx * e, cy + e, cz + sz * e );
			}
	}

	pglEnd();

	pglMatrixMode( GL_MODELVIEW );
	pglPopMatrix();
	pglMatrixMode( GL_PROJECTION );
	pglPopMatrix();
	pglMatrixMode( GL_MODELVIEW );

	pglBindFramebuffer( GL_FRAMEBUFFER, 0 );
	pglPopAttrib();
	GL_SelectTexture( saved_tmu );
}

// vr_glprobe: for one frame, write down what the GL state is at the stages of the first eye's world pass (the viewport, the scissor, the
// framebuffer and the projection). If something in the game's own renderer moves any of them while it draws, the stage where it
// changes shows it
#ifndef GL_DEPTH_RANGE
#define GL_DEPTH_RANGE	0x0B70
#endif

static int vr_glprobe_frames;

static void VR_GlProbe_f( void )
{
	vr_glprobe_frames = 2;
	gEngfuncs.Con_Printf( "VR glprobe: the next frame's first eye is written down\n" );
}

void VR_ProbeStage( const char *stage )
{
	GLint vp[4] = { 0 }, sc[4] = { 0 }, fbo = 0, dm = 0;
	GLfloat pm[16] = { 0 }, dr[2] = { 0 };
	int sw = 0, sh = 0;

	if( vr_glprobe_frames <= 0 || !vr.in_eye_pass || vr.cur_eye != 0 )
		return;

	pglGetIntegerv( GL_VIEWPORT, vp );
	pglGetIntegerv( GL_SCISSOR_BOX, sc );
	pglGetIntegerv( GL_FRAMEBUFFER_BINDING, &fbo );
	pglGetIntegerv( GL_MATRIX_MODE, &dm );
	pglGetFloatv( GL_PROJECTION_MATRIX, pm );
	pglGetFloatv( GL_DEPTH_RANGE, dr );
	GL_GetSceneTargetSize( &sw, &sh );

	gEngfuncs.Con_Printf( "VR glprobe %-14s viewport %d %d %d %d | scissor %s %d %d %d %d | fbo %d | scene %dx%d | proj [0] %.3f [5] %.3f [8] %.3f [9] %.3f | depth %.2f-%.2f | matrixmode 0x%X\n",
		stage, vp[0], vp[1], vp[2], vp[3], pglIsEnabled( GL_SCISSOR_TEST ) ? "ON" : "off", sc[0], sc[1], sc[2], sc[3], fbo, sw, sh,
		pm[0], pm[5], pm[8], pm[9], dr[0], dr[1], dm );
}

void VR_ProbeFrameEnd( void )
{
	if( vr_glprobe_frames > 0 )
		vr_glprobe_frames--;
}

void VR_FinishFrame( void )
{
	int eye;
	qboolean pure = vr_testscene.value >= 3.0f && vr.have_buffers;

	if( pure )
	{
		VR_RenderPureTest( 0 );
		VR_RenderPureTest( 1 );
	}

	if( vr.use_fbo )
		pglBindFramebuffer( GL_FRAMEBUFFER, 0 );

	pglFlush();

	// the headset sets the pace. Vsync of the desktop window would hold every frame back to the monitor's refresh rate
	{
		static cvar_t *vsync;

		if( !vsync )
			vsync = gEngfuncs.pfnGetCvarPointer( "gl_vsync" );

		if( vsync && vsync->value != 0.0f )
		{
			gEngfuncs.Cvar_SetValue( "gl_vsync", 0.0f );
			gEngfuncs.Con_Printf( "VR: gl_vsync is off while the headset is in use\n" );
		}
	}

	if( vr_finish.value )
		pglFinish();

	for( eye = 0; eye < 2; eye++ )
	{
		Texture_t tex;
		VRTextureBounds_t bounds;
		int err;

		tex.handle = (void *)(uintptr_t)(( vr.use_fbo || pure ) ? vr.eye_tex[eye] : vr.tex[eye] );
		tex.eType = VR_TEXTURE_OPENGL;
		tex.eColorSpace = VR_COLORSPACE_GAMMA;

		bounds.uMin = 0.0f;
		bounds.uMax = 1.0f;
		bounds.vMin = 0.0f;
		bounds.vMax = 1.0f;

		if( vr_sym_proj.value && !pure && vr.sym_tan_x > 0.0f && vr.sym_tan_y > 0.0f )
		{
			bounds.uMin = bound( 0.0f, vr.eye_bounds[eye][0], 1.0f );
			bounds.uMax = bound( 0.0f, vr.eye_bounds[eye][1], 1.0f );
			bounds.vMin = bound( 0.0f, vr.eye_bounds[eye][2], 1.0f );
			bounds.vMax = bound( 0.0f, vr.eye_bounds[eye][3], 1.0f );
		}

		err = vr.compositor->Submit( eye, &tex, &bounds, VR_SUBMIT_DEFAULT );

		if( err != VR_COMPOSITOR_OK && vr.err_prints++ < 10 )
			gEngfuncs.Con_Printf( S_ERROR "VR: Submit failed for eye %d (code %d)\n", eye, (int)err );
	}

	pglFlush();

	vr.frame_done = true;
	VR_DrainGLErrors();

	if( vr_dump_done )
	{
		vr_dump_done = false;
		vr_dump_bones_done = false;
		vr_dump_bones_n = 0;
		gEngfuncs.Cvar_SetValue( "vr_vm_dump_tex", 0.0f );
	}

	// The eye images are captured. Clear the window to transparent so that everything the engine
	// draws next (HUD, menus, subtitles) lands on its own and can be shown on the floating UI panel.
	{
		GLfloat clear[4];
		GLboolean scissor = pglIsEnabled( GL_SCISSOR_TEST );

		pglGetFloatv( GL_COLOR_CLEAR_VALUE, clear );

		if( scissor )
			pglDisable( GL_SCISSOR_TEST );

		pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		pglClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
		pglClear( GL_COLOR_BUFFER_BIT );
		pglClearColor( clear[0], clear[1], clear[2], clear[3] );

		if( scissor )
			pglEnable( GL_SCISSOR_TEST );
	}

	if( vr_debug.value && ++vr.debug_frames >= 72 )
	{
		vr.debug_frames = 0;
		gEngfuncs.Con_Printf( "VR debug: eye0 tan L%.3f R%.3f U%.3f D%.3f (rot %.2f deg), eye1 tan L%.3f R%.3f U%.3f D%.3f (rot %.2f deg)\n",
			vr.tan_frustum[0][0], vr.tan_frustum[0][1], vr.tan_frustum[0][2], vr.tan_frustum[0][3], vr.eye_rot_deg[0],
			vr.tan_frustum[1][0], vr.tan_frustum[1][1], vr.tan_frustum[1][2], vr.tan_frustum[1][3], vr.eye_rot_deg[1] );
		gEngfuncs.Con_Printf( "VR debug: eye offsets %.4f %.4f %.4f / %.4f %.4f %.4f m, recommended %ux%u, fbo %d (%dx%d), window %dx%d\n",
			vr.eye_offset[0][0], vr.eye_offset[0][1], vr.eye_offset[0][2], vr.eye_offset[1][0], vr.eye_offset[1][1], vr.eye_offset[1][2],
			vr.rec_w, vr.rec_h, vr.use_fbo, vr.eye_w, vr.eye_h, gpGlobals->width, gpGlobals->height );
		gEngfuncs.Con_Printf( "VR debug: GL viewport after eye0 %d %d %d %d, after eye1 %d %d %d %d, head %.3f %.3f %.3f m, scale %.2f, fovscale %.2f\n",
			vr.dbg_viewport[0][0], vr.dbg_viewport[0][1], vr.dbg_viewport[0][2], vr.dbg_viewport[0][3],
			vr.dbg_viewport[1][0], vr.dbg_viewport[1][1], vr.dbg_viewport[1][2], vr.dbg_viewport[1][3],
			vr.head_pos[0], vr.head_pos[1], vr.head_pos[2], vr_worldscale.value, vr_fov_scale.value );
		gEngfuncs.Con_Printf( "VR debug: weapon hook asked %d times, applied %d times (0 applied means the weapon is not drawn through the normal viewmodel path)\n", vr.vm_asked, vr.vm_applied );
		vr.vm_asked = vr.vm_applied = 0;

		if( vr_cam_have )
		{
			// stand still and keep your head still: these should all be (nearly) zero
			gEngfuncs.Con_Printf( "VR debug: game camera moved in the last second: yaw %.3f, pitch %.3f, roll %.3f degrees, origin %.3f %.3f %.3f units\n",
				vr_cam_max[1] - vr_cam_min[1], vr_cam_max[0] - vr_cam_min[0], vr_cam_max[2] - vr_cam_min[2],
				vr_cam_max[3] - vr_cam_min[3], vr_cam_max[4] - vr_cam_min[4], vr_cam_max[5] - vr_cam_min[5] );
			vr_cam_have = false;
		}
	}
}

// true while the engine is drawing the VR eye, scope and water pictures. The plain window path has no per-eye colour clear
// of its own, so what the last frame left in the window (the other eye, the HUD, the console) used to show through wherever
// nothing was drawn: the black sky "warp".
static qboolean vr_scene_loop;

void VR_SetSceneLoop( qboolean on )
{
	vr_scene_loop = on;
}

qboolean VR_ClearColorWanted( void )
{
	return vr_scene_loop && VR_IsActive( );
}
