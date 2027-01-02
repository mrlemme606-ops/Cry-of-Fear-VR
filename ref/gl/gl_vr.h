/*
gl_vr.h - OpenVR (SteamVR) stereo output for the GL renderer
Cry of Fear VR project, milestone 1: head-tracked stereo view.
Copyright (C) 2026 contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
*/
#ifndef GL_VR_H
#define GL_VR_H

#include "gl_local.h"
#include <stdint.h>

void VR_InitCvars( void );

// VR water reflections (gl_vr_water.c)
struct msurface_s;
void VR_WaterInit( void );
void VR_WaterShutdown( void );
void VR_WaterNote( const struct msurface_s *warp );
void VR_WaterFrameStart( void );
qboolean VR_WaterSetupPass( int eye, const ref_viewpass_t *eyepass, ref_viewpass_t *out );
qboolean VR_WaterPassActive( void );
const float *VR_WaterEyeOrigin( void );
void VR_WaterSetupGL( void );
void VR_WaterEndPass( void );
qboolean VR_WaterBegin( void );
void VR_WaterEnd( void );
qboolean VR_SymProjActive( void );
int VR_CurrentEye( void );

// keeps Cry of Fear's client.dll renderer in step with the eye passes (gl_vr_cof.c)
void VR_CofInitCvars( void );
qboolean VR_CofActive( void );		// client.dll found, checked and the re-arm is switched on
qboolean VR_CofFrameArmed( void );	// this frame's eye passes are being re-armed
qboolean VR_CofKeepPrepass( void );
qboolean VR_CofDualModel( char *out, int size );
qboolean VR_CofLadderActive( char *anim, size_t size );
void VR_CofLadderInfo( char *out, size_t size );
qboolean VR_CofDualRaw( void );
qboolean VR_CofSlotName( int slot, char *out, size_t size );
qboolean VR_CofDrawDual( const float *origin, const float *pitch_yaw_roll );
void VR_CofDualCap( const float *origin, const float *pitch_yaw_roll, const char *modelname );
void R_VRDrawDualCap( cl_entity_t *e, qboolean mirror );
void VR_DrawScopeLens( void );
void VR_ForearmPlane( const vec3_t wrist, const vec3_t elbow, float behind, float pitch, float yaw, vec3_t c, vec3_t n );
qboolean VR_CofDrawDualSelf( const float *origin, const float *pitch_yaw_roll, const char *modelname );	// the same, drawn by our own studio renderer
void VR_DrawDualWeapon( void );
float VR_CofDepthMax( void );
void VR_CofBeginFrame( void );
void VR_CofBeforePass( const void *frustum_planes, const float *eyeorigin, const float *eyeangles );
void VR_CofHideSecondary( qboolean hide );
qboolean VR_CofHideDeathArm( void );
qboolean vr_dual_hide_game_copy( void );
qboolean vr_dual_hide_any( void );
const char *VR_CurrentWeaponModel( void );
void VR_CofEndFrame( void );
void VR_CofWaterParams( void );
void VR_ProbeStage( const char *stage );
void VR_ProbeFrameEnd( void );
void VR_CofAfterPass( void );
void VR_CofScreenBegin( void );	// around pfnDrawTransparentTriangles
void VR_CofScreenEnd( void );	// after each R_RenderScene: the game's screen size is the window's again
qboolean VR_GetPassSize( int *width, int *height );
qboolean VR_BeginEventPose( void );
qboolean VR_GripDebug( void );
void VR_DrawGripSphere( void );
qboolean VR_HolsterDebug( void );
void VR_HolsterDrawDebug( void );
qboolean VR_ClimbHide( void );
void VR_MuzzleOffset( vec3_t att, const vec3_t f, const vec3_t l, const vec3_t u );
int VR_GetPvsOrigins( vec3_t out[3] );
qboolean VR_TwoHandActive( void );
qboolean VR_DualCutPlane( vec3_t n, vec3_t c );
qboolean VR_ArmPlane( vec3_t c, vec3_t n );	// the cut of the arm being drawn, before it is fixed to the wrist
void VR_ArmClipApply( const float *plane );
void VR_DualOuterClip( qboolean on );
void VR_GripArmPlane( const vec3_t wrist, const vec3_t elbow, vec3_t c, vec3_t n );
void VR_DualForearmPlane( const vec3_t wrist, const vec3_t elbow, vec3_t c, vec3_t n );
int R_VRDualSplit( const char *model, qboolean hide_arm );	// gl_studio.c
void R_VRDualRestore( void );
qboolean VR_ReloadBoreDir( vec3_t out );
qboolean VR_ReloadBoltInPlace( void );
qboolean VR_TwoHandAim( vec3_t f );
qboolean VR_DualScaleInfo( vec3_t origin, float *scale );
float VR_DualMirrorForced( void );	// -1 = like the game, 0 = never, 1 = always
qboolean VR_DualDebugWanted( void );
qboolean VR_CutEndWanted( void );	// vr_cut_end of the weapon in hand
qboolean VR_DualCuffCut( float *offset );	// the left arm of a dual wield is cut at its glove cuff
qboolean VR_ArmTexture( const char *texname, qboolean dual );
void VR_CofFixLeaks( void );	// what client.dll never frees
void VR_LogMemory( void );	// address space left, on every map load
float VR_DualWristCut( void );	// the arm of the left weapon is cut at the wrist of its model (-1 = off)	// the arm cut of the left weapon of a dual wield
void VR_EndEventPose( qboolean was );
void VR_CofSetHandLight( qboolean valid, qboolean omni, qboolean phone, const float *start, const float *dir, const float *spot );
void VR_NewFrame( void );
qboolean VR_BeginMainPass( const ref_viewpass_t *game );
void VR_SetupEyeView( int eye, const ref_viewpass_t *game, ref_viewpass_t *out );
qboolean VR_GetEyeFrustum( float *left, float *right, float *up, float *down );
void VR_EndEyePass( int eye );
void VR_FinishFrame( void );
qboolean VR_GetEyeTarget( GLuint *fbo, int *width, int *height );

// eye render targets, implemented in gl_fbo.c
qboolean GL_VRCreateEyeTargets( int width, int height );
void GL_VRFreeEyeTargets( void );
GLuint GL_VREyeFBO( int eye );
GLuint GL_VREyeTexture( int eye );

// controller input (gl_vr_input.c)
void *VR_GetSystemTable( void );
void VR_InputInitCvars( void );
void VR_InputPoll( float head_yaw_relative, float head_pitch, qboolean physical_crouch );
uint32_t VR_InputGetDevice( int hand );	// 0 = left, 1 = right, 0xFFFFFFFF = none

// helpers for the UI panel (gl_vr_ui.c)
qboolean VR_IsActive( void );
void *VR_GetInterface( const char *fntable_name );
void VR_GetHeadMatrix( float m[3][4] );
void VR_UIUpdate( void );
void VR_UIInitCvars( void );
void VR_UISetPointer( qboolean visible, float u, float v );
void VR_UISetPointerLeft( qboolean visible, float u, float v );
void VR_UIMapToWindow( float *u, float *v );	// a point of the panel -> the same point of the window (the panel may show a scaled up part of it)
qboolean VR_UIKbdRayHit( const float origin[3], const float dir[3], int *key, float *u, float *v, float *dist );
void VR_UISetPointerKb( int idx, qboolean visible, float u, float v );
qboolean VR_UIRayHit( const float origin[3], const float dir[3], float *u, float *v, float *dist );
qboolean VR_GetViewModelPose( vec3_t origin, vec3_t angles );

float VR_GetViewModelScale( void );
void VR_HideModelMeshes( studiohdr_t *hdr );	// the parts of a model matching vr_vm_hide_tex (the sleeve) are no longer drawn by anyone
int VR_ViewModelMeshMode( int mesh, const char *texname );	// 0 = draw, 1 = hide, 2 = draw cut off at the wrist
qboolean VR_NoScenePrepare( void );
void VR_UIProbe( void );
void VR_KeyWindowAlpha( void );
qboolean VR_UIWindowCovered( void );
void VR_UITrace( const char *what );
void VR_SetSceneLoop( qboolean on );
qboolean VR_ClearColorWanted( void );
void VR_ViewModelCutFollow( int side, qboolean valid, const vec3_t wrist, const vec3_t dir );
qboolean VR_CutFollowWanted( void );
qboolean VR_CutBoneMatch( int side, const char *bonename );
qboolean VR_ViewModelFrozen( void );
qboolean VR_WantBoneDump( const char *modelname );
qboolean VR_ViewModelBoneHidden( const char *bonename );
qboolean VR_ViewModelLock( int *seq, float *frame );
qboolean VR_IsIdleLabel( const char *label );
void VR_DrainGLErrors( void );
void VR_DumpSequences( void );
qboolean VR_FrameDone( void );
qboolean VR_GetHandPose( int hand, float m[3][4], uint32_t *device );
void VR_HUDCapture( void );
qboolean VR_GetLeftHandPose( vec3_t origin, vec3_t angles );
float VR_GetLeftHandScale( void );
const char *VR_LeftHandModel( void );
void VR_SetHandPass( qboolean left );
void VR_TurnFrame( vec3_t frame[3], vec3_t carried[3], float pitch, float yaw, float roll );	// turn a frame (and vectors that travel with it) around its own axes
void VR_AxesToAngles( const vec3_t f, const vec3_t l, const vec3_t u, vec3_t angles );	// entity angles of an orientation (the pitch is stored negated)
qboolean VR_GetLeftHandPoseOfs( vec3_t origin, vec3_t angles, const float *ofs );
void VR_SetLeftHandAnchor( const vec3_t pos, const float *ofs, const vec3_t frame[3] );	// the universal left hand sits at this point instead of the controller (NULL = back at the controller)
void VR_LeftHandPoseAt( const vec3_t at, const vec3_t frame[3], const float *ofs, vec3_t origin, vec3_t angles );	// where the left hand model sits for a hand at this place, turned like this frame
qboolean VR_GetLeftHandPoseAxes( vec3_t origin, vec3_t angles, const float *ofs, vec3_t axes[3] );
qboolean VR_GetHandBasis( int hand, vec3_t pos, vec3_t fwd, vec3_t left, vec3_t up );
void VR_GetHeadGame( vec3_t pos, float *yaw );

// magazines and loose rounds (gl_vr_items.c)
#define VR_MAX_ITEMS	24
enum { VRI_NONE = 0, VRI_MAG, VRI_ROUND };

typedef struct
{
	int		type;			// VRI_MAG, VRI_ROUND
	char		weapon[32];		// whose it is (v_glock ...)
	char		model[64];		// what is drawn: the weapon's model for a magazine, a shell model for a round
	char		bones[128];		// magazine: the bones of the weapon model that are the magazine
	int		rounds, kind;		// rounds in it, and which ammo they are
	qboolean	unlimited, mirror;
	float		scale, length;		// draw scale, and for a round its real length in units
} vr_item_t;

typedef struct
{
	char		model[64];
	char		bones[128];		// only these bones are drawn (empty: the whole model)
	vec3_t		origin;			// where its middle is
	vec3_t		axes[3];		// forward, left, up. for a round, forward is the way it points
	float		scale, length;
	qboolean	mirror;
} vr_itemdraw_t;

void VR_ItemsInit( void );
void VR_ItemsUpdate( void );
void VR_ItemsClear( void );
int VR_ItemSpawn( const vr_item_t *it, const vec3_t org, const vec3_t vel, const vec3_t axes[3] );
void VR_ItemStartSlide( int idx, const vec3_t from, const vec3_t dir, float len );
void VR_ItemSlideFrame( const vec3_t from, const vec3_t dir );
int VR_ItemNear( const vec3_t p );
qboolean VR_ItemTake( int idx, vr_item_t *out );
void VR_ItemDrawSetup( const vr_item_t *it, const vec3_t org, const vec3_t axes[3], vr_itemdraw_t *out );
qboolean VR_ItemDraw( int idx, vr_itemdraw_t *out );

// manual reloading (gl_vr_reload.c)
qboolean VR_ReloadNameInList( const char *list, const char *name );
void VR_ReloadLandSound( int type, const float *pos );
qboolean VR_ReloadMuteEvents( const char *label );
qboolean VR_ReloadSpin( float *deg );
qboolean VR_ReloadSeat( vec3_t pos, qboolean *snap );	// the hand drawn from the weapon is to hold its magazine on this spot
qboolean VR_ReloadWeaponHandCut( float *cut, float *pitch, float *yaw );
qboolean VR_ReloadMagMove( vec3_t move );
qboolean VR_ReloadHandTurn( float rot[3][3], vec3_t pivot, vec3_t to );	// a round on its way in turns the hand that holds it
qboolean VR_ReloadMagList( const char **bones );	// the magazine bones of the gun in hand
void VR_ReloadNoteHeldMag( const vec3_t middle );	// where the magazine in the hand is drawn
qboolean VR_ReloadExtraDraw( int which, vr_itemdraw_t *out );
typedef struct
{
	qboolean	hide;		// draw no left hand at all
	qboolean	weapon_model;	// draw the left arm of the weapon in hand instead of the universal hand
	int		seq;
	float		frame;
	float		scale;
	vec3_t		origin, angles;
	qboolean	seq_auto;	// seq is not known: the reload animation of the model is taken (its name says "reload")
	qboolean	axes_on;	// draw straight from axes (forward, left, up), the angles are only an approximation of them
	vec3_t		axes[3];
} vr_rl_left_t;

void VR_ReloadInitCvars( void );
qboolean VR_LeftGripping( void );
void R_StudioForceBuiltin( qboolean on );
void VR_SetDualPass( qboolean on );
qboolean VR_DualAnimPlays( const char *label );
void R_StudioSetDualPose( qboolean on, const char *model, const float *origin, const float *vang );
int R_StudioDualHits( void );
int R_StudioDualPoints( void );
int R_StudioDualAll( void );
int R_StudioCamDraws( void );
qboolean R_StudioDrawDualEntity( cl_entity_t *e, const char *modelname, qboolean mirror, qboolean playing );
void VR_ReloadTick( void );
void VR_ReloadSetGunPose( const vec3_t origin, const vec3_t angles, float scale );
void VR_ReloadObserve( const char *label, float animtime );
int VR_ReloadBoneZone( const char *bonename );
void VR_ReloadZoneAccum( int zone, const float *pos );
void VR_ReloadZoneFlush( void );
qboolean VR_ReloadBoneHidden( qboolean left_pass, const char *bonename, qboolean base_hidden );
qboolean VR_ReloadIsBoltBone( const char *bonename );
qboolean VR_ReloadBoltOffset( float off[3], float *rot );	// rot: degrees the bolt handle is turned
qboolean VR_ReloadWantsIdle( void );
qboolean VR_ReloadKick( float *back, float *pitch );	// recoil of a shotgun / rifle shot, in place of its animation
void VR_SetKickPass( qboolean on );	// the weapon pose asked for is the drawn one
qboolean VR_ReloadTwoHandAim( void );
qboolean VR_ReloadWeaponTwoHanded( void );
qboolean VR_SkyModelsOn( void );
qboolean VR_GetPoseAxes( vec3_t f, vec3_t l, vec3_t u );
qboolean VR_GetViewModelAxes( vec3_t f, vec3_t l, vec3_t u );
qboolean VR_ViewModelMirror( void );
int VR_EyePrepass( void );
int VR_AnimOverride( const char *label );
qboolean VR_AnimPlays( int seq, const char *label );
int VR_AnimMask( void );
void VR_AnimSetMask( int mask );
void VR_StudioCmds( void );
qboolean VR_HandReady( void );
const char *VR_EmptyHandName( void );
qboolean VR_EntityHidden( const cl_entity_t *e );
float R_StudioModelRadius( model_t *mod );
qboolean VR_ScopePass( void );
void VR_ScopeSetDelta( const float m[3][4] );
const char *VR_ScopeBoneName( void );
qboolean VR_ScopeDebug( void );
qboolean VR_SetupScopeView( const ref_viewpass_t *game, ref_viewpass_t *out );
void VR_EndScopePass( void );
qboolean VR_CenterWanted( void );
void VR_CenterAccum( const float *p );
void VR_CenterFinish( void );
const float *VR_ReloadRightOffsets( void );
qboolean VR_ReloadLeftDraw( vr_rl_left_t *d );
void VR_HolsterInitCvars( void );
void VR_HolsterTick( void );
qboolean VR_GetRealHandBasis( int hand, vec3_t pos, vec3_t fwd, vec3_t left, vec3_t up );
qboolean VR_SupportCapture( vec3_t rel[4] );
qboolean VR_HolsterRightEmpty( void );
qboolean VR_HolsterSupport( void );
qboolean VR_HolsterHidesDual( void );
qboolean VR_GetWeaponHand( vec3_t pos, vec3_t fwd, vec3_t left, vec3_t up );
qboolean VR_RightEmptyBegin( vec3_t origin, vec3_t angles, vec3_t axes[3] );	// an empty right hand: the left hand model, mirrored
void VR_RightEmptyEnd( void );
qboolean VR_RightFistBegin( vec3_t origin, vec3_t angles, vec3_t axes[3], float *scale );	// (ended by VR_RightEmptyEnd)
int VR_HolsterPouchHand( void );
void VR_PouchDraw( const vec3_t origin, const vec3_t angles, float scale );
qboolean VR_HolsterDraw( int idx, vec3_t origin, vec3_t angles, float *scale, char *model, size_t modelsize );	// the weapon in holster idx, if one is to be drawn
qboolean VR_HolsterHidesWeapon( void );	// the weapon in the hand is put away (the game would not do it): not drawn
qboolean VR_ReloadCasingDraw( int idx, vec3_t origin, vec3_t angles, float *scale, float *length, char *model, size_t modelsize );	// a round thrown out of the gun
qboolean VR_ReloadBoltFollows( const char *bonename );
qboolean VR_ReloadWantsModelDump( void );	// once per weapon whose bones are guessed: the renderer prints its bones and animations	// this bone (the left arm) moves with the pump
qboolean VR_ReloadCut( float *cut, float *pitch, float *yaw, qboolean *off, qboolean *basis, vec3_t fwd, vec3_t left, vec3_t up, vec3_t pos, qboolean *has_pos );

// weapon colliders: VR native melee (gl_vr_melee.c)
extern convar_t vr_hb_x, vr_hb_y, vr_hb_z, vr_hb_sx, vr_hb_sy, vr_hb_sz, vr_hb_pitch, vr_hb_yaw, vr_hb_roll, vr_hb_dmg, vr_hb_melee;
extern convar_t vr_hbl_x, vr_hbl_y, vr_hbl_z, vr_hbl_sx, vr_hbl_sy, vr_hbl_sz, vr_hbl_pitch, vr_hbl_yaw, vr_hbl_roll;
void VR_MeleeInitCvars( void );
void VR_MeleeFrame( void );
void VR_MeleePushback( int hand, vec3_t out );
qboolean VR_HitboxDebug( void );
void VR_DrawMeleeDebug( void );
qboolean VR_HbFitWanted( void );
void VR_HbFitAccum( const float *p );
void VR_HbFitFinish( void );
qboolean VR_WeaponBasis( int hand, vec3_t grip, vec3_t f, vec3_t l, vec3_t u );
float VR_WorldScale( void );
qboolean VR_IsMeleeModel( const char *base );
qboolean VR_LeftFistWanted( void );
qboolean VR_LeftHandShown( void );
void VR_NoteLeftDraw( int kind );
qboolean VR_DualCutFollowWanted( void );
qboolean VR_ReloadLeftBusy( void );
qboolean VR_GetLeftFistPose( vec3_t origin, vec3_t f, vec3_t l, vec3_t u, float *scale );
qboolean VR_LeftFistBasis( vec3_t grip, vec3_t f, vec3_t l, vec3_t u );
int VR_EmptyHandSeq( void );
void VR_SetLeftFistPass( qboolean on );

#endif // GL_VR_H
