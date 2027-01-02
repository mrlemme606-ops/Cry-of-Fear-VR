/*
gl_vr_reload.c - manual (physical) reloading for the VR weapons
Cry of Fear VR project

Reloading works like this:
  B (eject)           the magazine leaves the gun (it is hidden), or pull it out with the left trigger on the gun
  left trigger        at your hip: a fresh magazine appears in your left hand
  move it into gun    the magazine goes in
  left trigger        on the slide / bolt: pull it back and let go (only needed when the gun was empty)
Once the sequence is complete, the real reload key is pressed for you, so the game does the ammo book keeping,
while the gun and your hands stay in the pose we draw. Nothing here changes ammo by itself.

Left grip near the gun: two-handed hold (the gun's own left arm is shown, the free left hand is hidden).

Everything that depends on a weapon model is in the table below (bone names, animation frames).
Positions of the grab zones are taken from the real geometry of the magazine and slide meshes.

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.
*/
#include "gl_vr.h"
#include "xash3d_mathlib.h"

#define PM_WORLD_ONLY	0x00000008	// trace against the world only (from pm_defs.h)

// bit layout of vr_in_buttons / vr_in_mask (must match gl_vr_input.c and engine/client/input/in_vr.c)
enum
{
	RLB_RTRIGGER = 0, RLB_LTRIGGER, RLB_RGRIP, RLB_LGRIP, RLB_A, RLB_B, RLB_X, RLB_Y
};

enum
{
	RULE_NONE = 0,	// no bolt to work
	RULE_RACK,	// when the gun was empty: pull the bolt back and let go after putting the magazine in
	RULE_LOCKED	// when the gun was empty: the bolt sits back by itself, grab it and let go
};

typedef struct
{
	const char	*model;		// file name without path and extension
	int		mag_seq, mag_frame;	// left hand holding the magazine (animation of the weapon model)
	int		bolt_seq, bolt_frame;	// left hand on the bolt. seq -1 = no animation, the free left hand is used
	const char	*mag_bones;	// exact bone names of the magazine and its bullets, separated with +
	const char	*bolt_bone;	// exact bone name of the slide / bolt / charging handle
	const char	*left_bones;	// bones of the left arm in this model (^ at the start = starts with)
	float		travel;		// how far the bolt goes back, model units
	int		rule;
	qboolean	eject_finishes;	// the eject button finishes a reload that waits for the bolt (Ruger)
	qboolean	reload;		// manual reloading is supported (otherwise only the two-handed grip)
	qboolean	aim2h;		// the left hand steers the gun when held with two hands
	qboolean	force_rack;	// the bolt always has to be worked (the empty animation of this gun is not known)
	int		shells;		// > 0: a pump gun loaded shell by shell by hand, this many fit (the shotgun). The pump is bolt_bone
	int		cyl;		// > 0: a revolver, this many rounds fit in the cylinder. The cylinder is bolt_bone
	int		rifle;		// > 0: a bolt-action rifle, this many rounds fit. The bolt handle is bolt_bone
	qboolean	fallback;	// the bone names of mag_bones / bolt_bone are guesses: if no such bone is ever seen, the zones sit where vr_rl_fb_* says
	const char	*bolt_move;	// more bones that move with the bolt (they do not decide where its zone is)
	qboolean	unlimited;	// it never runs out of ammo (the Famas): there is always a magazine to take
} vr_rl_def_t;

static const vr_rl_def_t rl_defs[] =
{
	// model, mag seq/frame, bolt seq/frame, magazine bones, bolt bone, left arm bones, travel, rule, eject finishes, reload, aim2h, force_rack
	{ "v_glock", 5, 30, 5, 75, "mag+bull0t", "slaidlol", "^l_", 3.0f, RULE_LOCKED, false, true, false, false },
	{ "v_vp70", 7, 47, 7, 75, "magazine+bullet2+bullet1", "slide", "^l_", 3.0f, RULE_LOCKED, false, true, false, false },
	{ "v_p345", 5, 30, -1, 0, "p_mag+p_bullets", "p_slide", "^l_", 3.0f, RULE_LOCKED, true, true, false, false },
	{ "v_g43", 29, 50, 28, 133, "Mag+rounds", "Bolt", "^l_", 3.0f, RULE_LOCKED, false, true, true, false },
	{ "v_mp5", 3, 55, 3, 15, "bone_mag", "bone_bolt", "^l_+lhand_sleevedummy+upperarm_dummyL", 3.0f, RULE_RACK, false, true, true, false },
	{ "v_m16", 4, 40, -1, 0, "houseofbullets+bulatz", "cockpuller", "^l_", 2.5f, RULE_RACK, false, true, true, false },
	// two-handed grip only, for now
	// the bolt is found by name (vr_vm_dump_tex 2 lists the bones if none of these is it); without it the bolt works at a place set with vr_rl_rf_bolt_x/y/z
	{ "v_rifle", -1, 0, -1, 0, "", "bolt+^bolt+^cock+handle+^handle", "^l_", 4.0f, RULE_NONE, false, false, true, false, 0, 0, 5 },
	// the pump is found by name (vr_vm_dump_tex 2 lists the bones if none of these is it). It only moves for the eye: the pump works by the motion of your hand
	{ "v_shotgun", -1, 0, -1, 0, "", "pump+^pump+forend+^slide", "^l_", 4.0f, RULE_NONE, false, false, true, false, 5 },
	// the cylinder swings out (moves to the left) while it is open: rev_swivel (the crane) carries rev_cylinder, the rod and the rounds. The zone is the cylinder
	{ "v_revolver", -1, 0, -1, 0, "", "rev_swivel+rev_cylinder", "^l_", 0.0f, RULE_NONE, false, false, false, false, 0, 5 },
	{ "v_sledgehammer", -1, 0, -1, 0, "", "", "^l_", 0.0f, RULE_NONE, false, false, false, false },
	{ "v_camera", -1, 0, -1, 0, "", "", "^l_", 0.0f, RULE_NONE, false, false, false, false },
	// the Famas: like the M16 (charging handle, magazine behind the grip). Its model has not been looked at yet: mag_seq -2 takes the animation
	// whose name says "reload" (frame 40, like the M16), the bones are found by their likely names, and where none is found the zones are
	// where vr_rl_fb_* put them (vr_rl_debug 1 prints the distances). vr_vm_seqlist and vr_vm_dump_tex 2 give the real numbers and names
	// bones from the model: fam_mag (and its bullets), fam_charginghandle, fam_bolt. The animation "reload" is the one with the hand on the magazine
	{ "v_famas", -2, 40, -1, 0, "fam_mag+fam_bullets+fam_bulletgay", "fam_charginghandle", "^l_", 2.5f, RULE_RACK, false, true, true, false, 0, 0, 0, false, "fam_bolt", true },
	{ "v_booklazer", -1, 0, -1, 0, "", "", "^l_", 0.0f, RULE_NONE, false, false, false, false },
	{ "v_axe", -1, 0, -1, 0, "", "", "^l_", 0.0f, RULE_NONE, false, false, false, false },
};

#define RL_DEF_COUNT	( (int)( sizeof( rl_defs ) / sizeof( rl_defs[0] )))

// The hand positions that come with the game, per weapon: slot 0 = the left hand with a magazine, 1 = the left hand on the slide or
// charging handle, 2 = the right hand's weapon while reloading. Values: x y z pitch yaw roll scale cut cutpitch cutyaw (the same as
// vr_rl_set). A vr_reload_<weapon>.cfg written by vr_rl_save replaces them
static const struct
{
	const char	*model;
	float		ofs[3][10];
} rl_default_ofs[] =
{
	{ "v_famas", {
		{ -8.0f, -6.0f, -1.0f, 0.0f, -10.0f, 70.0f, 1.0f, 7.0f, 60.0f, 0.0f },
		{ 1.0f, -1.0f, -2.0f, 0.0f, 0.0f, 60.0f, 1.0f, 6.0f, 0.0f, -20.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_g43", {
		{ -5.0f, 3.0f, -1.0f, 20.0f, -60.0f, 0.0f, 1.0f, 5.4f, 0.0f, 0.0f },
		{ -2.0f, 2.5f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.5f, 30.0f, -20.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_glock", {
		{ 0.0f, -12.0f, -1.0f, -80.0f, 40.0f, 150.0f, 1.0f, 4.45f, 40.0f, 0.0f },
		{ 1.5f, 2.0f, -2.0f, 0.0f, 0.0f, 70.0f, 1.0f, 7.5f, 0.0f, -30.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_m16", {
		{ 0.0f, 0.0f, 4.0f, 0.0f, 0.0f, 90.0f, 1.0f, 5.0f, 0.0f, 40.0f },
		{ 1.0f, -1.0f, -2.7f, 0.0f, 0.0f, 90.0f, 1.0f, 4.0f, 30.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_mp5", {
		{ 4.0f, -3.0f, 6.0f, 45.0f, 0.0f, 70.0f, 1.0f, 6.0f, 0.0f, 0.0f },
		{ -1.0f, 0.0f, -2.0f, 0.0f, 0.0f, 70.0f, 1.0f, 6.0f, 30.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_p345", {
		{ -2.0f, -10.0f, 3.0f, -20.0f, 0.0f, 140.0f, 1.0f, 3.45f, -20.0f, -40.0f },
		{ 2.0f, -2.0f, -0.5f, 0.0f, 40.0f, 70.0f, 1.0f, 8.0f, 0.0f, 20.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_revolver", {
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_rifle", {
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f },
		{ 1.0f, -1.0f, -2.0f, 0.0f, 0.0f, 120.0f, 1.0f, 6.0f, 0.0f, -10.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_shotgun", {
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_vp70", {
		{ 0.0f, -6.0f, 5.0f, 0.0f, 0.0f, 120.0f, 1.0f, 5.5f, -30.0f, 0.0f },
		{ 2.0f, 3.0f, -1.8f, 0.0f, 0.0f, 70.0f, 1.0f, 9.0f, 0.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
};

enum { RLE_EJECT = 0, RLE_MAGGRAB, RLE_MAGIN, RLE_BOLTBACK, RLE_BOLTFWD, RLE_MAGDROP, RLE_INSERT, RLE_COUNT };
static const char *rl_event_names[RLE_COUNT] = { "eject", "maggrab", "magin", "boltback", "boltfwd", "magdrop", "insert" };

// The sounds of the reload. Every weapon of the game keeps its reload sounds in its own files, some of them (a slide going back and
// the same slide going forward) in one file. A piece of a file is played with vr_playseg (the engine cuts it out, the file itself is
// never changed). start and end are in hundredths of a second: "00:00:28" is 28. 0 0 = the whole file. Paths are under sound/.
// eject = magazine out (revolver: the cylinder opens), magin = magazine in (revolver: the cylinder closes), boltback / boltfwd =
// slide, bolt, charging handle or pump back / forward, insert = a round going in (revolver, rifle, shotgun)
typedef struct
{
	const char	*path;
	int		start, end;
} rl_seg_t;

typedef struct
{
	const char	*model;
	rl_seg_t	ev[RLE_COUNT];
} rl_sounds_t;

#define RS( path )			{ path, 0, 0 }
#define RSP( path, a, b )		{ path, a, b }
#define RSN				{ NULL, 0, 0 }

// the same for every weapon: a magazine taken out of the pouch (sleeve rubbing), a magazine let go of in the air
static const rl_seg_t rl_uni_maggrab = { "weapons/sleeve_generic3.wav|weaponssleeve_generic3.wav", 0, 0 };
static const rl_seg_t rl_uni_magdrop = { "weapons/generic_ammo_drop.wav", 0, 40 };

//                      eject                                   maggrab  magin                                   boltback                                       boltfwd                                        magdrop insert
static const rl_sounds_t rl_sounds[] =
{
	{ "v_glock",	{ RS( "weapons_new/glock/glock_magout.wav" ), RSN, RS( "weapons_new/glock/glock_magin.wav" ), RS( "weapons_new/glock/glock_rackback.wav" ), RS( "weapons_new/glock/glock_slide.wav" ), RSN, RSN }},
	{ "v_vp70",	{ RS( "weapons_new/vp70/vp70_magout.wav" ), RSN, RS( "weapons_new/vp70/vp70_magin.wav" ), RSP( "weapons_new/vp70/vp70_cock.wav", 0, 30 ), RSP( "weapons_new/vp70/vp70_cock.wav", 30, 62 ), RSN, RSN }},
	{ "v_p345",	{ RS( "weapons_new/p345/p345_magout.wav" ), RSN, RSP( "weapons_new/p345/p345_magin.wav", 45, 0 ), RS( "weapons_new/p345/p345_rackback.wav" ), RS( "weapons_new/p345/p345_slide.wav" ), RSN, RSN }},
	{ "v_g43",	{ RS( "weapons_new/g43/g43_magout.wav" ), RSN, RS( "weapons_new/g43/g43_magin.wav" ), RSP( "weapons_new/g43/g43_cock.wav", 0, 23 ), RSP( "weapons_new/g43/g43_cock.wav", 23, 64 ), RSN, RSN }},
	{ "v_mp5",	{ RS( "weapons_new/mp5_magout.wav" ), RSN, RS( "weapons_new/mp5_magin.wav" ), RS( "weapons_new/mp5_charger_back.wav" ), RS( "weapons_new/mp5_charger_forward.wav" ), RSN, RSN }},
	{ "v_m16",	{ RS( "weapons_new/m16/m16_magout.wav" ), RSN, RS( "weapons_new/m16/m16_magin.wav" ), RS( "weapons_new/m16/m16_cock1.wav" ), RS( "weapons_new/m16/m16_cock2.wav" ), RSN, RSN }},
	// the weapons that get manual reloading later: their sounds are already here
	{ "v_famas",	{ RS( "weapons_new/famas/famas_magout.wav" ), RSN, RS( "weapons_new/famas/famas_magin.wav" ), RSP( "weapons_new/famas/famas_cock.wav", 0, 28 ), RSP( "weapons_new/famas/famas_cock.wav", 29, 62 ), RSN, RSN }},
	{ "v_tmp",	{ RS( "weapons_new/tmp/tmp_magout.wav" ), RSN, RS( "weapons_new/tmp/tmp_magin.wav" ), RS( "weapons_new/tmp/tmp_charger_back.wav" ), RS( "weapons_new/tmp/tmp_charger_forward.wav" ), RSN, RSN }},
	{ "v_browning",	{ RS( "weapons_new/browning/browning_magout.wav" ), RSN, RS( "weapons_new/browning/browning_magin.wav" ), RSN, RSN, RSN, RSN }},
	{ "v_revolver",	{ RSP( "weapons_new/revolver/revolver_cylinder_open.wav", 0, 80 ), RSN, RS( "weapons_new/revolver/revolver_cylinder_close.wav" ), RSN, RSN, RSN, RS( "weapons_new/revolver/revolver_insert.wav" ) }},
	{ "v_rifle",	{ RSN, RSN, RSN, RS( "weapons_new/rifle/rifle_cock_back.wav" ), RS( "weapons_new/rifle/rifle_cock_forward.wav" ), RSN, RS( "weapons_new/rifle/rifle_insert.wav" ) }},
	{ "v_shotgun",	{ RSN, RSN, RSN, RS( "weapons_new/shotgun/pump_back.wav" ), RS( "weapons_new/shotgun/pump_forward.wav" ), RSN, RS( "weapons_new/shotgun/insert.wav" ) }},
};

#define RL_SOUNDS_COUNT	( (int)( sizeof( rl_sounds ) / sizeof( rl_sounds[0] )))

typedef enum
{
	RL_READY = 0,	// normal play
	RL_PULL,		// the left hand is sliding the magazine out of the gun (or back)
	RL_BOLT			// the left hand works the slide / bolt / charging handle
} rl_state_t;

static const char *rl_state_names[] = { "ready", "sliding the magazine", "working the slide / bolt" };

enum { RLZ_NONE = 0, RLZ_MAG, RLZ_BOLT };

static CVAR_DEFINE_AUTO( vr_rl_manual, "1", FCVAR_ARCHIVE, "1 = reload by hand (eject, magazine from your hip, bolt). 0 = the reload button just reloads, like the base game" );
static CVAR_DEFINE_AUTO( vr_rl_instant, "1", FCVAR_ARCHIVE, "1 = the reload takes exactly as long as you take: the game's own reload (and its wait) only starts when you are done, and is ended at once. 0 = the game's reload starts when the magazine comes out, as before" );
static CVAR_DEFINE_AUTO( vr_rl_debug, "0", 0, "print what the reload system is doing, and how far your left hand is from each grab zone" );
static CVAR_DEFINE_AUTO( vr_rl_pouch_down, "26", FCVAR_ARCHIVE, "where the magazine pouch is: units below your head" );
static CVAR_DEFINE_AUTO( vr_rl_pouch_side, "9", FCVAR_ARCHIVE, "where the magazine pouch is: units to your left (negative = right)" );
static CVAR_DEFINE_AUTO( vr_rl_pouch_fwd, "3", FCVAR_ARCHIVE, "where the magazine pouch is: units in front of you" );
static CVAR_DEFINE_AUTO( vr_rl_pouch_radius, "14", FCVAR_ARCHIVE, "how close your left hand has to be to the pouch to take a magazine" );
static CVAR_DEFINE_AUTO( vr_rl_mag_radius, "10", FCVAR_ARCHIVE, "how close the magazine has to be to the magazine well to go in (also to pull it out by hand)" );
static CVAR_DEFINE_AUTO( vr_rl_bolt_radius, "9", FCVAR_ARCHIVE, "how close your left hand has to be to the slide / bolt to grab it" );
static CVAR_DEFINE_AUTO( vr_rl_sg_pull, "5", FCVAR_ARCHIVE, "shotgun: how far your left hand has to move along the gun to work the pump (units)" );
static CVAR_DEFINE_AUTO( vr_rl_sg_eject, "1", FCVAR_ARCHIVE, "shotgun: 1 = working the pump when it did not need it throws the shell in the chamber out, like a real one. 0 = it does not" );
static CVAR_DEFINE_AUTO( vr_rl_sg_gate_back, "7", FCVAR_ARCHIVE, "shotgun: where the shells go in, units behind the place where the left hand grips the gun" );
static CVAR_DEFINE_AUTO( vr_rl_sg_gate_up, "-3", FCVAR_ARCHIVE, "shotgun: where the shells go in, units above the grip (negative = below)" );
static CVAR_DEFINE_AUTO( vr_rl_sg_gate_side, "0", FCVAR_ARCHIVE, "shotgun: where the shells go in, units to the left of the grip" );
static CVAR_DEFINE_AUTO( vr_rl_sg_gate_radius, "7", FCVAR_ARCHIVE, "shotgun: how close the shell has to be to where the shells go in" );
static CVAR_DEFINE_AUTO( vr_rl_rv_swing, "80", FCVAR_ARCHIVE, "revolver: how fast the gun has to be swung to the right (units a second) to close the cylinder. Opening it is only done with B" );
static CVAR_DEFINE_AUTO( vr_rl_rv_tilt, "40", FCVAR_ARCHIVE, "revolver: how far the muzzle has to point up (degrees above level) with the cylinder open for the rounds to fall out" );
static CVAR_DEFINE_AUTO( vr_rl_rv_must_fill, "0", FCVAR_ARCHIVE, "revolver: 1 = the cylinder can only be closed when it is full, or when you carry no more rounds. 0 = close it with as many rounds in it as you put in" );
static CVAR_DEFINE_AUTO( vr_rl_rv_open, "1.4", FCVAR_ARCHIVE, "revolver: how far the cylinder swings out to the left (model units), if its bone is found" );
static CVAR_DEFINE_AUTO( vr_rl_rv_gate_x, "0", FCVAR_ARCHIVE, "revolver: where the rounds go in, relative to the middle of the cylinder: forward along the gun" );
static CVAR_DEFINE_AUTO( vr_rl_rv_gate_y, "0", FCVAR_ARCHIVE, "revolver: where the rounds go in: to the left of the gun" );
static CVAR_DEFINE_AUTO( vr_rl_rv_gate_z, "0", FCVAR_ARCHIVE, "revolver: where the rounds go in: above the middle of the cylinder" );
static CVAR_DEFINE_AUTO( vr_rl_rv_gate_radius, "7", FCVAR_ARCHIVE, "revolver: how close the round has to be to the cylinder to go in" );
static CVAR_DEFINE_AUTO( vr_rl_recoil, "1", FCVAR_ARCHIVE, "shotgun and rifle reloaded by hand: the kick of the gun after a shot (the game's own shot animation, with its pump / bolt work, is not shown). 0 = no kick" );
static CVAR_DEFINE_AUTO( vr_rl_rail, "1", FCVAR_ARCHIVE, "magazines and rounds slide into the gun with your hand. 0 = they go in at once when they are close" );
static CVAR_DEFINE_AUTO( vr_rl_rail_width, "4.5", FCVAR_ARCHIVE, "how exactly you have to aim a magazine at its well" );
static CVAR_DEFINE_AUTO( vr_rl_mag_lift, "3", FCVAR_ARCHIVE, "how far above your left hand the magazine in it is" );
static CVAR_DEFINE_AUTO( vr_rl_slap_speed, "60", FCVAR_ARCHIVE, "MP5: how hard the locked handle has to be slapped down (times 1.3)" );
static CVAR_DEFINE_AUTO( vr_rl_mp5_lock, "1", FCVAR_ARCHIVE, "MP5: a magazine goes in only with the charging handle locked back" );
static CVAR_DEFINE_AUTO( vr_rl_mp5_notch, "1.8", FCVAR_ARCHIVE, "MP5: how far up you move the pulled handle to catch it in the notch" );
static CVAR_DEFINE_AUTO( vr_rl_mp5_rot, "30", FCVAR_ARCHIVE, "MP5: how far the locked handle is turned up (degrees)" );
static CVAR_DEFINE_AUTO( vr_rl_flick_speed, "45", FCVAR_ARCHIVE, "Famas / G43 / MP5: how fast the new magazine has to strike the old one out" );
static CVAR_DEFINE_AUTO( vr_rl_flick_turn, "9", FCVAR_ARCHIVE, "Famas / G43 / MP5: a flick of the gun this fast (radians a second) throws the magazine out, with a new one in your left hand" );
static CVAR_DEFINE_AUTO( vr_rl_sg_port_x, "-5", FCVAR_ARCHIVE, "shotgun ejection port, from the grip point: forward" );
static CVAR_DEFINE_AUTO( vr_rl_sg_port_y, "-1.6", FCVAR_ARCHIVE, "shotgun ejection port: left (negative = right side)" );
static CVAR_DEFINE_AUTO( vr_rl_sg_port_z, "0.6", FCVAR_ARCHIVE, "shotgun ejection port: up" );
static CVAR_DEFINE_AUTO( vr_rl_chamber_x, "0.8", FCVAR_ARCHIVE, "press check: where the round in the chamber shows, forward of the slide / bolt" );
static CVAR_DEFINE_AUTO( vr_rl_chamber_y, "-0.45", FCVAR_ARCHIVE, "press check: left (negative = right)" );
static CVAR_DEFINE_AUTO( vr_rl_chamber_z, "0.1", FCVAR_ARCHIVE, "press check: up" );
static CVAR_DEFINE_AUTO( vr_rl_rv_angle, "75", FCVAR_ARCHIVE, "revolver: how far the cylinder swings out on its crane (degrees)" );
static CVAR_DEFINE_AUTO( vr_rl_rv_sway, "1", FCVAR_ARCHIVE, "revolver: how much the open cylinder moves with your hand. 0 = it stays put" );
static CVAR_DEFINE_AUTO( vr_rl_rf_must_fill, "0", FCVAR_ARCHIVE, "rifle: 1 = once rounds go in, the bolt only closes when it is full or you have no more" );
static CVAR_DEFINE_AUTO( vr_rl_hip_radius, "16", FCVAR_ARCHIVE, "the pouch is all around your hips: how far out from the middle of your body" );
static CVAR_DEFINE_AUTO( vr_rl_hip_height, "9", FCVAR_ARCHIVE, "the pouch: how far above and below hip height (vr_rl_pouch_down below your head)" );
static CVAR_DEFINE_AUTO( vr_rl_eject_fx, "1", FCVAR_ARCHIVE, "1 = working the bolt, pump or slide throws a round out of the gun" );
static CVAR_DEFINE_AUTO( vr_rl_eject_size, "1", FCVAR_ARCHIVE, "size of the round that is thrown out, 1 = the size of a real one" );
static CVAR_DEFINE_AUTO( vr_rl_long_travel, "1.8", FCVAR_ARCHIVE, "how much farther than the model data the bolt / pump of a long gun (rifles, shotgun, M16...) moves, for the eye and for the hand" );
static CVAR_DEFINE_AUTO( vr_rl_rf_lift, "3", FCVAR_ARCHIVE, "rifle: how far your left hand has to move up to lift the bolt handle, and down to lower it again (units)" );
static CVAR_DEFINE_AUTO( vr_rl_rf_lift_vis, "0", FCVAR_ARCHIVE, "rifle: how far the bolt handle is shown lifted (model units), on top of its turn" );
static CVAR_DEFINE_AUTO( vr_rl_rf_rot, "80", FCVAR_ARCHIVE, "rifle: how far the bolt handle turns up (degrees). Negative = the other way, if it turns down" );
static CVAR_DEFINE_AUTO( vr_rl_fb_mag_x, "-4", FCVAR_ARCHIVE, "weapons whose magazine bone is not known (Famas): the magazine well, forward of the weapon's origin" );
static CVAR_DEFINE_AUTO( vr_rl_fb_mag_y, "0", FCVAR_ARCHIVE, "weapons whose magazine bone is not known: the magazine well, to the left" );
static CVAR_DEFINE_AUTO( vr_rl_fb_mag_z, "-3", FCVAR_ARCHIVE, "weapons whose magazine bone is not known: the magazine well, above (negative = below)" );
static CVAR_DEFINE_AUTO( vr_rl_fb_bolt_x, "2", FCVAR_ARCHIVE, "weapons whose bolt bone is not known (Famas): the charging handle, forward of the weapon's origin" );
static CVAR_DEFINE_AUTO( vr_rl_fb_bolt_y, "0", FCVAR_ARCHIVE, "weapons whose bolt bone is not known: the charging handle, to the left" );
static CVAR_DEFINE_AUTO( vr_rl_fb_bolt_z, "4", FCVAR_ARCHIVE, "weapons whose bolt bone is not known: the charging handle, above" );
static CVAR_DEFINE_AUTO( vr_rl_rf_pull, "5", FCVAR_ARCHIVE, "rifle: how far your left hand has to move along the gun to work the bolt (units)" );
static CVAR_DEFINE_AUTO( vr_rl_rf_force, "1", FCVAR_ARCHIVE, "rifle: 1 = once you have started putting rounds in, the bolt can only go forward when the rifle is full, or you carry no more. 0 = any time" );
static CVAR_DEFINE_AUTO( vr_rl_rf_bolt_x, "0", FCVAR_ARCHIVE, "rifle: where the bolt handle is when its bone is not found: forward of the weapon's origin" );
static CVAR_DEFINE_AUTO( vr_rl_rf_bolt_y, "-3", FCVAR_ARCHIVE, "rifle: where the bolt handle is when its bone is not found: to the left (negative = right)" );
static CVAR_DEFINE_AUTO( vr_rl_rf_bolt_z, "2", FCVAR_ARCHIVE, "rifle: where the bolt handle is when its bone is not found: above the weapon's origin" );
static CVAR_DEFINE_AUTO( vr_rl_rf_gate_x, "0", FCVAR_ARCHIVE, "rifle: where the rounds go in, relative to the bolt handle: forward" );
static CVAR_DEFINE_AUTO( vr_rl_rf_gate_y, "0", FCVAR_ARCHIVE, "rifle: where the rounds go in: to the left" );
static CVAR_DEFINE_AUTO( vr_rl_rf_gate_z, "3", FCVAR_ARCHIVE, "rifle: where the rounds go in: above the bolt handle" );
static CVAR_DEFINE_AUTO( vr_rl_rf_gate_radius, "7", FCVAR_ARCHIVE, "rifle: how close the round has to be to where the rounds go in" );
static CVAR_DEFINE_AUTO( vr_rl_bullet_model, "models/shell.mdl", FCVAR_ARCHIVE, "the round you hold in your left hand while loading the revolver" );
static CVAR_DEFINE_AUTO( vr_rl_rifle_model, "models/556shell.mdl", FCVAR_ARCHIVE, "the rifle round (sniper rifle, G43, M16, Famas)" );
static CVAR_DEFINE_AUTO( vr_rl_shell_model, "models/shotgunshell.mdl", FCVAR_ARCHIVE, "the shell you hold in your left hand while loading the shotgun" );
static CVAR_DEFINE_AUTO( vr_rl_shell_x, "3", FCVAR_ARCHIVE, "the shell in the left hand: forward of the controller" );
static CVAR_DEFINE_AUTO( vr_rl_shell_y, "0", FCVAR_ARCHIVE, "the shell in the left hand: to the left of the controller" );
static CVAR_DEFINE_AUTO( vr_rl_shell_z, "0", FCVAR_ARCHIVE, "the shell in the left hand: above the controller" );
static CVAR_DEFINE_AUTO( vr_rl_shell_pitch, "0", FCVAR_ARCHIVE, "the shell in the left hand: pitch degrees" );
static CVAR_DEFINE_AUTO( vr_rl_shell_yaw, "0", FCVAR_ARCHIVE, "the shell in the left hand: yaw degrees" );
static CVAR_DEFINE_AUTO( vr_rl_shell_roll, "0", FCVAR_ARCHIVE, "the shell in the left hand: roll degrees" );
static CVAR_DEFINE_AUTO( vr_rl_shell_scale, "1", FCVAR_ARCHIVE, "the shell in the left hand: size" );
CVAR_DEFINE_AUTO( vr_rl_grip_x, "6", FCVAR_ARCHIVE, "centre of the grip sphere: along the weapon, from the weapon model's own origin (saved per weapon)" );
CVAR_DEFINE_AUTO( vr_rl_grip_y, "0", FCVAR_ARCHIVE, "centre of the grip sphere: sideways" );
CVAR_DEFINE_AUTO( vr_rl_grip_z, "0", FCVAR_ARCHIVE, "centre of the grip sphere: up" );
static CVAR_DEFINE_AUTO( vr_rl_grip_debug, "0", 0, "1 = show all the grab zones of the weapon you hold: two-hand grip (yellow), magazine well (blue), slide / bolt (purple), magazine pouch (orange). Each turns green while your left hand is inside" );
static vec3_t rl_grip_center;
static qboolean rl_grip_valid, rl_grip_inside;
CVAR_DEFINE_AUTO( vr_rl_grip_radius, "12", FCVAR_ARCHIVE, "how close your left hand has to be to the gun for the left grip to hold it with two hands" );
static CVAR_DEFINE_AUTO( vr_rl_travel_scale, "1", 0, "how far the slide / bolt of THIS weapon goes back: 1 = the model's own, 1.5 = half as far again (saved per weapon with vr_rl_save)" );
static CVAR_DEFINE_AUTO( vr_rl_always_rack, "0", FCVAR_ARCHIVE, "1 = the bolt always has to be worked after a reload, not only when the gun was empty" );
static CVAR_DEFINE_AUTO( vr_rl_mute, "reload+clip+slide+bolt+rack+cock+charge+chamber+eject+insert+magin+magout", FCVAR_ARCHIVE, "sounds of the player's weapon whose file name contains one of these parts are muted while you reload by hand" );
static CVAR_DEFINE_AUTO( vr_rl_mute_on, "0", 0, "(internal) the game's reload sounds are muted right now" );
static CVAR_DEFINE_AUTO( vr_rl_ownsound, "", 0, "(internal) the reload sound we are playing, never muted" );
static CVAR_DEFINE_AUTO( vr_rl_tune, "-1", 0, "position tuning (use vr_rl_adjust instead): 0 = left hand with magazine, 1 = left hand on the bolt, 2 = right hand while reloading. -1 = off" );
static CVAR_DEFINE_AUTO( vr_rl_x, "0", 0, "tuning: forward (same directions as vr_vm_grip_x)" );
static CVAR_DEFINE_AUTO( vr_rl_y, "0", 0, "tuning: left" );
static CVAR_DEFINE_AUTO( vr_rl_z, "0", 0, "tuning: up" );
static CVAR_DEFINE_AUTO( vr_rl_pitch, "0", 0, "tuning: pitch degrees" );
static CVAR_DEFINE_AUTO( vr_rl_yaw, "0", 0, "tuning: yaw degrees" );
static CVAR_DEFINE_AUTO( vr_rl_roll, "0", 0, "tuning: roll degrees" );
static CVAR_DEFINE_AUTO( vr_rl_scale, "1", 0, "tuning: size of the left hand model, 1 = the size of the weapon in the right hand (vr_vm_scale)" );
static CVAR_DEFINE_AUTO( vr_rl_cut, "0", 0, "tuning: how far behind the wrist the arm is cut off" );
static CVAR_DEFINE_AUTO( vr_rl_cut_pitch, "0", 0, "tuning: tilt of the arm cut, pitch degrees" );
static CVAR_DEFINE_AUTO( vr_rl_cut_yaw, "0", 0, "tuning: tilt of the arm cut, yaw degrees" );

#define RL_TUNE_SLOTS	3
#define RL_TUNE_VALS	10	// x y z pitch yaw roll, scale, cut, cut pitch, cut yaw

static struct
{
	const vr_rl_def_t *def;
	char		base[48];
	rl_state_t	state;
	qboolean	was_empty;	// the gun was empty when the magazine came out
	qboolean	twohand;
	qboolean	fun_bolt;	// the bolt is worked without a reload going on
	float		bolt_off;	// how far back the bolt is, model units
	float		bolt_start;	// bolt_off when the grab began
	vec3_t		grab_pos;	// left hand position when the grab began

	double		game_start, ignore_until;
	int		pulse_frames;
	qboolean	bolt_back_seen;
	qboolean	need_release;	// the left trigger must be let go before it can grab again
	qboolean	mag_clear;	// the hand has left the magazine well since it took the magazine out
	double		mute_until, eject_time;
	float		obs_anim;
	int		shot_serial;
	qboolean	mute_sent;
	char		snd[RLE_COUNT][64];
	qboolean	seen_reload;
	double		unseen_since;

	char		obs[40];	// animation of the real viewmodel as the game plays it
	double		obs_time, gun_time;

	vec3_t		gun_org, gun_ang, gun_fwd, gun_left, gun_up;
	float		gun_scale;

	vec3_t		zone[3];
	qboolean	zone_have[3];
	qboolean	zone_seen[3];	// the bone of this zone was really seen (the fallback place is only for a bone never seen)
	vec3_t		acc[3];
	int		acc_n[3];

	float		pouch_yaw;
	qboolean	pouch_init;

	float		ofs[RL_TUNE_SLOTS][RL_TUNE_VALS];
	int		tune_prev;
	int		prev_buttons;
	int		left_mode;	// what the left hand draw asked for last: 0 universal, 1 weapon with magazine, 2 weapon arm only
	double		dbg_next;
	qboolean	active;

	const rl_sounds_t	*sounds;
	int		rack_serial;
	double		game_grace;	// the game's reload animation is waited for until then
	vec3_t		lhand, pouch_pos;
	qboolean	pouch_valid;

	// the rounds of the magazine that was taken out of the gun: they come back when that magazine is put back in
	int		own_clip;
	qboolean	own_valid, holding_own;
	double		own_grab_until;
	qboolean	bolt_fwd_sounded;
	qboolean	rack_done;	// the slide / bolt was pulled all the way back during this grab

	// the left hand model as it is drawn (for the arm cut), and a magazine that was let go of
	vec3_t		left_org, left_ang;
	vec3_t		lprev, lvel;
	double		lprev_time;
	qboolean	drop_pass;
	qboolean	drop_active, drop_hit;
	vec3_t		drop_pos, drop_vel, drop_ang, drop_spin;
	double		drop_last, drop_end;

	// the shotgun: the pump you work with the left hand, and the shells you put in
	qboolean	sg_init;
	qboolean	sg_unpumped;	// a shot was fired: the pump has to be worked before the next one
	qboolean	sg_unchambered;	// the gun was empty when the pump was worked: it needs another pump once shells are in
	qboolean	sg_pumping;	// the left trigger is held on the gripped gun: the hand works the pump
	int		sg_phase;	// 0 = not back yet, 1 = back (waiting for the pump to come forward)
	float		sg_p0;		// where along the gun the hand was when the trigger went down
	float		sg_pump_off;	// how far back the pump is shown, model units
	int		sg_shot_seen;
	qboolean	sg_holding;	// a shell is in the left hand
	double		sg_last_time;
	vec3_t		lb[3];		// the left controller's axes (the shell sits in them)

	// the revolver: the cylinder, and the rounds you put in
	qboolean	rv_open;	// the cylinder is out
	qboolean	rv_emptied;	// the rounds fell out (the gun was tilted)
	qboolean	rv_holding;	// a round is in the left hand
	float		cyl_off;	// how far the cylinder is shown swung out, model units
	int		hold_sent;

	// the bolt-action rifle
	qboolean	rf_init;
	qboolean	rf_open;	// the bolt is back and stays there
	qboolean	rf_grab;	// the left hand holds the bolt
	qboolean	rf_open_at_grab;
	qboolean	rf_back_done;	// the bolt was pulled all the way back during this grab
	qboolean	rf_unbolted;	// a shot was fired: the bolt has to be worked before the next one
	qboolean	rf_reloading;	// a round was put in while the bolt was back
	qboolean	rf_holding;	// a round is in the left hand
	float		rf_p0, rf_u0, rf_f0, rf_l0;
	float		rf_f, rf_lift;	// the bolt: how far back (0..1), how far the handle is lifted (0..1)
	qboolean	rf_unlocked;	// during this grab the handle was lifted: the bolt may move
	int		rf_shot_seen;
	float		bolt_lift;	// the handle, shown lifted (model units)
	float		bolt_rot;	// and turned up (degrees)
	vec3_t		rv_rel;		// the gun relative to the head, to tell a swing from walking
	qboolean	rv_rel_valid;
	float		rv_swing;	// how fast the gun is swung to the right
	double		rv_swing_ok;
	double		noammo_next, noclick_next, eject_next;

	// the rounds that were thrown out of the gun by the bolt, the pump or the slide
	struct
	{
		qboolean	live;
		qboolean	rest;
		vec3_t		org, vel, ang, spin;
		double		end, last;
		char		model[48];
		float		scale;
		float		length;	// how long the real thing is, in units (inches): the renderer sizes the model to it
	} cas[6];
	vec3_t		gvel;		// how fast the gun moves
	vec3_t		prev_g, prev_f;
	float		gun_spin;	// how fast the gun is turned (radians a second)
	float		mag_depth, acc_lo, acc_hi;	// how deep the magazine sits in its well (measured from the model)
	float		pull_t0, pull_s, grab_local[2], bolt_grab_off;
	qboolean	bolt_was_locked;
	qboolean	rv_hand_busy;	// revolver: the left hand is (still) at the cylinder with a round
	double		rv_busy_until;
	vec3_t		mag_local;	// where the magazine you hold is drawn, seen from the hand
	qboolean	mag_local_ok;
	double		insert_after;	// no magazine goes in before this time
	qboolean	seat_on;	// the hand of this eye sits on a rail
	vec3_t		seat_pos;
	float		rv_ang, rv_vel;		// revolver: how far the cylinder is swung out (degrees), and how fast it moves
	float		rv_spin, rv_spin_vel;	// and turned on its own axle
	double		kick_time;	// shotgun / rifle: when the last shot was fired (the replacement recoil)
	vec3_t		bore;		// where the barrel points, as you aim it
	float		ins[3];		// pitch, yaw, roll of a round on its way into this gun
	float		hrot[3];	// and of the hand around that round
	vec3_t		anchor_pt;	// where the left hand sits on a bolt (also the cut of the arm)
	qboolean	dumped;		// the bones and animations of the model were printed
} rl;

// what the left hand holds (vr_item_t: a magazine or a round). it stays in the hand when you change weapons
static struct
{
	qboolean	valid;
	vr_item_t	it;
	qboolean	railed, must_leave;
	qboolean	preview;	// not a real round: the one shown for "vr_rl_adjust hand"
	float		s;
	int		step;
	double		since;	// when the rail took it
	vec3_t		rail_pos, rail_axes[3], delta;
} rl_held;

static void RL_GripPoint( vec3_t out );
static qboolean RL_IsMP5( void );
static void RL_SeatPreview( vec3_t at );
static void RL_InsertAxes( const vec3_t gun[3], vec3_t out[3] );
static void RL_TurnAxes( const float *ang, const vec3_t gun[3], vec3_t out[3] );
static void RL_SetHold( qboolean on );
static void RL_SetNoGame( qboolean on );
static int RL_Reserve( void );
static void RL_RifleBoltPlace( vec3_t out );
static float RL_RoundLength( void );
static const char *RL_RoundModel( void );
static void RL_ShellGate( const vec3_t grip_pt, vec3_t out );
static qboolean RL_RoundTurn( float rot[3][3], vec3_t pivot, vec3_t to, vec3_t axes[3] );
static void RL_Sound( int ev );
static void RL_Haptic( int hands, float strength );
static void RL_EjectRound( void );
static void RL_NoAmmoFeedback( void );
static void RL_PlayFile( const char *path );
static qboolean RL_HandLoaded( void );
static float RL_Travel( void );
static qboolean RL_HeldIs( int type );
static void RL_HeldToPouch( void );
static void RL_HeldDrop( void );
static void RL_HeldMagPos( const vec3_t lpos, vec3_t out );
static qboolean RL_HeldIsFull( void );
static int RL_CapOf( const char *model );
static void RL_HeldPos( vec3_t org, vec3_t axes[3] );
static void RL_GunAxes( vec3_t axes[3] );
static void RL_MakeMag( vr_item_t *it, int rounds );
static void RL_MakeRound( vr_item_t *it );
static void RL_PortPos( vec3_t out, vec3_t vel );
static void RL_Well( vec3_t well, vec3_t axis, float *depth );

static const float rl_zero[6];

// ---------------------------------------------------------------------------------------------
// where the zones of a gun are: moved from where they were worked out, per weapon
// ---------------------------------------------------------------------------------------------
enum { RLP_MAG = 0, RLP_BOLT, RLP_GATE, RLP_PORT, RLP_CHAMBER, RLP_COUNT };

#define RL_PLACE_CVARS( z, what ) \
	static CVAR_DEFINE_AUTO( vr_rl_pos_##z##_x, "0", 0, what ": moved forward from where it was found (saved per weapon with vr_rl_save)" ); \
	static CVAR_DEFINE_AUTO( vr_rl_pos_##z##_y, "0", 0, what ": moved left (negative = right)" ); \
	static CVAR_DEFINE_AUTO( vr_rl_pos_##z##_z, "0", 0, what ": moved up" ); \
	static CVAR_DEFINE_AUTO( vr_rl_pos_##z##_r, "0", 0, what ": size of the zone (0 = the usual radius, above 0 = this size, below 0 = that much smaller than usual)" )

RL_PLACE_CVARS( mag, "magazine well" );
RL_PLACE_CVARS( bolt, "slide / bolt / charging handle" );
RL_PLACE_CVARS( gate, "where a shell or round goes in (shotgun, rifle, revolver)" );
RL_PLACE_CVARS( port, "where cases and rounds are thrown out" );
RL_PLACE_CVARS( chamber, "the round seen in a press check" );

#define RL_PLACE_ROW( z )	{ &vr_rl_pos_##z##_x, &vr_rl_pos_##z##_y, &vr_rl_pos_##z##_z, &vr_rl_pos_##z##_r }

static convar_t *const rl_place_vars[RLP_COUNT][4] =
{
	RL_PLACE_ROW( mag ), RL_PLACE_ROW( bolt ), RL_PLACE_ROW( gate ), RL_PLACE_ROW( port ), RL_PLACE_ROW( chamber ),
};

static void RL_PlaceRegister( void )
{
	for( int z = 0; z < RLP_COUNT; z++ )
		for( int k = 0; k < 4; k++ )
			gEngfuncs.Cvar_RegisterVariable( rl_place_vars[z][k] );
}

// ---------------------------------------------------------------------------------------------
// how the left hand on the weapon model looks, per weapon: which frame holds the magazine, where the magazine is in it, and where
// that arm is cut off
// ---------------------------------------------------------------------------------------------
static CVAR_DEFINE_AUTO( vr_rl_mag_seq, "-1", 0, "the hand holding a magazine: animation of the weapon model (-1 = the built-in one). Saved per weapon with vr_rl_save" );
static CVAR_DEFINE_AUTO( vr_rl_mag_frame, "-1", 0, "the hand holding a magazine: frame of that animation (-1 = the built-in one)" );
static CVAR_DEFINE_AUTO( vr_rl_mag_move_x, "0", 0, "the magazine in your hand, moved against the hand: forward" );
static CVAR_DEFINE_AUTO( vr_rl_mag_move_y, "0", 0, "the magazine in your hand: left (negative = right)" );
static CVAR_DEFINE_AUTO( vr_rl_mag_move_z, "0", 0, "the magazine in your hand: up" );
static CVAR_DEFINE_AUTO( vr_rl_hand_cut, "1", 0, "the arm of the hand holding a magazine or the slide: units behind its wrist where it is cut off (bigger = more arm)" );
static CVAR_DEFINE_AUTO( vr_rl_hand_cut_pitch, "0", 0, "tilt of that cut, up/down (degrees)" );
static CVAR_DEFINE_AUTO( vr_rl_hand_cut_yaw, "0", 0, "tilt of that cut, left/right (degrees)" );

static convar_t *const rl_look_vars[] =
{
	&vr_rl_mag_seq, &vr_rl_mag_frame, &vr_rl_mag_move_x, &vr_rl_mag_move_y, &vr_rl_mag_move_z,
	&vr_rl_hand_cut, &vr_rl_hand_cut_pitch, &vr_rl_hand_cut_yaw,
};

static void RL_HandLookRegister( void )
{
	for( int i = 0; i < 8; i++ )
		gEngfuncs.Cvar_RegisterVariable( rl_look_vars[i] );
}

static void RL_HandLookDefaults( const char *model )
{
	static const float usual[8] = { -1, -1, 0, 0, 0, 1, 0, 0 };

	for( int i = 0; i < 8; i++ )
		gEngfuncs.Cvar_SetValue( rl_look_vars[i]->name, usual[i] );

	// the Famas: its magazine sits inside the palm in that frame, and its cases leave at the back (bullpup)
	if( !Q_stricmp( model, "v_famas" ))
	{
		gEngfuncs.Cvar_SetValue( "vr_rl_mag_move_y", -1.5f );
		gEngfuncs.Cvar_SetValue( "vr_rl_pos_port_x", -7.0f );
		gEngfuncs.Cvar_SetValue( "vr_rl_pos_port_z", -0.5f );
	}
}


// zone offsets and held-round poses that come with the game
static const struct
{
	const char	*model, *cvar;
	float		value;
} rl_default_cvars[] =
{
	{ "v_rifle", "vr_rl_pos_gate_x", 2.5f },
	{ "v_revolver", "vr_rl_shell_x", 0.5f },
	{ "v_revolver", "vr_rl_shell_y", -2.0f },
	{ "v_revolver", "vr_rl_shell_z", -2.0f },
	{ "v_revolver", "vr_rl_shell_pitch", 40.0f },
	{ "v_revolver", "vr_rl_shell_yaw", 0.0f },
	{ "v_revolver", "vr_rl_shell_roll", 0.0f },
	{ "v_rifle", "vr_rl_shell_x", 3.0f },
	{ "v_rifle", "vr_rl_shell_y", 0.0f },
	{ "v_rifle", "vr_rl_shell_z", 0.0f },
	{ "v_rifle", "vr_rl_shell_pitch", 0.0f },
	{ "v_rifle", "vr_rl_shell_yaw", 0.0f },
	{ "v_rifle", "vr_rl_shell_roll", 0.0f },
	{ "v_shotgun", "vr_rl_shell_x", 0.5f },
	{ "v_shotgun", "vr_rl_shell_y", -2.0f },
	{ "v_shotgun", "vr_rl_shell_z", -2.0f },
	{ "v_shotgun", "vr_rl_shell_pitch", 40.0f },
	{ "v_shotgun", "vr_rl_shell_yaw", 0.0f },
	{ "v_shotgun", "vr_rl_shell_roll", 0.0f },
};

// another weapon: its own places (the game's to start with, then its vr_reload_<weapon>.cfg)
static void RL_PlaceDefaults( const char *model )
{
	static const char *const shell[] = { "vr_rl_shell_x", "vr_rl_shell_y", "vr_rl_shell_z", "vr_rl_shell_pitch", "vr_rl_shell_yaw", "vr_rl_shell_roll" };

	for( int z = 0; z < RLP_COUNT; z++ )
		for( int k = 0; k < 4; k++ )
			gEngfuncs.Cvar_SetValue( rl_place_vars[z][k]->name, 0.0f );

	// how a round is held, and the magazine's look in the hand, are each weapon's own too
	for( int i = 0; i < 6; i++ )
		gEngfuncs.Cvar_SetValue( shell[i], 0.0f );

	RL_HandLookDefaults( model );

	// how far this gun's slide / bolt goes back. the MP5's handle needs a longer pull than its model shows
	gEngfuncs.Cvar_SetValue( "vr_rl_travel_scale", !Q_stricmp( model, "v_mp5" ) ? 1.35f : 1.0f );

	for( int i = 0; i < (int)( sizeof( rl_default_cvars ) / sizeof( rl_default_cvars[0] )); i++ )
	{
		if( !Q_stricmp( rl_default_cvars[i].model, model ))
			gEngfuncs.Cvar_SetValue( rl_default_cvars[i].cvar, rl_default_cvars[i].value );
	}
}

// a point of the gun, moved by the player's offset (gun's forward, left, up)
static void RL_Place( int zone, const vec3_t base, vec3_t out )
{
	vec3_t p;

	VectorMA( base, rl_place_vars[zone][0]->value, rl.gun_fwd, p );
	VectorMA( p, rl_place_vars[zone][1]->value, rl.gun_left, p );
	VectorMA( p, rl_place_vars[zone][2]->value, rl.gun_up, out );
}

static float RL_Radius( int zone, float usual )
{
	float r = rl_place_vars[zone][3]->value;

	// above 0: that size. below 0: that much smaller than usual
	if( r > 0.0f )
		return r;

	return r < 0.0f ? Q_max( 0.5f, usual + r ) : usual;
}

// ---------------------------------------------------------------------------------------------
// the pouch: all around your hips
// ---------------------------------------------------------------------------------------------
static qboolean RL_AtPouch( const vec3_t p )
{
	vec3_t head;
	float yaw, dx, dy, down;

	VR_GetHeadGame( head, &yaw );
	dx = p[0] - head[0];
	dy = p[1] - head[1];
	down = head[2] - p[2];

	return dx * dx + dy * dy < vr_rl_hip_radius.value * vr_rl_hip_radius.value
		&& fabs( down - vr_rl_pouch_down.value ) < vr_rl_hip_height.value;
}


// ---------------------------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------------------------

// does the name match one entry of a '+' list? a leading ^ means "starts with", otherwise the whole name has to match
static qboolean RL_InList( const char *list, const char *name )
{
	const char *p = list;

	while( p && *p )
	{
		char tok[48];
		int n = 0;

		while( *p == '+' ) p++;
		while( *p && *p != '+' && n < 47 ) tok[n++] = *p++;
		tok[n] = 0;

		if( !n )
			continue;

		if( tok[0] == '^' )
		{
			if( n > 1 && !Q_strnicmp( name, tok + 1, n - 1 ))
				return true;
		}
		else if( !Q_stricmp( name, tok ))
		{
			return true;
		}
	}

	return false;
}

static qboolean RL_LabelHas( const char *label, const char *what )
{
	size_t n = Q_strlen( what ), i;

	for( ; *label; label++ )
	{
		for( i = 0; i < n && label[i]; i++ )
		{
			if( tolower( (unsigned char)label[i] ) != tolower( (unsigned char)what[i] ))
				break;
		}

		if( i == n )
			return true;
	}

	return false;
}

static void RL_BaseName( const char *modelname, char *out, size_t size )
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

static const char *RL_File( char *out, size_t size )
{
	Q_snprintf( out, size, "vr_reload_%s.cfg", rl.base );
	return out;
}

// shotgun, revolver, rifle: rounds are put in one by one
static qboolean RL_HandLoaded( void )
{
	return rl.def && ( rl.def->shells || rl.def->cyl || rl.def->rifle );
}

static float RL_Travel( void )
{
	// the bolts and pumps of long guns (no slide animation to follow) were too short: they move vr_rl_long_travel times as far
	float k = ( rl.def && rl.def->bolt_seq < 0 ) ? bound( 0.5f, vr_rl_long_travel.value, 5.0f ) : 1.0f;

	return rl.def ? rl.def->travel * k * bound( 0.1f, vr_rl_travel_scale.value, 5.0f ) : 0.0f;
}


static void RL_SetState( rl_state_t s )
{
	if( vr_rl_debug.value && s != rl.state )
		gEngfuncs.Con_Printf( "VR reload: %s -> %s\n", rl_state_names[rl.state], rl_state_names[s] );

	rl.state = s;
}

// ---------------------------------------------------------------------------------------------
// what is physically in each gun. kept when you switch away from it
// ---------------------------------------------------------------------------------------------
typedef struct
{
	char		name[32];
	qboolean	seen;
	qboolean	mag_out;		// no magazine in it
	qboolean	empty_chamber;	// nothing in the chamber: the slide / bolt / charging handle has to be worked
	qboolean	slide_back;		// held back: locked on an empty magazine, or the MP5's handle up in its notch
	int		rv_gone;		// revolver: chambers with no cartridge in them, live or spent
	qboolean	sg_unpumped, sg_unchambered, sg_open;
	qboolean	rf_open, rf_unbolted;
	qboolean	stale;			// chambered from empty: the game's own idle may still show the slide open
	int		stale_shot;
} rl_gun_t;

static rl_gun_t rl_guns[48], *ws = &rl_guns[0];

static void RL_SelectGun( const char *name )
{
	int i;

	for( i = 1; i < 48; i++ )
	{
		if( !rl_guns[i].name[0] )
			Q_strncpy( rl_guns[i].name, name, sizeof( rl_guns[i].name ));

		if( !Q_stricmp( rl_guns[i].name, name ))
		{
			ws = &rl_guns[i];
			return;
		}
	}

	ws = &rl_guns[0];
}

// ---------------------------------------------------------------------------------------------
// rounds: in the gun (the game's clip) and carried (the game's supply). the engine moves them (vr_clip, vr_give)
// ---------------------------------------------------------------------------------------------
static double rl_clip_until;
static int rl_clip_expect;

static int RL_TrueClip( void )
{
	static cvar_t *cv;
	int clip;

	if( !cv ) cv = gEngfuncs.pfnGetCvarPointer( "vr_in_clip" );

	clip = cv ? (int)cv->value : -1;

	// a change that was just asked for counts at once, the engine takes a frame to make it
	if( gp_cl->time < rl_clip_until && gp_cl->time > rl_clip_until - 0.5 )
	{
		if( clip != rl_clip_expect )
			return rl_clip_expect;

		rl_clip_until = 0.0;
	}

	return clip;
}

static void RL_ClipAdd( int n )
{
	int clip = RL_TrueClip();
	char cmd[32];

	if( !n || clip < 0 )
		return;

	Q_snprintf( cmd, sizeof( cmd ), "vr_clip %d\n", n );
	gEngfuncs.Cbuf_AddText( cmd );
	rl_clip_expect = Q_max( 0, clip + n );
	rl_clip_until = gp_cl->time + 0.3;
}

static void RL_ClipSet( int rounds )
{
	RL_ClipAdd( rounds - RL_TrueClip( ));
}

static void RL_Give( int kind, int n )
{
	char cmd[32];

	if( kind < 0 || !n )
		return;

	Q_snprintf( cmd, sizeof( cmd ), "vr_give %d %d\n", kind, n );
	gEngfuncs.Cbuf_AddText( cmd );
}

// the pump / bolt / magazine is done: the game must not make you wait for its own shot or reload animation
static void RL_Ready( void )
{
	gEngfuncs.Cbuf_AddText( "vr_weapon_ready\n" );
}

static int RL_Kind( void )
{
	static cvar_t *cv;

	if( !cv ) cv = gEngfuncs.pfnGetCvarPointer( "vr_in_kind" );
	return cv ? (int)cv->value : -1;
}

// a vibration. hands: the left hand does the work, the right hand holds the gun and feels what moves on it
enum { RLH_LEFT = 0, RLH_RIGHT, RLH_BOTH };

static void RL_Haptic( int hands, float strength )
{
	gEngfuncs.Cvar_SetValue( "vr_in_haptic_len", strength );
	gEngfuncs.Cvar_SetValue( "vr_in_haptic", (float)( hands * 100 + 1 ));
}

// a sound for a phase of the reload: the weapon's own sound (see rl_sounds), or the one set with vr_rl_sound <event> <path under sound/>.
// With a position the sound comes from that place in the world (a magazine that hit the floor), otherwise from the hands
static int RL_TrueClip( void );
static int RL_Reserve( void );

// a place in the weapon's own axes: your hand's motion along the gun, whatever the gun does meanwhile
static float RL_AlongGun( const vec3_t p, const vec3_t axis )
{
	vec3_t d;

	VectorSubtract( p, rl.gun_org, d );
	return DotProduct( d, axis );
}

static void RL_PlayFile( const char *path )
{
	char cmd[220];

	Q_snprintf( cmd, sizeof( cmd ), "vr_playseg \"%s\" 0 0\n", path );
	gEngfuncs.Cbuf_AddText( cmd );
}

// there is nothing left to take from the pouch
static void RL_NoAmmoFeedback( void )
{
	if( gp_cl->time < rl.noammo_next || ( rl.def && rl.def->unlimited ))
		return;

	rl.noammo_next = gp_cl->time + 0.7;
	RL_PlayFile( "inventory/inventory_no.wav" );
	RL_Haptic( RLH_LEFT, 700.0f );

	if( vr_rl_debug.value )
		gEngfuncs.Con_Printf( "VR reload: no rounds left to take\n" );
}

static void RL_SoundAt( int ev, const float *pos )
{
	char cmd[260], where[80] = "";
	const rl_seg_t *seg = NULL;
	const char *path;
	int start = 0, end = 0;

	if( pos )
		Q_snprintf( where, sizeof( where ), " 1 %g %g %g", pos[0], pos[1], pos[2] );

	if( rl.snd[ev][0] )
	{
		if( !Q_stricmp( rl.snd[ev], "none" ))
			return;

		path = rl.snd[ev];
	}
	else
	{
		if( ev == RLE_MAGGRAB )
			seg = &rl_uni_maggrab;
		else if( ev == RLE_MAGDROP )
			seg = &rl_uni_magdrop;
		else if( rl.sounds && rl.sounds->ev[ev].path )
			seg = &rl.sounds->ev[ev];

		if( !seg )
			return;

		path = seg->path;
		start = seg->start;
		end = seg->end;
	}

	Q_snprintf( cmd, sizeof( cmd ), "vr_playseg \"%s\" %d %d%s\n", path, start, end, where );
	gEngfuncs.Cbuf_AddText( cmd );

	if( vr_rl_debug.value )
		gEngfuncs.Con_Printf( "VR reload: sound '%s' -> %s %d-%d%s\n", rl_event_names[ev], path, start, end, pos ? " (from the world)" : "" );
}

static void RL_EjectRound( void );

static void RL_Sound( int ev )
{
	RL_SoundAt( ev, NULL );
}

// scale 1 and the arm cut of the universal left hand until the weapon has its own
static void RL_DefaultOfs( void )
{
	static cvar_t *c_cut, *c_cp, *c_cy;
	int slot;

	if( !c_cut )
	{
		c_cut = gEngfuncs.pfnGetCvarPointer( "vr_lh_arm_cut" );
		c_cp = gEngfuncs.pfnGetCvarPointer( "vr_lh_cut_pitch" );
		c_cy = gEngfuncs.pfnGetCvarPointer( "vr_lh_cut_yaw" );
	}

	for( slot = 0; slot < RL_TUNE_SLOTS; slot++ )
	{
		rl.ofs[slot][6] = 1.0f;
		rl.ofs[slot][7] = c_cut ? c_cut->value : 0.0f;
		rl.ofs[slot][8] = c_cp ? c_cp->value : 0.0f;
		rl.ofs[slot][9] = c_cy ? c_cy->value : 0.0f;
	}
}

static void RL_ForgetWeapon( void )
{
	rl.def = NULL;
	rl.sounds = NULL;
	rl.pouch_valid = false;
	rl.state = RL_READY;
	rl.twohand = false;
	rl.fun_bolt = false;
	rl.bolt_off = 0.0f;
	rl.pulse_frames = 0;
	rl.mag_depth = 0.0f;
	rl.mag_local_ok = false;
	rl.rv_ang = rl.rv_vel = rl.rv_spin = rl.rv_spin_vel = 0.0f;
	rl_held.railed = false;
	memset( rl.snd, 0, sizeof( rl.snd ));
	memset( rl.zone_have, 0, sizeof( rl.zone_have ));
	memset( rl.zone_seen, 0, sizeof( rl.zone_seen ));
	memset( rl.acc_n, 0, sizeof( rl.acc_n ));
	memset( rl.ofs, 0, sizeof( rl.ofs ));
	memset( rl.ins, 0, sizeof( rl.ins ));
	memset( rl.hrot, 0, sizeof( rl.hrot ));
	RL_DefaultOfs();
	rl.sg_init = false;
	rl.sg_pumping = false;
	rl.sg_holding = false;
	rl.sg_pump_off = 0.0f;
	rl.sg_phase = 0;
	rl.rv_open = rl.rv_emptied = rl.rv_holding = false;
	rl.cyl_off = 0.0f;
	rl.rf_init = rl.rf_open = rl.rf_grab = rl.rf_holding = false;
	rl.rf_f = rl.rf_lift = rl.bolt_lift = rl.bolt_rot = 0.0f;
	rl.rv_rel_valid = false;
	rl.dumped = false;
}

// ---------------------------------------------------------------------------------------------
// tuning of hand positions per phase, saved per weapon
// ---------------------------------------------------------------------------------------------
static void RL_Set_f( void )
{
	int slot, i;

	if( gEngfuncs.Cmd_Argc() < 8 )
	{
		gEngfuncs.Con_Printf( "usage: vr_rl_set <0-2> <x> <y> <z> <pitch> <yaw> <roll> [scale cut cutpitch cutyaw]\n" );
		return;
	}

	slot = Q_atoi( gEngfuncs.Cmd_Argv( 1 ));

	if( slot == 4 )	// the turn of the hand around it
	{
		for( i = 0; i < 3; i++ )
			rl.hrot[i] = Q_atof( gEngfuncs.Cmd_Argv( 5 + i ));

		rl.tune_prev = -2;
		return;
	}

	if( slot == 3 )	// the turn of a round going in
	{
		for( i = 0; i < 3; i++ )
			rl.ins[i] = Q_atof( gEngfuncs.Cmd_Argv( 5 + i ));

		rl.tune_prev = -2;
		return;
	}

	if( slot < 0 || slot >= RL_TUNE_SLOTS )
		return;

	for( i = 0; i < 6; i++ )
		rl.ofs[slot][i] = Q_atof( gEngfuncs.Cmd_Argv( 2 + i ));

	// (older files do not have these four: the defaults stay)
	if( gEngfuncs.Cmd_Argc() >= 12 )
	{
		for( i = 6; i < RL_TUNE_VALS; i++ )
			rl.ofs[slot][i] = Q_atof( gEngfuncs.Cmd_Argv( 2 + i ));
	}

	rl.tune_prev = -2;	// reload the tuning cvars from the table
}

static void RL_Sound_f( void )
{
	int i;

	if( gEngfuncs.Cmd_Argc() < 2 )
	{
		gEngfuncs.Con_Printf( "usage: vr_rl_sound <eject|maggrab|magin|boltback|boltfwd|magdrop> <sound path under sound/ | none>. (The weapons have their own sounds built in, this only replaces one.)\n" );
		return;
	}

	for( i = 0; i < RLE_COUNT; i++ )
	{
		if( !Q_stricmp( rl_event_names[i], gEngfuncs.Cmd_Argv( 1 )))
		{
			Q_strncpy( rl.snd[i], gEngfuncs.Cmd_Argc() > 2 ? gEngfuncs.Cmd_Argv( 2 ) : "", sizeof( rl.snd[i] ));
			return;
		}
	}

	gEngfuncs.Con_Printf( "unknown reload event '%s'\n", gEngfuncs.Cmd_Argv( 1 ));
}

// vr_rl_adjust: the three poses that can be positioned, with what to do next
static void RL_Adjust_f( void )
{
	const char *what = gEngfuncs.Cmd_Argc() > 1 ? gEngfuncs.Cmd_Argv( 1 ) : "";

	if( !rl.def || !( rl.def->reload || RL_HandLoaded()))
	{
		gEngfuncs.Con_Printf( "Hold a weapon that has manual reloading (and vr_rl_manual 1) first.\n" );
		return;
	}

	if( !Q_stricmp( what, "slide" ) && ( rl.def->shells || rl.def->cyl ))
	{
		gEngfuncs.Con_Printf( "This gun has no hand on a slide or bolt to place. The hand on the shotgun's pump is the gun's own: vr_rl_grip_x/y/z and vr_grip_cut.\n" );
		return;
	}

	if( !Q_stricmp( what, "mag" ) && RL_HandLoaded())
	{
		gEngfuncs.Cvar_SetValue( "vr_rl_tune", 0.0f );
		gEngfuncs.Con_Printf( "Adjusting: the LEFT hand holding a SHELL / ROUND, shown all the time now. The round in it: vr_rl_shell_x/y/z/pitch/yaw/roll\n" );
	}
	else if( !Q_stricmp( what, "mag" ))
	{
		gEngfuncs.Cvar_SetValue( "vr_rl_tune", 0.0f );
		gEngfuncs.Con_Printf( "Adjusting: the LEFT hand holding the MAGAZINE. It is shown at your left controller all the time now.\n" );
	}
	else if( !Q_stricmp( what, "slide" ))
	{
		gEngfuncs.Cvar_SetValue( "vr_rl_tune", 1.0f );
		gEngfuncs.Con_Printf( "Adjusting: the LEFT hand on the SLIDE / bolt. It is shown on the weapon, at the slide, all the time now.\n" );
	}
	else if( !Q_stricmp( what, "gun" ))
	{
		gEngfuncs.Cvar_SetValue( "vr_rl_tune", 2.0f );
		gEngfuncs.Con_Printf( "Adjusting: the weapon in the RIGHT hand while you reload.\n" );
	}
	else if( !Q_stricmp( what, "insert" ) && RL_HandLoaded( ))
	{
		gEngfuncs.Cvar_SetValue( "vr_rl_tune", 3.0f );
		gEngfuncs.Con_Printf( "Adjusting: a round is shown where it ends up when it is in. Move it with vr_rl_pos_gate_x / y / z, turn it with vr_rl_pitch / yaw / roll, then vr_rl_save.\n" );
		return;
	}
	else if( !Q_stricmp( what, "hand" ) && RL_HandLoaded( ))
	{
		gEngfuncs.Cvar_SetValue( "vr_rl_tune", 4.0f );
		gEngfuncs.Con_Printf( "Adjusting: the hand around the round going in. vr_rl_pitch / yaw / roll turn the hand, the round stays. Then vr_rl_save.\n" );
		return;
	}
	else if( !Q_stricmp( what, "off" ))
	{
		gEngfuncs.Cvar_SetValue( "vr_rl_tune", -1.0f );
		gEngfuncs.Con_Printf( "Adjusting is off.\n" );
		return;
	}
	else
	{
		gEngfuncs.Con_Printf( "usage: vr_rl_adjust <mag|slide|gun|insert|hand|off>\n" );
		return;
	}

	gEngfuncs.Con_Printf( "Now change these until it looks right (model units, degrees for the angles), then save:\n"
		"  vr_rl_x      forward (+) / back (-)      vr_rl_pitch   pitch\n"
		"  vr_rl_y      left (+) / right (-)        vr_rl_yaw     yaw\n"
		"  vr_rl_z      up (+) / down (-)           vr_rl_roll    roll\n"
		"  vr_rl_scale  size of the hand (1 = like the weapon in your right hand)\n"
		"  vr_rl_cut, vr_rl_cut_pitch, vr_rl_cut_yaw   where the arm is cut off behind the wrist\n"
		"  vr_rl_save   (saves for %s, with the other two poses)\n"
		"  vr_rl_adjust off   when you are done\n", rl.base );
}

static void RL_Save_f( void )
{
	char text[3072], file[96];
	int slot, len = 0;

	if( !rl.def )
	{
		gEngfuncs.Con_Printf( "VR reload: hold a weapon that has manual reloading first\n" );
		return;
	}

	for( slot = 0; slot < RL_TUNE_SLOTS; slot++ )
	{
		const float *o = rl.ofs[slot];

		len += Q_snprintf( text + len, sizeof( text ) - len, "vr_rl_set %d %g %g %g %g %g %g %g %g %g %g\n", slot, o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7], o[8], o[9] );
	}

	{
		int e;

		for( e = 0; e < RLE_COUNT; e++ )
		{
			if( rl.snd[e][0] )
				len += Q_snprintf( text + len, sizeof( text ) - len, "vr_rl_sound %s \"%s\"\n", rl_event_names[e], rl.snd[e] );
		}
	}

	// where you moved the zones of this gun to
	for( slot = 0; slot < RLP_COUNT; slot++ )
	{
		for( int k = 0; k < 4; k++ )
			len += Q_snprintf( text + len, sizeof( text ) - len, "%s %g\n", rl_place_vars[slot][k]->name, rl_place_vars[slot][k]->value );
	}

	len += Q_snprintf( text + len, sizeof( text ) - len, "vr_rl_travel_scale %g\n", vr_rl_travel_scale.value );

	if( RL_HandLoaded( ))
		len += Q_snprintf( text + len, sizeof( text ) - len, "vr_rl_set 3 0 0 0 %g %g %g\n", rl.ins[0], rl.ins[1], rl.ins[2] );

	if( RL_HandLoaded( ))
		len += Q_snprintf( text + len, sizeof( text ) - len, "vr_rl_set 4 0 0 0 %g %g %g\n", rl.hrot[0], rl.hrot[1], rl.hrot[2] );

	if( RL_HandLoaded( ))
	{
		convar_t *const shell[] = { &vr_rl_shell_x, &vr_rl_shell_y, &vr_rl_shell_z, &vr_rl_shell_pitch, &vr_rl_shell_yaw, &vr_rl_shell_roll };

		for( slot = 0; slot < 6; slot++ )
			len += Q_snprintf( text + len, sizeof( text ) - len, "%s %g\n", shell[slot]->name, shell[slot]->value );
	}

	if( rl.def->reload )
	{
		for( slot = 0; slot < 8; slot++ )
			len += Q_snprintf( text + len, sizeof( text ) - len, "%s %g\n", rl_look_vars[slot]->name, rl_look_vars[slot]->value );
	}

	RL_File( file, sizeof( file ));

	if( gEngfuncs.fsapi->WriteFile( file, text, len ))
		gEngfuncs.Con_Printf( "VR reload: saved hand positions for %s to %s\n", rl.base, file );
	else gEngfuncs.Con_Printf( S_ERROR "VR reload: can't write %s\n", file );
}

// The hand drawn from the weapon's model takes its cut from vr_rl_hand_cut*, so vr_rl_cut* did nothing for it while adjusting.
// Now both names work: whichever you change is copied to the other
static void RL_SyncHandCut( int slot, qboolean fresh )
{
	static convar_t *const tune[3] = { &vr_rl_cut, &vr_rl_cut_pitch, &vr_rl_cut_yaw };
	static convar_t *const hand[3] = { &vr_rl_hand_cut, &vr_rl_hand_cut_pitch, &vr_rl_hand_cut_yaw };
	static float last[3];

	if( !rl.def || !(( slot == 0 && rl.def->reload ) || ( slot == 1 && rl.def->bolt_seq >= 0 )))
		return;

	for( int i = 0; i < 3; i++ )
	{
		float v = hand[i]->value;

		if( !fresh && tune[i]->value != last[i] )
			v = tune[i]->value;

		if( v != hand[i]->value )
			gEngfuncs.Cvar_SetValue( hand[i]->name, v );

		if( v != tune[i]->value )
			gEngfuncs.Cvar_SetValue( tune[i]->name, v );

		last[i] = v;
	}
}

static void RL_UpdateTuning( void )
{
	int t = (int)vr_rl_tune.value;
	float *o;

	// "vr_rl_adjust insert": vr_rl_pitch / yaw / roll turn the round as it goes in
	// "vr_rl_adjust hand": the same three turn the hand around the round
	if( rl_held.preview && t != 4 )
		rl_held.valid = rl_held.preview = false;

	if( t == 4 )
	{
		if( !rl.active || !rl.def || !RL_HandLoaded( ))
			return;

		if( !rl_held.valid )
		{
			RL_MakeRound( &rl_held.it );
			rl_held.valid = rl_held.preview = true;
		}

		if( rl.tune_prev != 4 )
		{
			rl.tune_prev = 4;
			gEngfuncs.Cvar_SetValue( "vr_rl_pitch", rl.hrot[0] );
			gEngfuncs.Cvar_SetValue( "vr_rl_yaw", rl.hrot[1] );
			gEngfuncs.Cvar_SetValue( "vr_rl_roll", rl.hrot[2] );
		}
		else
		{
			rl.hrot[0] = vr_rl_pitch.value;
			rl.hrot[1] = vr_rl_yaw.value;
			rl.hrot[2] = vr_rl_roll.value;
		}

		return;
	}

	if( t == 3 )
	{
		if( rl.tune_prev != 3 )
		{
			rl.tune_prev = 3;
			gEngfuncs.Cvar_SetValue( "vr_rl_pitch", rl.ins[0] );
			gEngfuncs.Cvar_SetValue( "vr_rl_yaw", rl.ins[1] );
			gEngfuncs.Cvar_SetValue( "vr_rl_roll", rl.ins[2] );
		}
		else
		{
			rl.ins[0] = vr_rl_pitch.value;
			rl.ins[1] = vr_rl_yaw.value;
			rl.ins[2] = vr_rl_roll.value;
		}

		return;
	}

	if( t < 0 || t >= RL_TUNE_SLOTS )
	{
		rl.tune_prev = -1;
		return;
	}

	o = rl.ofs[t];

	if( t != rl.tune_prev )
	{
		// a new slot was picked: show its saved values
		rl.tune_prev = t;
		gEngfuncs.Cvar_SetValue( "vr_rl_x", o[0] );
		gEngfuncs.Cvar_SetValue( "vr_rl_y", o[1] );
		gEngfuncs.Cvar_SetValue( "vr_rl_z", o[2] );
		gEngfuncs.Cvar_SetValue( "vr_rl_pitch", o[3] );
		gEngfuncs.Cvar_SetValue( "vr_rl_yaw", o[4] );
		gEngfuncs.Cvar_SetValue( "vr_rl_roll", o[5] );
		gEngfuncs.Cvar_SetValue( "vr_rl_scale", o[6] );
		gEngfuncs.Cvar_SetValue( "vr_rl_cut", o[7] );
		gEngfuncs.Cvar_SetValue( "vr_rl_cut_pitch", o[8] );
		gEngfuncs.Cvar_SetValue( "vr_rl_cut_yaw", o[9] );
		RL_SyncHandCut( t, true );
		return;
	}

	o[0] = vr_rl_x.value; o[1] = vr_rl_y.value; o[2] = vr_rl_z.value;
	o[3] = vr_rl_pitch.value; o[4] = vr_rl_yaw.value; o[5] = vr_rl_roll.value;
	o[6] = bound( 0.1f, vr_rl_scale.value, 5.0f );

	// (where vr_rl_cut stands for vr_rl_hand_cut, the slot's own cut is left alone)
	if( rl.def && (( t == 0 && rl.def->reload ) || ( t == 1 && rl.def->bolt_seq >= 0 )))
		RL_SyncHandCut( t, false );
	else
	{
		o[7] = vr_rl_cut.value; o[8] = vr_rl_cut_pitch.value; o[9] = vr_rl_cut_yaw.value;
	}
}

// the settings each weapon starts with (a vr_reload_<weapon>.cfg of your own, from vr_rl_save, replaces them)
static const struct { const char *model, *text; } rl_builtin_cfg[] =
{
	{ "v_famas",
		"vr_rl_set 0 -8 -6 -1 0 -10 70 1 7 60 0\n"
		"vr_rl_set 1 1 -1 -2 0 0 60 1 6 0 -20\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r 0\n"
		"vr_rl_pos_gate_x 0\n"
		"vr_rl_pos_gate_y 0\n"
		"vr_rl_pos_gate_z 0\n"
		"vr_rl_pos_gate_r 0\n"
		"vr_rl_pos_port_x -7\n"
		"vr_rl_pos_port_y 0\n"
		"vr_rl_pos_port_z -0.5\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 1.95\n"
		"vr_rl_mag_seq -1\n"
		"vr_rl_mag_frame -1\n"
		"vr_rl_mag_move_x 0\n"
		"vr_rl_mag_move_y -1\n"
		"vr_rl_mag_move_z 0\n"
		"vr_rl_hand_cut 2\n"
		"vr_rl_hand_cut_pitch 0\n"
		"vr_rl_hand_cut_yaw 0\n"
	},
	{ "v_g43",
		"vr_rl_set 0 -5 3 -1 20 -60 0 1 5.4 0 0\n"
		"vr_rl_set 1 -2 2.5 0 0 0 0 1 6.5 30 -20\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r 0\n"
		"vr_rl_pos_gate_x 0\n"
		"vr_rl_pos_gate_y 0\n"
		"vr_rl_pos_gate_z 0\n"
		"vr_rl_pos_gate_r 0\n"
		"vr_rl_pos_port_x 0\n"
		"vr_rl_pos_port_y 0\n"
		"vr_rl_pos_port_z 0\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 4\n"
		"vr_rl_mag_seq -1\n"
		"vr_rl_mag_frame -1\n"
		"vr_rl_mag_move_x 0\n"
		"vr_rl_mag_move_y 0\n"
		"vr_rl_mag_move_z 0\n"
		"vr_rl_hand_cut 1\n"
		"vr_rl_hand_cut_pitch 0\n"
		"vr_rl_hand_cut_yaw 0\n"
	},
	{ "v_glock",
		"vr_rl_set 0 0 -12 -1 -80 40 150 1 4.45 40 0\n"
		"vr_rl_set 1 1.5 2 -2 0 0 70 1 7.5 0 -30\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r -2\n"
		"vr_rl_pos_gate_x 0\n"
		"vr_rl_pos_gate_y 0\n"
		"vr_rl_pos_gate_z 0\n"
		"vr_rl_pos_gate_r 0\n"
		"vr_rl_pos_port_x 0\n"
		"vr_rl_pos_port_y 0\n"
		"vr_rl_pos_port_z 0\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 1.2\n"
		"vr_rl_mag_seq -1\n"
		"vr_rl_mag_frame -1\n"
		"vr_rl_mag_move_x 0\n"
		"vr_rl_mag_move_y 0\n"
		"vr_rl_mag_move_z 0\n"
		"vr_rl_hand_cut 1\n"
		"vr_rl_hand_cut_pitch 0\n"
		"vr_rl_hand_cut_yaw 0\n"
	},
	{ "v_m16",
		"vr_rl_set 0 0 0 4 0 0 90 1 5 0 40\n"
		"vr_rl_set 1 1 -1 -2.7 0 0 90 1 4 30 0\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r 0\n"
		"vr_rl_pos_gate_x 0\n"
		"vr_rl_pos_gate_y 0\n"
		"vr_rl_pos_gate_z 0\n"
		"vr_rl_pos_gate_r 0\n"
		"vr_rl_pos_port_x 7\n"
		"vr_rl_pos_port_y 0\n"
		"vr_rl_pos_port_z -2\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 1.5\n"
		"vr_rl_mag_seq -1\n"
		"vr_rl_mag_frame -1\n"
		"vr_rl_mag_move_x 0\n"
		"vr_rl_mag_move_y 0\n"
		"vr_rl_mag_move_z 0\n"
		"vr_rl_hand_cut 1\n"
		"vr_rl_hand_cut_pitch 0\n"
		"vr_rl_hand_cut_yaw 0\n"
	},
	{ "v_mp5",
		"vr_rl_set 0 4 -3 6 45 0 70 1 6 0 0\n"
		"vr_rl_set 1 -1 0 -2 0 0 70 1 6 30 0\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r -5\n"
		"vr_rl_pos_gate_x 0\n"
		"vr_rl_pos_gate_y 0\n"
		"vr_rl_pos_gate_z 0\n"
		"vr_rl_pos_gate_r 0\n"
		"vr_rl_pos_port_x 0\n"
		"vr_rl_pos_port_y 0\n"
		"vr_rl_pos_port_z 0\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 2.2\n"
		"vr_rl_mag_seq -1\n"
		"vr_rl_mag_frame -1\n"
		"vr_rl_mag_move_x 0\n"
		"vr_rl_mag_move_y 0\n"
		"vr_rl_mag_move_z 0\n"
		"vr_rl_hand_cut 1\n"
		"vr_rl_hand_cut_pitch 0\n"
		"vr_rl_hand_cut_yaw 0\n"
	},
	{ "v_p345",
		"vr_rl_set 0 -2 -10 3 -20 0 140 1 3.45 -20 -40\n"
		"vr_rl_set 1 2 -2 -0.5 0 40 70 1 8 0 20\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r 0\n"
		"vr_rl_pos_gate_x 0\n"
		"vr_rl_pos_gate_y 0\n"
		"vr_rl_pos_gate_z 0\n"
		"vr_rl_pos_gate_r 0\n"
		"vr_rl_pos_port_x 0\n"
		"vr_rl_pos_port_y 0\n"
		"vr_rl_pos_port_z 0\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 0.7\n"
		"vr_rl_mag_seq -1\n"
		"vr_rl_mag_frame -1\n"
		"vr_rl_mag_move_x 0\n"
		"vr_rl_mag_move_y 0\n"
		"vr_rl_mag_move_z 0\n"
		"vr_rl_hand_cut 1\n"
		"vr_rl_hand_cut_pitch 0\n"
		"vr_rl_hand_cut_yaw 0\n"
	},
	{ "v_revolver",
		"vr_rl_set 0 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_set 1 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r 0\n"
		"vr_rl_pos_gate_x -1.5\n"
		"vr_rl_pos_gate_y 0\n"
		"vr_rl_pos_gate_z 0\n"
		"vr_rl_pos_gate_r 0\n"
		"vr_rl_pos_port_x 0\n"
		"vr_rl_pos_port_y 0\n"
		"vr_rl_pos_port_z 0\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 1\n"
		"vr_rl_set 3 0 0 0 0 120 0\n"
		"vr_rl_set 4 0 0 0 0 0 180\n"
		"vr_rl_shell_x 0.6\n"
		"vr_rl_shell_y -2.1\n"
		"vr_rl_shell_z -1.8\n"
		"vr_rl_shell_pitch -120\n"
		"vr_rl_shell_yaw 40\n"
		"vr_rl_shell_roll 0\n"
	},
	{ "v_rifle",
		"vr_rl_set 0 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_set 1 1 -1 -2 0 0 120 1 6 0 -10\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r 0\n"
		"vr_rl_pos_gate_x 6\n"
		"vr_rl_pos_gate_y 0.3\n"
		"vr_rl_pos_gate_z -3\n"
		"vr_rl_pos_gate_r -2\n"
		"vr_rl_pos_port_x 6\n"
		"vr_rl_pos_port_y 0\n"
		"vr_rl_pos_port_z 0\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 1.35\n"
		"vr_rl_set 3 0 0 0 105 0 0\n"
		"vr_rl_set 4 0 0 0 0 0 50\n"
		"vr_rl_shell_x 0.9\n"
		"vr_rl_shell_y -1.6\n"
		"vr_rl_shell_z -2\n"
		"vr_rl_shell_pitch 110\n"
		"vr_rl_shell_yaw -10\n"
		"vr_rl_shell_roll 0\n"
	},
	{ "v_shotgun",
		"vr_rl_set 0 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_set 1 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r 0\n"
		"vr_rl_pos_gate_x -3\n"
		"vr_rl_pos_gate_y 0.65\n"
		"vr_rl_pos_gate_z -1.5\n"
		"vr_rl_pos_gate_r -2\n"
		"vr_rl_pos_port_x -4\n"
		"vr_rl_pos_port_y 1\n"
		"vr_rl_pos_port_z -4.5\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 1\n"
		"vr_rl_set 3 0 0 0 70 0 0\n"
		"vr_rl_set 4 0 0 0 0 0 -50\n"
		"vr_rl_shell_x 0.5\n"
		"vr_rl_shell_y -2\n"
		"vr_rl_shell_z -2\n"
		"vr_rl_shell_pitch 40\n"
		"vr_rl_shell_yaw 0\n"
		"vr_rl_shell_roll 0\n"
	},
	{ "v_vp70",
		"vr_rl_set 0 0 -6 5 0 0 120 1 5.5 -30 0\n"
		"vr_rl_set 1 2 3 -1.8 0 0 70 1 9 0 0\n"
		"vr_rl_set 2 0 0 0 0 0 0 1 6 30 0\n"
		"vr_rl_pos_mag_x 0\n"
		"vr_rl_pos_mag_y 0\n"
		"vr_rl_pos_mag_z 0\n"
		"vr_rl_pos_mag_r 0\n"
		"vr_rl_pos_bolt_x 0\n"
		"vr_rl_pos_bolt_y 0\n"
		"vr_rl_pos_bolt_z 0\n"
		"vr_rl_pos_bolt_r -3\n"
		"vr_rl_pos_gate_x 0\n"
		"vr_rl_pos_gate_y 0\n"
		"vr_rl_pos_gate_z 0\n"
		"vr_rl_pos_gate_r 0\n"
		"vr_rl_pos_port_x 0\n"
		"vr_rl_pos_port_y 0\n"
		"vr_rl_pos_port_z 0\n"
		"vr_rl_pos_port_r 0\n"
		"vr_rl_pos_chamber_x 0\n"
		"vr_rl_pos_chamber_y 0\n"
		"vr_rl_pos_chamber_z 0\n"
		"vr_rl_pos_chamber_r 0\n"
		"vr_rl_travel_scale 1.3\n"
		"vr_rl_mag_seq -1\n"
		"vr_rl_mag_frame -1\n"
		"vr_rl_mag_move_x 0\n"
		"vr_rl_mag_move_y 0\n"
		"vr_rl_mag_move_z 0\n"
		"vr_rl_hand_cut 1\n"
		"vr_rl_hand_cut_pitch 0\n"
		"vr_rl_hand_cut_yaw 0\n"
	},
};

// ---------------------------------------------------------------------------------------------
// weapon changes
// ---------------------------------------------------------------------------------------------
static void RL_CheckWeapon( void )
{
	char base[48], file[96], cmd[128];
	int i;

	if( !tr.viewent || !tr.viewent->model )
	{
		if( rl.def || rl.base[0] )
		{
			RL_ForgetWeapon();
			rl.base[0] = 0;
		}

		return;
	}

	RL_BaseName( tr.viewent->model->name, base, sizeof( base ));

	if( !Q_stricmp( base, "v_rifle_scope" ))
		Q_strncpy( base, "v_rifle", sizeof( base ));

	if( !Q_strcmp( base, rl.base ))
		return;

	RL_ForgetWeapon();
	Q_strncpy( rl.base, base, sizeof( rl.base ));
	RL_SelectGun( base );

	for( i = 0; i < RL_DEF_COUNT; i++ )
	{
		if( !Q_stricmp( rl_defs[i].model, base ))
		{
			rl.def = &rl_defs[i];
			break;
		}
	}

	for( i = 0; i < RL_SOUNDS_COUNT; i++ )
	{
		if( !Q_stricmp( rl_sounds[i].model, base ))
		{
			rl.sounds = &rl_sounds[i];
			break;
		}
	}

	if( !rl.def )
		return;

	RL_PlaceDefaults( base );

	for( i = 0; i < (int)( sizeof( rl_default_ofs ) / sizeof( rl_default_ofs[0] )); i++ )
	{
		if( !Q_stricmp( rl_default_ofs[i].model, base ))
		{
			memcpy( rl.ofs, rl_default_ofs[i].ofs, sizeof( rl.ofs ));
			rl.tune_prev = -2;
			break;
		}
	}

	for( i = 0; i < (int)( sizeof( rl_builtin_cfg ) / sizeof( rl_builtin_cfg[0] )); i++ )
	{
		if( !Q_stricmp( rl_builtin_cfg[i].model, base ))
			gEngfuncs.Cbuf_AddText( rl_builtin_cfg[i].text );
	}

	RL_File( file, sizeof( file ));

	if( gEngfuncs.fsapi->FileExists( file, false ))
	{
		Q_snprintf( cmd, sizeof( cmd ), "exec %s\n", file );
		gEngfuncs.Cbuf_AddText( cmd );
	}

	if( vr_rl_debug.value )
		gEngfuncs.Con_Printf( "VR reload: manual reloading is on for %s\n", base );
}

static void RL_FallbackZones( void );
static void RL_RifleBoltPlace( vec3_t out );

// ---------------------------------------------------------------------------------------------
// called by the studio renderer while the weapon is drawn
// ---------------------------------------------------------------------------------------------

// the pose the weapon is drawn at (the entity's angles are stored with the pitch negated)
/*
The places you grab for (magazine, slide, grip, gate) are worked out while the weapon is drawn, and used by the next frame before
it is drawn again. In between you have moved: walking, they trailed behind the gun. So the right hand is noted with them, and at
the start of a frame they are moved the way the hand has moved since.
*/
static qboolean rl_carry_have;
static vec3_t rl_carry[4];	// right hand: position, forward, left, up

static void RL_CarryNote( void )
{
	rl_carry_have = VR_GetWeaponHand( rl_carry[0], rl_carry[1], rl_carry[2], rl_carry[3] );
}

static void RL_CarryOne( vec3_t p, const vec3_t now[4], qboolean point )
{
	vec3_t d, local;

	VectorCopy( p, d );

	if( point )
		VectorSubtract( p, rl_carry[0], d );

	VectorSet( local, DotProduct( d, rl_carry[1] ), DotProduct( d, rl_carry[2] ), DotProduct( d, rl_carry[3] ));

	if( point )
		VectorCopy( now[0], p );
	else VectorClear( p );

	VectorMA( p, local[0], now[1], p );
	VectorMA( p, local[1], now[2], p );
	VectorMA( p, local[2], now[3], p );
}

static void RL_CarryWithHand( void )
{
	vec3_t now[4];

	if( !rl_carry_have || !VR_GetWeaponHand( now[0], now[1], now[2], now[3] ))
		return;

	RL_CarryOne( rl.gun_org, now, true );
	RL_CarryOne( rl.gun_fwd, now, false );
	RL_CarryOne( rl.gun_left, now, false );
	RL_CarryOne( rl.gun_up, now, false );
	RL_CarryOne( rl.bore, now, false );
	RL_CarryOne( rl.zone[RLZ_MAG], now, true );	// (also while the magazine is out and not drawn)
	RL_CarryOne( rl.zone[RLZ_BOLT], now, true );

	RL_CarryNote();
}

void VR_ReloadSetGunPose( const vec3_t origin, const vec3_t angles, float scale )
{
	vec3_t a, fwd, right, up;

	a[PITCH] = -angles[PITCH];
	a[YAW] = angles[YAW];
	a[ROLL] = angles[ROLL];
	AngleVectors( a, fwd, right, up );

	VectorCopy( origin, rl.gun_org );
	VectorCopy( angles, rl.gun_ang );
	VectorCopy( fwd, rl.gun_fwd );
	VectorScale( right, -1.0f, rl.gun_left );
	VectorCopy( up, rl.gun_up );
	rl.gun_scale = scale;
	rl.gun_time = gp_cl->time;
	RL_CarryNote();

	// the barrel: the controller's (or the two hands') direction, unless the weapon is held far off it
	{
		vec3_t p, f, l, u;

		if( !VR_GetHandBasis( 1, p, f, l, u ))
			VectorCopy( fwd, f );
		else
		{
			vec3_t two;

			if( VR_TwoHandAim( two ))
				VectorCopy( two, f );
		}

		VectorCopy( DotProduct( f, fwd ) > 0.96f ? f : fwd, rl.bore );
	}
}

qboolean VR_ReloadBoreDir( vec3_t out )
{
	if( !rl.active || !rl.def )
		return false;

	VectorCopy( rl.bore, out );
	return true;
}

qboolean VR_ReloadBoltInPlace( void )
{
	return rl.active && rl.def && RL_IsMP5();
}

// the animation the game itself plays on the viewmodel (before we replace it)
void VR_ReloadObserve( const char *label, float animtime )
{
	if( !label )
		label = "";

	// every new shooting animation is one shot fired (the engine puts a bullet hole where you aimed)
	if( animtime != rl.obs_anim )
	{
		rl.obs_anim = animtime;

		if(( RL_LabelHas( label, "shoot" ) || RL_LabelHas( label, "fire" ))
			&& !RL_LabelHas( label, "empty" ) && !RL_LabelHas( label, "dry" ) && !RL_LabelHas( label, "noshot" ))
		{
			rl.shot_serial++;
			gEngfuncs.Cvar_SetValue( "vr_in_shot", (float)rl.shot_serial );

			if( rl.def && ( rl.def->shells || rl.def->rifle ) && vr_rl_manual.value )
				rl.kick_time = gp_host->realtime;
		}
	}

	Q_strncpy( rl.obs, label, sizeof( rl.obs ));
	rl.obs_time = gp_cl->time;
}

// 0 = not a zone bone, 1 = magazine, 2 = bolt
int VR_ReloadBoneZone( const char *bonename )
{
	if( !rl.active || !rl.def || ( !rl.def->reload && !rl.def->cyl && !rl.def->rifle ) || !vr_rl_manual.value )
		return RLZ_NONE;

	if( RL_InList( rl.def->mag_bones, bonename ))
		return RLZ_MAG;

	if( RL_InList( rl.def->bolt_bone, bonename ))
		return RLZ_BOLT;

	return RLZ_NONE;
}

void VR_ReloadZoneAccum( int zone, const float *pos )
{
	if( zone <= RLZ_NONE || zone > RLZ_BOLT )
		return;

	if( zone == RLZ_MAG )
	{
		float h = DotProduct( pos, rl.gun_up );

		rl.acc_lo = rl.acc_n[zone] ? Q_min( rl.acc_lo, h ) : h;
		rl.acc_hi = rl.acc_n[zone] ? Q_max( rl.acc_hi, h ) : h;
	}

	VectorAdd( rl.acc[zone], pos, rl.acc[zone] );
	rl.acc_n[zone]++;
}

// one weapon model has been drawn, turn the summed vertices into zone centers. then start over
void VR_ReloadZoneFlush( void )
{
	int z;

	for( z = RLZ_MAG; z <= RLZ_BOLT; z++ )
	{
		if( rl.acc_n[z] > 0 )
		{
			VectorScale( rl.acc[z], 1.0f / rl.acc_n[z], rl.zone[z] );
			rl.zone_have[z] = true;
			rl.zone_seen[z] = true;

			if( z == RLZ_MAG )
				rl.mag_depth = rl.acc_hi - rl.acc_lo;
		}

		VectorClear( rl.acc[z] );
		rl.acc_n[z] = 0;
	}
}

qboolean VR_ReloadBoneHidden( qboolean left_pass, const char *bonename, qboolean base_hidden )
{
	if( !rl.active || !rl.def )
		return base_hidden;

	if( left_pass )
	{
		// the left hand drawn from the weapon model: only the left arm and the magazine in it
		if( rl.left_mode == 1 )
			return !( RL_InList( rl.def->left_bones, bonename ) || RL_InList( rl.def->mag_bones, bonename ));

		if( rl.left_mode == 2 )
			return !RL_InList( rl.def->left_bones, bonename );

		return base_hidden;
	}

	// the weapon in the right hand
	if( rl.twohand && RL_InList( rl.def->left_bones, bonename ))
		return false;

	if( vr_rl_manual.value && rl.def->reload && ( ws->mag_out || rl.state == RL_PULL ) && RL_InList( rl.def->mag_bones, bonename ))
		return true;

	// the rounds of the revolver: only as many as are in it (rev_head1 ... rev_head5)
	// (each round has two bones: ref_roundN and, under it, rev_headN)
	if( rl.def->cyl && vr_rl_manual.value )
	{
		int digit = -1;

		if( !Q_strnicmp( bonename, "rev_head", 8 ))
			digit = bonename[8];
		else if( !Q_strnicmp( bonename, "ref_round", 9 ))
			digit = bonename[9];

		if( digit >= '1' && digit <= '9' )
		{
			if(( digit - '0' ) > rl.def->cyl - ws->rv_gone )
				return true;
		}
	}

	return base_hidden;
}

qboolean VR_ReloadIsBoltBone( const char *bonename )
{
	return rl.active && rl.def && (( rl.def->bolt_bone[0] && RL_InList( rl.def->bolt_bone, bonename )) || ( rl.def->bolt_move && RL_InList( rl.def->bolt_move, bonename )));
}

// how far the slide / bolt is pulled back, as a shift in model axes (the barrel points along +X)
qboolean VR_ReloadBoltOffset( float off[3], float *rot )
{
	*rot = 0.0f;

	if( !rl.active || !rl.def )
		return false;

	// the revolver: the crane turns around its hinge, the cylinder goes with it
	if( rl.def->cyl )
	{
		if( fabs( rl.rv_ang ) < 0.05f )
			return false;

		off[0] = off[1] = off[2] = 0.0f;
		*rot = rl.rv_ang;
		return true;
	}

	if( rl.bolt_off < 0.001f && rl.bolt_lift < 0.001f && fabs( rl.bolt_rot ) < 0.01f )
		return false;

	*rot = rl.bolt_rot;

	off[0] = -rl.bolt_off;
	off[1] = 0.0f;
	off[2] = rl.bolt_lift;	// the handle of a bolt-action rifle goes up before the bolt goes back
	return true;
}

// is the left hand holding the weapon right now? (every vibration meant for the right hand then also goes to the left)
qboolean VR_LeftGripping( void )
{
	return rl.active && rl.twohand;
}

// the left hand is busy with the gun in the right hand: it grips it, holds a magazine, or works the bolt. It has no collider then
qboolean VR_ReloadLeftBusy( void )
{
	return rl_held.valid || ( rl.active && ( rl.twohand || rl.rf_grab || rl.state != RL_READY ));
}

// the left hand steers the gun: the weapon points from the right hand to the left hand
// the weapon in the right hand is one that is held with two hands (shotgun, rifle): no other weapon can be in the left hand
qboolean VR_ReloadWeaponTwoHanded( void )
{
	return rl.active && rl.def && rl.def->aim2h;
}

qboolean VR_ReloadTwoHandAim( void )
{
	return rl.active && rl.def && rl.def->aim2h && rl.twohand;
}

// the right hand weapon shows its idle pose while a manual reload is going on, so only what we move moves
qboolean VR_ReloadWantsIdle( void )
{
	if( !rl.active || !rl.def )
		return false;

	// the shotgun, the revolver and the rifle are loaded by hand: the animations of the game's own reload (the pump it does by itself after a shot is
	// one of them) are not shown
	if( vr_rl_manual.value && ( rl.def->shells || rl.def->cyl || rl.def->rifle ) && ( RL_LabelHas( rl.obs, "reload" ) || RL_LabelHas( rl.obs, "rel_" )))
		return true;

	// The shotgun and the rifle have no animation of their own for the pump and the bolt: it is part of the shot animation
	// (shoot1). So that one is not shown either; the kick of the shot is added to the weapon instead (VR_ReloadKick)
	if( vr_rl_manual.value && ( rl.def->shells || rl.def->rifle ) && RL_LabelHas( rl.obs, "shoot" ))
		return true;

	if( rl.def->reload && vr_rl_manual.value && ( ws->slide_back || ( ws->empty_chamber && RL_TrueClip() == 0 )))
		return true;

	if( rl.def->reload && vr_rl_manual.value && ws->stale )
	{
		if( rl.shot_serial == ws->stale_shot )
			return true;

		ws->stale = false;
	}

	return rl.state != RL_READY || (int)vr_rl_tune.value == 2;
}

// the shotgun's and rifle's shot animation holds their pump / bolt work: its sounds and brass (model events) are not wanted
qboolean VR_ReloadMuteEvents( const char *label )
{
	return rl.active && rl.def && vr_rl_manual.value && ( rl.def->shells || rl.def->rifle ) && ( RL_LabelHas( label, "shoot" ) || RL_LabelHas( label, "fire" ));
}

// the revolver's cylinder turned on its own axle
qboolean VR_ReloadSpin( float *deg )
{
	if( !rl.active || !rl.def || !rl.def->cyl || fabs( rl.rv_spin ) < 0.05f )
		return false;

	*deg = rl.rv_spin;
	return true;
}

// the kick of a shot, for the guns whose shot animation is not shown: how far back (units) and muzzle up (degrees) right now
qboolean VR_ReloadKick( float *back, float *pitch )
{
	float t, k;

	if( !rl.active || !rl.def || !rl.kick_time || vr_rl_recoil.value <= 0.0f )
		return false;

	t = (float)( gp_host->realtime - rl.kick_time );

	if( t < 0.0f || t > 0.45f )
		return false;

	k = ( t < 0.04f ) ? t / 0.04f : exp( -( t - 0.04f ) * 10.0f );
	k *= bound( 0.0f, vr_rl_recoil.value, 3.0f );
	*back = 2.5f * k;
	*pitch = ( rl.def->shells ? 8.0f : 6.0f ) * k;
	return true;
}

const float *VR_ReloadRightOffsets( void )
{
	if( !rl.active || !rl.def )
		return rl_zero;

	if(( rl.def->reload && ( ws->mag_out || rl.state != RL_READY )) || (int)vr_rl_tune.value == 2 )
		return rl.ofs[2];

	return rl_zero;
}

// ---------------------------------------------------------------------------------------------
// the left hand
// ---------------------------------------------------------------------------------------------

// what the left hand should look like. returns false when the normal universal left hand is right
qboolean VR_ReloadLeftDraw( vr_rl_left_t *d )
{
	int mode = 0, tune = (int)vr_rl_tune.value;
	const float *o;

	rl.left_mode = 0;
	rl.seat_on = false;
	VR_SetLeftHandAnchor( NULL, NULL, NULL );

	if( rl.active && rl.def )
		RL_FallbackZones();

	if( !rl.active || !rl.def )
		return false;

	if( tune == 0 && !RL_HandLoaded( ))
		mode = 1;
	else if( tune == 1 && rl.def->bolt_seq >= 0 )
		mode = 2;
	else if( rl.twohand )
		mode = 3;
	else if( rl.state == RL_PULL )
		mode = 1;
	else if( RL_HeldIs( VRI_MAG ) && rl.def->reload )
		mode = 1;
	else if( rl.state == RL_BOLT && rl.def->bolt_seq >= 0 )
		mode = 2;

	// the ordinary left hand with a round, or with something that belongs to another gun. it follows the thing along the rail
	if( !mode && ( rl_held.valid || ( tune == 0 && RL_HandLoaded( ))))
	{
		vec3_t at;

		VectorCopy( rl.lhand, at );


		VectorCopy( at, rl.anchor_pt );
		VR_SetLeftHandAnchor( at, rl.ofs[0], NULL );
		rl.left_mode = 5;
		return false;
	}

	if( !mode )
	{
		vec3_t anchor;
		qboolean on = false;

		// the bolt of a long gun (no slide animation to show): the ordinary left hand, but it sits ON the bolt and goes back with it,
		// not wherever the controller wanders to. The place is worked out here, from the weapon as it was drawn a moment ago in this
		// same eye: a place worked out earlier lags behind the gun, differently in each eye
		if((( rl.state == RL_BOLT && !rl.def->rifle ) || ( tune == 1 && !rl.twohand )) && rl.def->bolt_seq < 0 && rl.def->rule != RULE_NONE && rl.zone_have[RLZ_BOLT] )
		{
			VectorCopy( rl.zone[RLZ_BOLT], anchor );

			// a place of the user's choosing does not move with the bolt by itself
			if( !rl.zone_seen[RLZ_BOLT] )
				VectorMA( anchor, -rl.bolt_off * rl.gun_scale, rl.gun_fwd, anchor );

			on = true;
		}
		else if( rl.def->rifle && ( rl.rf_grab || ( tune == 1 && !rl.twohand )))
		{
			RL_RifleBoltPlace( anchor );
			on = true;
		}

		if( !on )
			return false;

		VectorCopy( anchor, rl.anchor_pt );
		{
			vec3_t fr[3];

			VectorCopy( rl.gun_fwd, fr[0] );
			VectorCopy( rl.gun_left, fr[1] );
			VectorCopy( rl.gun_up, fr[2] );
			VR_SetLeftHandAnchor( anchor, rl.ofs[1], (const vec3_t *)fr );
		}

		rl.left_mode = 4;
		return false;
	}

	memset( d, 0, sizeof( *d ));

	if( mode == 3 )
	{
		d->hide = true;
		return true;
	}

	d->weapon_model = true;
	d->scale = VR_GetViewModelScale() * rl.ofs[mode == 1 ? 0 : 1][6];	// the same size as the weapon in the right hand, times the tuned factor
	rl.left_mode = mode;

	if( mode == 1 )
	{
		// free in the air, held at the left controller
		o = rl.ofs[0];
		d->seq = vr_rl_mag_seq.value >= 0.0f ? (int)vr_rl_mag_seq.value : rl.def->mag_seq;
		d->seq_auto = ( d->seq == -2 );
		d->frame = vr_rl_mag_frame.value >= 0.0f ? vr_rl_mag_frame.value : (float)rl.def->mag_frame;

		// the pose turns the hand around the controller (VR_GetLeftHandPoseAxes), so it stays fixed to it whatever pitch and yaw are
		// sliding into (or out of) the gun: the same pose, turned and moved by the renderer so the magazine meets the rail
		if( rl.state == RL_PULL || ( rl_held.valid && rl_held.railed ))
		{
			vec3_t well, axis;
			float depth;

			rl.seat_on = true;

			if( rl.state == RL_PULL )
			{
				RL_Well( well, axis, &depth );
				VectorMA( well, rl.pull_s * depth, axis, rl.seat_pos );
			}
			else VectorCopy( rl_held.rail_pos, rl.seat_pos );
		}

		if( !VR_GetLeftHandPoseAxes( d->origin, d->angles, o, d->axes ))
			d->hide = true;
		else d->axes_on = true;

		return true;
	}

	// glued to the weapon, on the bolt. the bolt itself is moved by VR_ReloadBoltOffset
	o = rl.ofs[1];
	d->seq = rl.def->bolt_seq;
	d->frame = (float)rl.def->bolt_frame;

	{
		vec3_t G[3], M[3], pivot, rel, org;
		float shift = ( rl.bolt_off - rl.def->travel ) * rl.gun_scale;
		float ra, rb, rc;

		VectorCopy( rl.gun_fwd, G[0] ); VectorCopy( rl.gun_left, G[1] ); VectorCopy( rl.gun_up, G[2] );
		VectorCopy( G[0], M[0] ); VectorCopy( G[1], M[1] ); VectorCopy( G[2], M[2] );

		// bolt animation shows the hand with the bolt all the way back, so at "forward" the hand sits further forward
		VectorMA( rl.gun_org, -shift, rl.bore, org );
		VectorMA( org, rl.bolt_lift * rl.gun_scale, rl.gun_up, org );	// up into the notch with the handle
		VectorMA( org, -o[0], rl.gun_fwd, org );
		VectorMA( org, -o[1], rl.gun_left, org );
		VectorMA( org, -o[2], rl.gun_up, org );

		// pitch / yaw / roll turn the hand around the slide it holds, in the axes of the weapon, so it stays on the slide whatever the
		// numbers are. (turning it around the model's own origin, which is far from the hand, swings it away)
		if( o[3] || o[4] || o[5] )
		{
			if( rl.zone_have[RLZ_BOLT] )
				VectorCopy( rl.zone[RLZ_BOLT], pivot );
			else VectorCopy( rl.gun_org, pivot );

			VectorSubtract( org, pivot, rel );
			ra = DotProduct( rel, G[0] );
			rb = DotProduct( rel, G[1] );
			rc = DotProduct( rel, G[2] );

			VR_TurnFrame( G, M, o[3], o[4], o[5] );

			VectorMA( pivot, ra, G[0], org );
			VectorMA( org, rb, G[1], org );
			VectorMA( org, rc, G[2], org );
		}

		VectorCopy( org, d->origin );

		VectorCopy( M[0], d->axes[0] ); VectorCopy( M[1], d->axes[1] ); VectorCopy( M[2], d->axes[2] );
		VR_AxesToAngles( M[0], M[1], M[2], d->angles );
		d->axes_on = true;
	}

	return true;
}

// The arm cut of the left hand drawn from the weapon model: its own distance and tilt (vr_rl_cut...), and with the hand on the slide the
// plane follows the weapon, not the controller. off = no cut at all (the magazine that falls)
qboolean VR_ReloadCut( float *cut, float *pitch, float *yaw, qboolean *off, qboolean *basis, vec3_t fwd, vec3_t left, vec3_t up, vec3_t pos, qboolean *has_pos )
{
	const float *o;

	*off = false;
	*basis = false;
	*has_pos = false;

	if( !rl.active || !rl.def )
		return false;

	if( !rl.left_mode )
		return false;

	o = rl.ofs[( rl.left_mode == 2 || rl.left_mode == 4 ) ? 1 : 0];
	*cut = o[7];
	*pitch = o[8];
	*yaw = o[9];

	if( rl.left_mode == 2 )
	{
		VectorCopy( rl.gun_fwd, fwd );
		VectorCopy( rl.gun_left, left );
		VectorCopy( rl.gun_up, up );
		*basis = true;

		// the plane sits on the slide the hand holds, not on the controller: the controller turns and wobbles in the hand's grip, and the
		// cut would go around with it and cut the hand. The slide is where the hand is, and it moves with the weapon and with the slide
		if( rl.zone_have[RLZ_BOLT] )
			VectorCopy( rl.zone[RLZ_BOLT], pos );
		else VectorCopy( rl.gun_org, pos );

		*has_pos = true;
	}
	else if( rl.left_mode == 4 )
	{
		// the hand on a bolt: the plane sits where the hand sits, and is turned by the weapon. Turned by the controller, it went
		// around the hand with your wrist and cut into it
		VectorCopy( rl.gun_fwd, fwd );
		VectorCopy( rl.gun_left, left );
		VectorCopy( rl.gun_up, up );
		*basis = true;
		VectorCopy( rl.anchor_pt, pos );
		*has_pos = true;
	}
	else if( rl.left_mode == 5 )
	{
		// the hand that follows a round along its rail
		VectorCopy( rl.anchor_pt, pos );
		*has_pos = true;
	}

	return true;
}

// the left hand drawn from the weapon model (holding the magazine, or on the slide): where its arm is cut, behind its wrist
qboolean VR_ReloadWeaponHandCut( float *cut, float *pitch, float *yaw )
{
	if( rl.left_mode != 1 && rl.left_mode != 2 )
		return false;

	*cut = vr_rl_hand_cut.value;
	*pitch = vr_rl_hand_cut_pitch.value;
	*yaw = vr_rl_hand_cut_yaw.value;
	return true;
}

// the magazine in that hand, moved against it (forward, left, up of the hand)
qboolean VR_ReloadMagMove( vec3_t move )
{
	if( rl.left_mode != 1 )
		return false;

	for( int k = 0; k < 3; k++ )
		move[k] = rl.lb[0][k] * vr_rl_mag_move_x.value + rl.lb[1][k] * vr_rl_mag_move_y.value + rl.lb[2][k] * vr_rl_mag_move_z.value;

	return true;
}

// is the renderer to turn and move the hand drawn from the weapon so that its magazine sits on this spot?
qboolean VR_ReloadSeat( vec3_t pos, qboolean *snap )
{
	if( !rl.seat_on )
		return false;

	VectorCopy( rl.seat_pos, pos );
	*snap = ( rl.state == RL_PULL );	// taking hold of the magazine in the gun: the hand is there at once, it does not fly over
	return true;
}

qboolean VR_ReloadMagList( const char **bones )
{
	if( !rl.def || !rl.def->reload )
		return false;

	*bones = rl.def->mag_bones;
	return true;
}

// where the magazine in the hand was drawn (before any turning): kept from the hand's point of view
void VR_ReloadNoteHeldMag( const vec3_t middle )
{
	vec3_t d;

	if( rl.left_mode != 1 )
		return;

	VectorSubtract( middle, rl.lhand, d );

	if( DotProduct( d, d ) > 25.0f * 25.0f )
		return;

	for( int k = 0; k < 3; k++ )
		rl.mag_local[k] = DotProduct( d, rl.lb[k] );

	rl.mag_local_ok = true;
}

// 0 = the thing in the left hand (or the round shown while adjusting)
qboolean VR_ReloadExtraDraw( int which, vr_itemdraw_t *out )
{
	vec3_t org, axes[3];

	if( which == 0 )
	{
		if( !rl_held.valid && (int)vr_rl_tune.value == 3 && rl.active && rl.def && RL_HandLoaded( ))
		{
			vr_item_t it;
			vec3_t at;

			RL_SeatPreview( at );
			VectorMA( at, rl.def->rifle ? -1.0f : 1.0f, rl.def->rifle ? rl.gun_up : rl.gun_fwd, at );
			RL_GunAxes( axes );
			RL_InsertAxes( (const vec3_t *)axes, axes );
			RL_MakeRound( &it );
			VR_ItemDrawSetup( &it, at, (const vec3_t *)axes, out );
			return true;
		}

		if( !rl_held.valid )
		{
			// adjusting where the hand holds a round: one is shown in it
			vr_item_t it;

			if( !rl.active || !rl.def || !RL_HandLoaded() || (int)vr_rl_tune.value != 0 )
				return false;

			memset( &rl_held.it, 0, sizeof( rl_held.it ));
			rl_held.it.type = VRI_ROUND;
			RL_HeldPos( org, axes );
			RL_MakeRound( &it );
			VR_ItemDrawSetup( &it, org, (const vec3_t *)axes, out );
			return true;
		}

		// a magazine of the gun in hand is drawn in the hand itself, on the rail too
		if( rl.active && rl.def && RL_HeldIs( VRI_MAG ) && rl.def->reload )
			return false;

		float rot[3][3];
		vec3_t pivot, to;

		if( RL_RoundTurn( rot, pivot, to, axes ))
			VR_ItemDrawSetup( &rl_held.it, to, (const vec3_t *)axes, out );
		else if( rl_held.railed )
			VR_ItemDrawSetup( &rl_held.it, rl_held.rail_pos, (const vec3_t *)rl_held.rail_axes, out );
		else
		{
			RL_HeldPos( org, axes );
			VR_ItemDrawSetup( &rl_held.it, org, (const vec3_t *)axes, out );
		}

		return true;
	}

	if( !rl.active || !rl.def || !vr_rl_manual.value )
		return false;

	RL_GunAxes( axes );

	return false;
}

qboolean VR_ReloadNameInList( const char *list, const char *name )
{
	return RL_InList( list, name );
}

// the sound of something dropped landing
void VR_ReloadLandSound( int type, const float *pos )
{
	if( type == VRI_MAG )
		RL_SoundAt( RLE_MAGDROP, pos );
}

// which model a loose round of the gun in your hand is
static const char *RL_RoundModel( void )
{
	if( !rl.def )
		return "models/shell.mdl";

	if( rl.def->shells )
		return vr_rl_shell_model.string;

	if( rl.def->rifle || !Q_stricmp( rl.def->model, "v_g43" ) || !Q_stricmp( rl.def->model, "v_m16" ) || !Q_stricmp( rl.def->model, "v_famas" ))
		return vr_rl_rifle_model.string;

	return vr_rl_bullet_model.string;
}

// how long a round of the gun in your hand really is, in units (1 unit = 1 inch): shotgun shell, rifle, pistol
static float RL_RoundLength( void )
{
	if( !rl.def )
		return 1.1f;

	if( rl.def->shells )
		return 2.6f;

	if( rl.def->rifle || !Q_stricmp( rl.def->model, "v_g43" ))
		return 2.8f;

	if( !Q_stricmp( rl.def->model, "v_m16" ) || !Q_stricmp( rl.def->model, "v_famas" ))
		return 2.0f;

	if( rl.def->cyl )
		return 1.5f;

	return 1.1f;
}

// A round thrown out of the port at the side of the gun: it flies to the right, falls, bounces on the floor and lies there for a while
static void RL_EjectRound( void )
{
	vec3_t port;
	int i, slot = -1;

	if( !vr_rl_eject_fx.value || !rl.active || !rl.def || gp_cl->time < rl.eject_next )
		return;

	rl.eject_next = gp_cl->time + 0.25;

	for( i = 0; i < 6 && slot < 0; i++ )
		if( !rl.cas[i].live )
			slot = i;

	if( slot < 0 )
	{
		// all busy: the one that has lain there longest goes
		slot = 0;

		for( i = 1; i < 6; i++ )
			if( rl.cas[i].end < rl.cas[slot].end )
				slot = i;
	}

	{
		vec3_t vel;

		RL_PortPos( port, vel );
		VectorCopy( vel, rl.cas[slot].vel );
	}

	rl.cas[slot].live = true;
	rl.cas[slot].rest = false;
	rl.cas[slot].last = gp_cl->time;
	rl.cas[slot].end = gp_cl->time + 6.0;
	VectorCopy( port, rl.cas[slot].org );

	// the angles of an entity keep the pitch negated: it is only a spin, it does not matter
	VectorSet( rl.cas[slot].ang, gEngfuncs.COM_RandomFloat( 0.0f, 360.0f ), gEngfuncs.COM_RandomFloat( 0.0f, 360.0f ), gEngfuncs.COM_RandomFloat( 0.0f, 360.0f ));
	VectorSet( rl.cas[slot].spin, gEngfuncs.COM_RandomFloat( -900.0f, 900.0f ), gEngfuncs.COM_RandomFloat( -900.0f, 900.0f ), gEngfuncs.COM_RandomFloat( -900.0f, 900.0f ));
	rl.cas[slot].last = gp_cl->time;
	rl.cas[slot].end = gp_cl->time + 5.0;
	rl.cas[slot].scale = bound( 0.2f, vr_rl_eject_size.value, 6.0f );
	rl.cas[slot].length = RL_RoundLength();
	Q_strncpy( rl.cas[slot].model, rl.def->shells ? "models/shotgunshell.mdl" : RL_RoundModel(), sizeof( rl.cas[slot].model ));
}

// the revolver's cartridges falling out of the open cylinder (muzzle up: they slide out of the back of it)
static void RL_DropRounds( int count )
{
	vec3_t from;
	int i, k;

	if( !vr_rl_eject_fx.value || !rl.def )
		return;

	if( rl.zone_have[RLZ_BOLT] )
		VectorCopy( rl.zone[RLZ_BOLT], from );
	else VectorCopy( rl.gun_org, from );

	for( i = 0; i < count && i < 6; i++ )
	{
		VectorMA( from, -1.0f, rl.gun_fwd, rl.cas[i].org );


		for( k = 0; k < 3; k++ )
		{
			rl.cas[i].org[k] += gEngfuncs.COM_RandomFloat( -0.5f, 0.5f );
			rl.cas[i].vel[k] = -rl.gun_fwd[k] * gEngfuncs.COM_RandomFloat( 15.0f, 35.0f ) + gEngfuncs.COM_RandomFloat( -12.0f, 12.0f );
			rl.cas[i].ang[k] = gEngfuncs.COM_RandomFloat( 0.0f, 360.0f );
			rl.cas[i].spin[k] = gEngfuncs.COM_RandomFloat( -500.0f, 500.0f );
		}

		rl.cas[i].live = true;
		rl.cas[i].rest = false;
		rl.cas[i].last = gp_cl->time;
		rl.cas[i].end = gp_cl->time + 5.0;
		rl.cas[i].scale = bound( 0.2f, vr_rl_eject_size.value, 6.0f );
		rl.cas[i].length = RL_RoundLength();
		Q_strncpy( rl.cas[i].model, "models/shell.mdl", sizeof( rl.cas[i].model ));
	}
}

static void RL_CasingsUpdate( void )
{
	int i, k;

	for( i = 0; i < 6; i++ )
	{
		float dt;
		vec3_t np;
		pmtrace_t tr_;

		if( !rl.cas[i].live )
			continue;

		if( gp_cl->time > rl.cas[i].end )
		{
			rl.cas[i].live = false;
			continue;
		}

		dt = bound( 0.001f, (float)( gp_cl->time - rl.cas[i].last ), 0.05f );
		rl.cas[i].last = gp_cl->time;

		if( rl.cas[i].rest )
			continue;

		rl.cas[i].vel[2] -= 800.0f * dt;
		VectorMA( rl.cas[i].org, dt, rl.cas[i].vel, np );

		for( k = 0; k < 3; k++ )
			rl.cas[i].ang[k] += rl.cas[i].spin[k] * dt;

		tr_ = gEngfuncs.CL_TraceLine( rl.cas[i].org, np, PM_WORLD_ONLY );

		if( tr_.fraction < 1.0f || tr_.startsolid )
		{
			float d = DotProduct( rl.cas[i].vel, tr_.plane.normal );

			// bounce off the floor (or the wall), less each time; when it hardly moves any more it lies there
			VectorMA( rl.cas[i].vel, -1.35f * d, tr_.plane.normal, rl.cas[i].vel );
			VectorScale( rl.cas[i].vel, 0.6f, rl.cas[i].vel );
			VectorScale( rl.cas[i].spin, 0.5f, rl.cas[i].spin );
			VectorMA( tr_.endpos, 0.3f, tr_.plane.normal, rl.cas[i].org );

			if( DotProduct( rl.cas[i].vel, rl.cas[i].vel ) < 40.0f * 40.0f )
			{
				VectorClear( rl.cas[i].vel );
				VectorClear( rl.cas[i].spin );
				rl.cas[i].rest = true;
			}

			continue;
		}

		VectorCopy( np, rl.cas[i].org );
	}
}

// a round that was thrown out of the gun (renderer): where, how it is turned, and what it is
qboolean VR_ReloadCasingDraw( int idx, vec3_t origin, vec3_t angles, float *scale, float *length, char *model, size_t modelsize )
{
	if( idx < 0 || idx >= 6 || !rl.cas[idx].live )
		return false;

	VectorCopy( rl.cas[idx].org, origin );
	VectorCopy( rl.cas[idx].ang, angles );
	*scale = rl.cas[idx].scale;
	*length = rl.cas[idx].length;
	Q_strncpy( model, rl.cas[idx].model, modelsize );
	return true;
}

// the trigger was pulled on a gun that has to be racked, bolted or closed first (or has no magazine): the click of an empty gun
static void RL_FireBlockedFeedback( int mask, int pressed )
{
	if( !( mask & ( 1 << RLB_RTRIGGER )) || !( pressed & ( 1 << RLB_RTRIGGER )) || gp_cl->time < rl.noclick_next )
		return;

	rl.noclick_next = gp_cl->time + 0.3;
	RL_PlayFile( "weapons/weapon_fire_empty_noclick.wav" );
	RL_Haptic( RLH_RIGHT, 700.0f );
}

static float RL_Dist( const vec3_t a, const vec3_t b )
{
	vec3_t d;

	VectorSubtract( a, b, d );
	return VectorLength( d );
}

// ---------------------------------------------------------------------------------------------
// the guns with magazines
// ---------------------------------------------------------------------------------------------
static qboolean RL_MagGun( void )
{
	return rl.def && rl.def->reload;
}

static qboolean RL_IsMP5( void )
{
	return rl.def && !Q_stricmp( rl.def->model, "v_mp5" );
}

// rounds in a full magazine (the game's own numbers, hl.dll)
static int RL_CapOf( const char *model )
{
	static const struct { const char *model; int cap; } caps[] =
	{
		{ "v_glock", 15 }, { "v_vp70", 18 }, { "v_p345", 8 }, { "v_g43", 10 }, { "v_mp5", 30 }, { "v_m16", 20 }, { "v_famas", 30 },
	};
	int i;

	for( i = 0; i < (int)( sizeof( caps ) / sizeof( caps[0] )); i++ )
	{
		if( !Q_stricmp( caps[i].model, model ))
			return caps[i].cap;
	}

	return 10;
}

static int RL_MagCap( void )
{
	return RL_CapOf( rl.def ? rl.def->model : "" );
}

static qboolean RL_Chambered( void )
{
	return !ws->empty_chamber && RL_TrueClip() > 0;
}

// where the magazine sits, which way it comes out (down, the pistols' a little backwards), and how deep it is in
static void RL_Well( vec3_t well, vec3_t axis, float *depth )
{
	float a = 0.0f;

	if( rl.def && ( !Q_stricmp( rl.def->model, "v_glock" ) || !Q_stricmp( rl.def->model, "v_vp70" ) || !Q_stricmp( rl.def->model, "v_p345" )))
		a = DEG2RAD( 15.0f );

	if( rl.zone_have[RLZ_MAG] )
		VectorCopy( rl.zone[RLZ_MAG], well );
	else VectorCopy( rl.gun_org, well );

	VectorScale( rl.gun_up, -cos( a ), axis );
	VectorMA( axis, -sin( a ), rl.gun_fwd, axis );

	*depth = rl.mag_depth > 0.5f ? bound( 2.5f, rl.mag_depth, 10.0f ) : 5.0f;
}

static void RL_GunAxes( vec3_t axes[3] )
{
	VectorCopy( rl.gun_fwd, axes[0] );
	VectorCopy( rl.gun_left, axes[1] );
	VectorCopy( rl.gun_up, axes[2] );
}

static void RL_MakeMag( vr_item_t *it, int rounds )
{
	memset( it, 0, sizeof( *it ));
	it->type = VRI_MAG;
	Q_strncpy( it->weapon, rl.base, sizeof( it->weapon ));

	if( tr.viewent && tr.viewent->model )
		Q_strncpy( it->model, tr.viewent->model->name, sizeof( it->model ));

	Q_strncpy( it->bones, rl.def->mag_bones, sizeof( it->bones ));
	it->rounds = rounds;
	it->kind = RL_Kind();
	it->unlimited = rl.def->unlimited;
	it->mirror = VR_ViewModelMirror();
	it->scale = rl.gun_scale;
}

// one loose round of the gun in hand
static void RL_MakeRound( vr_item_t *it )
{
	memset( it, 0, sizeof( *it ));
	it->type = VRI_ROUND;
	Q_strncpy( it->weapon, rl.base, sizeof( it->weapon ));
	Q_strncpy( it->model, RL_RoundModel(), sizeof( it->model ));
	it->rounds = 1;
	it->kind = RL_Kind();
	it->unlimited = rl.def->unlimited;
	it->scale = bound( 0.2f, vr_rl_eject_size.value, 6.0f );
	it->length = RL_RoundLength();
}

// the magazine comes out of the gun: the round in the chamber stays. the caller puts the magazine somewhere
static void RL_TakeMagOut( vr_item_t *it )
{
	int clip = RL_TrueClip(), ch = RL_Chambered() ? 1 : 0;

	RL_MakeMag( it, Q_max( 0, clip - ch ));
	RL_ClipSet( ch );
	ws->mag_out = true;
}

static void RL_PutMagIn( int rounds )
{
	// (taking the magazine out leaves at most the chambered round: if something is in the gun now, that is it)
	qboolean ch = RL_TrueClip() > 0;

	if( vr_rl_debug.value )
		gEngfuncs.Con_Printf( "VR reload: magazine in: %d in the chamber + %d from the magazine\n", ch ? RL_TrueClip() : 0, rounds );

	ws->mag_out = false;

	if( ch )
	{
		// a round was in the chamber all along: ready at once, one more than the magazine holds
		RL_ClipAdd( rounds );
		ws->empty_chamber = false;
		RL_Ready();
	}
	else
	{
		RL_ClipSet( rounds );
		ws->empty_chamber = true;	// the slide / bolt still has to be worked
	}

	RL_Sound( RLE_MAGIN );
	RL_Haptic( RLH_BOTH, 2200.0f );
}

// ---- thrown out of the port ----
static void RL_PortPos( vec3_t out, vec3_t vel )
{
	vec3_t right;
	int k;

	VectorScale( rl.gun_left, -1.0f, right );

	if( rl.def->shells )
	{
		vec3_t grip;

		RL_GripPoint( grip );
		VectorMA( grip, vr_rl_sg_port_x.value, rl.gun_fwd, out );
		VectorMA( out, vr_rl_sg_port_y.value, rl.gun_left, out );
		VectorMA( out, vr_rl_sg_port_z.value, rl.gun_up, out );
	}
	else if( rl.def->rifle )
		RL_RifleBoltPlace( out );
	else if( rl.zone_have[RLZ_BOLT] )
	{
		VectorMA( rl.zone[RLZ_BOLT], 0.8f, right, out );
		VectorMA( out, 0.3f, rl.gun_up, out );
	}
	else VectorMA( rl.gun_org, 6.0f, rl.gun_fwd, out );

	RL_Place( RLP_PORT, out, out );

	if( vel )
	{
		float r = gEngfuncs.COM_RandomFloat( 50.0f, 75.0f ), u = gEngfuncs.COM_RandomFloat( 30.0f, 55.0f ), b = gEngfuncs.COM_RandomFloat( 4.0f, 16.0f );

		for( k = 0; k < 3; k++ )
			vel[k] = right[k] * r + rl.gun_up[k] * u - rl.gun_fwd[k] * b + rl.gvel[k];
	}
}

// a live round comes out: it can be picked up again
static void RL_EjectLive( void )
{
	vr_item_t it;
	vec3_t at, vel, axes[3];

	RL_MakeRound( &it );
	RL_PortPos( at, vel );
	RL_GunAxes( axes );
	VR_ItemSpawn( &it, at, vel, (const vec3_t *)axes );
}

// the slide / bolt is all the way back: what is in the chamber comes out
static void RL_BoltRear( void )
{
	if( RL_Chambered( ))
	{
		RL_EjectLive();
		RL_ClipAdd( -1 );
	}

	ws->empty_chamber = true;
	RL_Sound( RLE_BOLTBACK );
	RL_Haptic( RLH_BOTH, 1800.0f );
}

// the slide / bolt goes forward: it takes a round from the magazine, or stays back on an empty one
static void RL_BoltHome( void )
{
	int clip = RL_TrueClip();

	if( rl.def->rule == RULE_LOCKED && !ws->mag_out && clip == 0 )
	{
		ws->slide_back = true;
		return;
	}

	ws->slide_back = false;
	RL_Sound( RLE_BOLTFWD );
	RL_Haptic( RLH_BOTH, 1500.0f );

	if( !ws->mag_out && clip > 0 )
	{
		ws->empty_chamber = false;

		// the game's idle may still be the one of an empty gun (slide open) until it has shot again
		ws->stale = true;
		ws->stale_shot = rl.shot_serial;
		RL_Ready();
	}
}

// ---------------------------------------------------------------------------------------------
// what the left hand holds: a magazine or a round. from the hip pouch or off the floor, any time
// ---------------------------------------------------------------------------------------------
static qboolean RL_HeldIs( int type )
{
	return rl_held.valid && rl_held.it.type == type && !Q_stricmp( rl_held.it.weapon, rl.base );
}

static void RL_HeldTake( const vr_item_t *it )
{
	rl_held.preview = false;
	float full = ( it->type == VRI_MAG && RL_MagGun( )) ? bound( 0.0f, it->rounds / (float)RL_MagCap(), 1.0f ) : 0.3f;

	memset( &rl_held, 0, sizeof( rl_held ));
	rl_held.it = *it;
	rl_held.valid = true;
	RL_Sound( RLE_MAGGRAB );
	RL_Haptic( RLH_LEFT, 700.0f + 1500.0f * full );	// a full magazine is heavier than an empty one
}

// the middle of the magazine in the left hand: where the one you see was drawn, or a guess before it ever was
static void RL_HeldMagPos( const vec3_t lpos, vec3_t out )
{
	if( !rl.mag_local_ok )
	{
		VectorMA( lpos, vr_rl_mag_lift.value, rl.lb[2], out );
		return;
	}

	VectorMA( lpos, rl.mag_local[0], rl.lb[0], out );
	VectorMA( out, rl.mag_local[1], rl.lb[1], out );
	VectorMA( out, rl.mag_local[2], rl.lb[2], out );
}

static void RL_SeatPreview( vec3_t at )
{
	// where a round ends up when it is in
	if( rl.def->shells )
	{
		vec3_t grip;

		RL_GripPoint( grip );
		RL_ShellGate( grip, at );
	}
	else if( rl.def->rifle )
	{
		RL_RifleBoltPlace( at );
		VectorMA( at, vr_rl_rf_gate_x.value, rl.gun_fwd, at );
		VectorMA( at, vr_rl_rf_gate_y.value, rl.gun_left, at );
		VectorMA( at, vr_rl_rf_gate_z.value, rl.gun_up, at );
	}
	else
	{
		VectorCopy( rl.zone_have[RLZ_BOLT] ? rl.zone[RLZ_BOLT] : rl.gun_org, at );
		VectorMA( at, vr_rl_rv_gate_x.value, rl.gun_fwd, at );
		VectorMA( at, vr_rl_rv_gate_y.value, rl.gun_left, at );
		VectorMA( at, vr_rl_rv_gate_z.value, rl.gun_up, at );
	}

	RL_Place( RLP_GATE, at, at );
}

// the turn (w of the way) that brings a round held one way to point the way it goes in. rot, and where it turns about and ends up
static qboolean RL_RoundTurn( float rot[3][3], vec3_t pivot, vec3_t to, vec3_t axes[3] )
{
	vec3_t hax[3], v;
	float s, c, ang, t, w;

	// "vr_rl_adjust hand": the round and the hand stand at their place in the gun, wherever the controller is
	if( (int)vr_rl_tune.value == 4 && rl_held.valid && rl_held.it.type == VRI_ROUND )
	{
		vec3_t gun[3];

		RL_GunAxes( gun );
		RL_InsertAxes( (const vec3_t *)gun, rl_held.rail_axes );
		RL_SeatPreview( rl_held.rail_pos );
		rl_held.railed = true;
		rl_held.since = 0.0;
	}

	if( !rl_held.valid || !rl_held.railed || rl_held.it.type != VRI_ROUND )
		return false;

	RL_HeldPos( pivot, hax );
	w = bound( 0.0f, (float)( gp_cl->time - rl_held.since ) / 0.12f, 1.0f );

	// the whole rotation from how it is held to how it goes in, as an axis and an angle, and w of it
	{
		float m[3][3];

		for( int k = 0; k < 3; k++ )
		{
			for( int j = 0; j < 3; j++ )
				m[k][j] = rl_held.rail_axes[0][k] * hax[0][j] + rl_held.rail_axes[1][k] * hax[1][j] + rl_held.rail_axes[2][k] * hax[2][j];
		}

		c = bound( -1.0f, ( m[0][0] + m[1][1] + m[2][2] - 1.0f ) * 0.5f, 1.0f );
		ang = acos( c );

		if( c > -0.99f )
		{
			v[0] = m[2][1] - m[1][2];
			v[1] = m[0][2] - m[2][0];
			v[2] = m[1][0] - m[0][1];
		}
		else
		{
			// half a turn: the axis is the longest column of m + 1
			int best = 0;

			for( int j = 1; j < 3; j++ )
			{
				if( m[j][j] > m[best][best] )
					best = j;
			}

			for( int k = 0; k < 3; k++ )
				v[k] = m[k][best] + ( k == best ? 1.0f : 0.0f );
		}

		if( VectorNormalizeLength( v ) < 0.0001f )
			VectorSet( v, 0.0f, 0.0f, 1.0f );

		// (in the half-turn case the axis' direction has to agree with the rest of the rotation)
		if( c <= -0.99f && v[0] * ( m[2][1] - m[1][2] ) + v[1] * ( m[0][2] - m[2][0] ) + v[2] * ( m[1][0] - m[0][1] ) < 0.0f )
			VectorNegate( v, v );
	}

	s = sin( ang );
	c = cos( ang );
	t = 1.0f - c;
	rot[0][0] = t * v[0] * v[0] + c;	rot[0][1] = t * v[0] * v[1] - s * v[2];	rot[0][2] = t * v[0] * v[2] + s * v[1];
	rot[1][0] = t * v[0] * v[1] + s * v[2];	rot[1][1] = t * v[1] * v[1] + c;	rot[1][2] = t * v[1] * v[2] - s * v[0];
	rot[2][0] = t * v[0] * v[2] - s * v[1];	rot[2][1] = t * v[1] * v[2] + s * v[0];	rot[2][2] = t * v[2] * v[2] + c;

	// the hand alone: turned on about the round's centre by this gun's own angles (the thumb stays on the round)
	if( !axes )
	{
		float ang2[3] = { rl.hrot[0], rl.hrot[1], rl.hrot[2] }, both[3][3];
		vec3_t gun[3], res[3];

		RL_GunAxes( gun );
		RL_TurnAxes( ang2, (const vec3_t *)gun, res );

		for( int k = 0; k < 3; k++ )
		{
			for( int j = 0; j < 3; j++ )
			{
				both[k][j] = 0.0f;

				for( int n = 0; n < 3; n++ )
					both[k][j] += ( res[0][k] * gun[0][n] + res[1][k] * gun[1][n] + res[2][k] * gun[2][n] ) * rot[n][j];
			}
		}

		memcpy( rot, both, sizeof( both ));
	}

	for( int k = 0; k < 3; k++ )
	{
		to[k] = pivot[k] + ( rl_held.rail_pos[k] - pivot[k] ) * w;

		if( axes )
		{
			for( int i = 0; i < 3; i++ )
				axes[i][k] = rot[k][0] * hax[i][0] + rot[k][1] * hax[i][1] + rot[k][2] * hax[i][2];
		}
	}

	return true;
}

// the ordinary left hand with that round: the renderer turns it the same way
qboolean VR_ReloadHandTurn( float rot[3][3], vec3_t pivot, vec3_t to )
{
	return rl.left_mode == 5 && RL_RoundTurn( rot, pivot, to, NULL );
}

// where the thing in the hand is, before any rail takes hold of it
static void RL_HeldPos( vec3_t org, vec3_t axes[3] )
{
	int i;

	if( rl_held.it.type == VRI_MAG )
	{
		RL_HeldMagPos( rl.lhand, org );

		for( i = 0; i < 3; i++ )
			VectorCopy( rl.lb[i], axes[i] );
	}
	else
	{
		vec3_t a;
		float p = DEG2RAD( vr_rl_shell_pitch.value ), y = DEG2RAD( vr_rl_shell_yaw.value ), r = DEG2RAD( vr_rl_shell_roll.value );
		float cp = cos( p ), sp = sin( p ), cy = cos( y ), sy = sin( y ), cr = cos( r ), sr = sin( r );

		// the three axes of the round in the hand's frame (yaw, then pitch, then roll): always square to each other, so the
		// round never stretches or flattens, whatever the numbers
		const float m[3][3] =
		{
			{ cy * cp, sy * cp, -sp },
			{ cy * sp * sr - sy * cr, sy * sp * sr + cy * cr, cp * sr },
			{ cy * sp * cr + sy * sr, sy * sp * cr - cy * sr, cp * cr },
		};

		VectorMA( rl.lhand, vr_rl_shell_x.value, rl.lb[0], org );
		VectorMA( org, vr_rl_shell_y.value, rl.lb[1], org );
		VectorMA( org, vr_rl_shell_z.value, rl.lb[2], org );

		for( i = 0; i < 3; i++ )
		{
			VectorScale( rl.lb[0], m[i][0], a );
			VectorMA( a, m[i][1], rl.lb[1], a );
			VectorMA( a, m[i][2], rl.lb[2], a );
			VectorCopy( a, axes[i] );
		}
	}
}

static void RL_HeldToPouch( void )
{
	if( !rl_held.it.unlimited && rl_held.it.rounds > 0 )
		RL_Give( rl_held.it.kind, rl_held.it.rounds );

	RL_Sound( RLE_MAGGRAB );
	RL_Haptic( RLH_LEFT, 1000.0f );
	rl_held.valid = false;
}

static void RL_HeldDrop( void )
{
	vec3_t org, axes[3];

	RL_HeldPos( org, axes );

	if( rl_held.railed )
		VectorCopy( rl_held.rail_pos, org );

	VR_ItemSpawn( &rl_held.it, org, rl.lvel, (const vec3_t *)axes );
	rl_held.valid = false;
}

// the trigger let go: into the pouch at your hip, or to the floor
// only what is full goes back: a magazine with every round in it, or a live round. anything else falls
static qboolean RL_HeldIsFull( void )
{
	return rl_held.it.type == VRI_ROUND || rl_held.it.rounds >= RL_CapOf( rl_held.it.weapon );
}

static void RL_HeldRelease( int buttons, const vec3_t lpos, const vec3_t pouch )
{
	if( !rl_held.valid || rl_held.preview || ( buttons & ( 1 << RLB_LTRIGGER )))
		return;

	if( RL_AtPouch( lpos ) && RL_HeldIsFull( ))
		RL_HeldToPouch();
	else RL_HeldDrop();
}

// something lying on the floor (or still in the air) is picked up
static qboolean RL_GrabItem( const vec3_t lpos )
{
	vr_item_t it;

	if( !VR_ItemTake( VR_ItemNear( lpos ), &it ))
		return false;

	RL_HeldTake( &it );
	return true;
}

// a new magazine / round from the pouch at your hip
static void RL_GrabPouch( const vec3_t lpos, const vec3_t pouch )
{
	int reserve = RL_Reserve(), rounds;
	vr_item_t it;

	if( !rl.def || !( RL_MagGun() || RL_HandLoaded()) || !RL_AtPouch( lpos ) )
		return;

	if( reserve <= 0 && !rl.def->unlimited )
	{
		RL_NoAmmoFeedback();
		return;
	}

	if( RL_MagGun( ))
	{
		rounds = RL_MagCap();

		if( !rl.def->unlimited )
			rounds = Q_min( rounds, reserve );

		RL_MakeMag( &it, rounds );
	}
	else
	{
		RL_MakeRound( &it );
		rounds = 1;
	}

	if( !rl.def->unlimited )
		RL_Give( it.kind, -rounds );

	RL_HeldTake( &it );
}

/*
The mouth of where a thing goes. seated = where it ends up, axis = the way it comes out, depth = how far it is in. Near the mouth it
is taken onto that line and slides in and out with your hand. Returns how far out it is (0 = seated, 1 = at the mouth), or -1 when it
is not in the mouth.
*/
// how a round lies while it goes in: the gun's axes, turned by this gun's insert pitch / yaw / roll. The controller has no say
static void RL_TurnAxes( const float *ang, const vec3_t gun[3], vec3_t out[3] )
{
	float p = DEG2RAD( ang[0] ), y = DEG2RAD( ang[1] ), r = DEG2RAD( ang[2] );
	float cp = cos( p ), sp = sin( p ), cy = cos( y ), sy = sin( y ), cr = cos( r ), sr = sin( r );
	const float m[3][3] =
	{
		{ cy * cp, sy * cp, -sp },
		{ cy * sp * sr - sy * cr, sy * sp * sr + cy * cr, cp * sr },
		{ cy * sp * cr + sy * sr, sy * sp * cr - cy * sr, cp * cr },
	};
	vec3_t res[3];

	for( int i = 0; i < 3; i++ )
	{
		for( int k = 0; k < 3; k++ )
			res[i][k] = m[i][0] * gun[0][k] + m[i][1] * gun[1][k] + m[i][2] * gun[2][k];
	}

	memcpy( out, res, sizeof( res ));
}

static void RL_InsertAxes( const vec3_t gun[3], vec3_t out[3] )
{
	RL_TurnAxes( rl.ins, gun, out );
}

static float RL_Rail( const vec3_t obj, const vec3_t seated, const vec3_t axis, float depth, float width, const vec3_t axes[3] )
{
	vec3_t d, side;
	float t, lat, s;
	int i, step;

	if( rl_held.preview )
		return -1.0f;	// the round shown for adjusting the hand can not be loaded

	VectorSubtract( obj, seated, d );
	t = DotProduct( d, axis );
	VectorMA( d, -t, axis, side );
	lat = VectorLength( side );

	// one just pulled out has to leave before it can go back in
	if( rl_held.must_leave )
	{
		if( t > depth * 1.2f || lat > width * 1.6f )
			rl_held.must_leave = false;

		return -1.0f;
	}

	if( !rl_held.railed )
	{
		if( lat > width || t > depth * 1.35f || t < -depth )
			return -1.0f;

		rl_held.railed = true;
		rl_held.since = gp_cl->time;
		rl_held.step = -1;
		RL_Haptic( RLH_LEFT, 700.0f );
	}
	else if( lat > width * 1.8f || t > depth * 1.7f )
	{
		rl_held.railed = false;
		return -1.0f;
	}

	s = bound( 0.0f, t / depth, 1.2f );
	rl_held.s = s;
	VectorMA( seated, s * depth, axis, rl_held.rail_pos );

	for( i = 0; i < 3; i++ )
		VectorCopy( axes[i], rl_held.rail_axes[i] );

	if( rl_held.it.type == VRI_ROUND )
		RL_InsertAxes( axes, rl_held.rail_axes );

	VectorSubtract( rl_held.rail_pos, obj, rl_held.delta );

	// a light tick for every third of the way
	step = (int)( s * 3.0f );

	if( rl_held.step >= 0 && step != rl_held.step )
		RL_Haptic( RLH_BOTH, 600.0f );

	rl_held.step = step;
	return s;
}

// a thing on the rail goes home when pushed all the way, or let go more than half way in
static qboolean RL_RailDone( float s, int buttons )
{
	return s >= 0.0f && ( s <= 0.12f || ( s < 0.55f && !( buttons & ( 1 << RLB_LTRIGGER ))));
}

// ---------------------------------------------------------------------------------------------
// one frame of a gun with magazines
// ---------------------------------------------------------------------------------------------
static void RL_MagTick( int buttons, int pressed, const vec3_t lpos, const vec3_t pouch, int *mask, qboolean *noswing )
{
	qboolean trigger = ( buttons & ( 1 << RLB_LTRIGGER )) != 0;
	qboolean usable = rl.def->rule != RULE_NONE && rl.zone_have[RLZ_BOLT];
	vec3_t well, axis, bolt, obj, rel, axes[3], local, grab, off;
	float depth, travel = RL_Travel(), dt;
	int clip = RL_TrueClip();

	dt = bound( 0.001f, (float)( gp_cl->time - rl.sg_last_time ), 0.05f );
	rl.sg_last_time = gp_cl->time;

	if( !ws->seen )
	{
		ws->seen = true;
		ws->empty_chamber = ( clip == 0 );
	}

	// more in it than the chamber while the magazine is out: something else loaded it (a save was loaded)
	if( ws->mag_out && clip > 1 )
		ws->mag_out = ws->empty_chamber = ws->slide_back = false;

	// the last round was fired
	if( clip == 0 && ws->stale && rl.shot_serial != ws->stale_shot )
		ws->stale = false;

	if( clip == 0 && !ws->empty_chamber )
	{
		ws->empty_chamber = true;

		if( rl.def->rule == RULE_LOCKED && !ws->mag_out && rl.state == RL_READY )
			ws->slide_back = true;
	}

	RL_Well( well, axis, &depth );
	RL_GunAxes( axes );
	RL_Place( RLP_BOLT, rl.zone[RLZ_BOLT], bolt );
	RL_Place( RLP_MAG, well, grab );	// where you take hold of the well: moved by your offset
	VectorSubtract( grab, well, off );

	// the hand, seen from the gun (forward, up): what counts for pulling is how it moves against the gun
	VectorSubtract( lpos, rl.gun_org, rel );
	local[0] = DotProduct( rel, rl.gun_fwd );
	local[1] = DotProduct( rel, rl.gun_up );

	VR_ItemSlideFrame( well, axis );

	// ---- B: the magazine out, or a locked slide home once a magazine is in ----
	if( pressed & ( 1 << RLB_B ))
	{
		qboolean pistol = !Q_stricmp( rl.def->model, "v_glock" ) || !Q_stricmp( rl.def->model, "v_vp70" ) || !Q_stricmp( rl.def->model, "v_p345" );

		// a locked slide with rounds in the gun can only mean that a new magazine has just gone in
		if( pistol && ws->slide_back && !ws->mag_out && clip > 0 && rl.state == RL_READY )
		{
			RL_BoltHome();
		}
		else if( !ws->mag_out && rl.state != RL_PULL )
		{
			vr_item_t it;

			RL_TakeMagOut( &it );
			VR_ItemStartSlide( VR_ItemSpawn( &it, well, rl.gvel, (const vec3_t *)axes ), well, axis, depth );
			RL_Sound( RLE_EJECT );
			RL_Haptic( RLH_RIGHT, 1500.0f );
		}
	}

	switch( rl.state )
	{
	case RL_READY:
		// the MP5's locked handle: a slap from above sends it home
		if( ws->slide_back && RL_IsMP5() && rl.zone_have[RLZ_BOLT] && RL_Dist( lpos, bolt ) < Q_max( 7.0f, RL_Radius( RLP_BOLT, 7.0f )))
		{
			vec3_t v;

			VectorSubtract( rl.lvel, rl.gvel, v );

			if( DotProduct( v, rl.gun_up ) < -1.3f * vr_rl_slap_speed.value )
			{
				RL_BoltHome();
				break;
			}
		}

		if( !( pressed & ( 1 << RLB_LTRIGGER )) || rl_held.valid || rl.twohand )
			break;

		if( RL_GrabItem( lpos ))
			break;

		{
			float dm = !ws->mag_out ? RL_Dist( lpos, grab ) : 9999.0f;
			float db = usable ? RL_Dist( lpos, bolt ) : 9999.0f;

			if( dm < RL_Radius( RLP_MAG, vr_rl_mag_radius.value ) && dm <= db )
			{
				vec3_t d;

				// taking hold of the magazine in the gun
				VectorSubtract( lpos, well, d );
				rl.pull_t0 = DotProduct( d, axis );
				rl.pull_s = 0.0f;
				RL_Haptic( RLH_LEFT, 800.0f );
				RL_SetState( RL_PULL );
			}
			else if( db < RL_Radius( RLP_BOLT, vr_rl_bolt_radius.value ))
			{
				rl.bolt_start = ws->slide_back ? travel : 0.0f;
				rl.bolt_back_seen = ws->slide_back;
				rl.bolt_was_locked = ws->slide_back;
				rl.grab_local[0] = local[0];
				rl.grab_local[1] = local[1];
				RL_Haptic( RLH_LEFT, 800.0f );
				RL_SetState( RL_BOLT );
			}
			else RL_GrabPouch( lpos, pouch );
		}
		break;

	case RL_PULL:
	{
		vec3_t d;
		float s;
		int step;

		// the magazine slides out of the well as far as your hand takes it, and back in
		VectorSubtract( lpos, well, d );
		s = bound( 0.0f, ( DotProduct( d, axis ) - rl.pull_t0 ) / depth, 1.2f );
		step = (int)( s * 3.0f );

		if( step != (int)( rl.pull_s * 3.0f ))
			RL_Haptic( RLH_BOTH, 600.0f );

		rl.pull_s = s;

		if( s >= 1.0f )
		{
			vr_item_t it;

			RL_TakeMagOut( &it );
			RL_HeldTake( &it );
			rl_held.must_leave = true;
			RL_Sound( RLE_EJECT );
			RL_Haptic( RLH_BOTH, 1600.0f );
			RL_SetState( RL_READY );
		}
		else if( !trigger )
		{
			// let go: less than half way it drops back into place, further out it falls
			if( s >= 0.5f )
			{
				vr_item_t it;
				vec3_t at;

				RL_TakeMagOut( &it );
				VectorMA( well, s * depth, axis, at );
				VR_ItemSpawn( &it, at, rl.gvel, (const vec3_t *)axes );
				RL_Sound( RLE_EJECT );
			}

			RL_SetState( RL_READY );
		}
		break;
	}

	case RL_BOLT:
	{
		float back = -( local[0] - rl.grab_local[0] ) / Q_max( 0.1f, rl.gun_scale );
		float up = local[1] - rl.grab_local[1];

		rl.bolt_grab_off = bound( 0.0f, rl.bolt_start + back, travel );

		// the MP5's handle in its notch: it stays there, in your hand or not, until you move it down out of the notch
		if( RL_IsMP5() && ws->slide_back )
		{
			rl.bolt_grab_off = travel;

			if( up < -0.7f * vr_rl_mp5_notch.value )
			{
				ws->slide_back = false;
				rl.bolt_was_locked = false;
				rl.bolt_back_seen = true;
				rl.bolt_start = travel;		// the pull goes on from here
				rl.grab_local[0] = local[0];
				rl.grab_local[1] = local[1];
				RL_Haptic( RLH_BOTH, 1000.0f );
			}
			else if( !trigger || rl.twohand )
				RL_SetState( RL_READY );	// let go: it stays locked

			break;
		}

		// pulled all the way back and forward again, as often as you like: every stroke counts
		if( !rl.bolt_back_seen && rl.bolt_grab_off >= travel * 0.85f )
		{
			rl.bolt_back_seen = true;
			ws->slide_back = false;
			RL_BoltRear();
		}
		else if( rl.bolt_back_seen && rl.bolt_grab_off <= travel * 0.35f )
		{
			rl.bolt_back_seen = false;
			rl.bolt_was_locked = false;
			RL_BoltHome();
		}

		// the MP5: all the way back, then up, and the handle catches in its notch
		if( RL_IsMP5() && rl.bolt_back_seen && rl.bolt_grab_off >= travel * 0.85f && up > vr_rl_mp5_notch.value )
		{
			ws->slide_back = true;
			RL_Sound( RLE_BOLTBACK );
			RL_Haptic( RLH_BOTH, 1400.0f );
			rl.grab_local[1] = local[1];	// moving down is measured from here
			rl.bolt_grab_off = travel;
			break;
		}

		if( !trigger || rl.twohand )
		{
			// let go from the back (or a locked slide): the spring takes it home. a part of the way was only a look (press check)
			if( rl.bolt_back_seen || rl.bolt_was_locked )
				RL_BoltHome();

			RL_SetState( RL_READY );
		}
		break;
	}

	default:
		RL_SetState( RL_READY );
		break;
	}

	// ---- a magazine in the left hand, at the gun ----
	if( RL_HeldIs( VRI_MAG ) && rl.state == RL_READY )
	{
		RL_HeldMagPos( lpos, obj );
		VectorSubtract( obj, off, obj );	// your offset moves where the well takes it, not where it sits

		if( !ws->mag_out )
		{
			// the Famas, the G43 and the locked MP5: strike the magazine in the gun with the one in your hand, and it flies out
			qboolean flick = !Q_stricmp( rl.def->model, "v_famas" ) || !Q_stricmp( rl.def->model, "v_g43" ) || ( RL_IsMP5() && ws->slide_back );
			vec3_t v, mouth;

			rl_held.railed = false;
			VectorSubtract( rl.lvel, rl.gvel, v );
			VectorMA( well, depth * 0.6f, axis, mouth );

			if( flick && (( RL_Dist( obj, mouth ) < 7.0f && VectorLength( v ) > vr_rl_flick_speed.value )
				|| ( rl.gun_spin > vr_rl_flick_turn.value && RL_Dist( lpos, grab ) < 20.0f )))
			{
				vr_item_t it;
				vec3_t at, vel;

				RL_TakeMagOut( &it );
				VectorMA( well, depth, axis, at );
				VectorMA( rl.gvel, 0.6f, v, vel );
				VectorMA( vel, 45.0f, rl.gun_left, vel );
				VR_ItemSpawn( &it, at, vel, (const vec3_t *)axes );
				rl.insert_after = gp_cl->time + 0.35;	// the strike must not seat the new one in the same motion
				RL_Sound( RLE_EJECT );
				RL_Haptic( RLH_BOTH, 2400.0f );
			}
		}
		else if( RL_IsMP5() && vr_rl_mp5_lock.value && !ws->slide_back )
		{
			// the MP5 takes a magazine with its handle locked back
			rl_held.railed = false;

			if( RL_Dist( obj, well ) < 5.0f && gp_cl->time > rl.noammo_next )
			{
				rl.noammo_next = gp_cl->time + 0.8;
				RL_PlayFile( "inventory/inventory_no.wav" );
				RL_Haptic( RLH_LEFT, 500.0f );
			}
		}
		else if( gp_cl->time < rl.insert_after && gp_cl->time > rl.insert_after - 1.0 )
			rl_held.railed = false;
		else if( vr_rl_rail.value )
		{
			float s = RL_Rail( obj, well, axis, depth, RL_Radius( RLP_MAG, vr_rl_mag_radius.value ) / Q_max( 1.0f, vr_rl_mag_radius.value ) * vr_rl_rail_width.value, (const vec3_t *)axes );

			if( RL_RailDone( s, buttons ))
			{
				RL_PutMagIn( rl_held.it.rounds );
				rl_held.valid = false;
			}
		}
		else if( RL_Dist( obj, well ) < RL_Radius( RLP_MAG, vr_rl_mag_radius.value ) * 0.6f )
		{
			RL_PutMagIn( rl_held.it.rounds );
			rl_held.valid = false;
		}
	}

	// ---- where the slide / bolt is, for the eye ----
	if( rl.state == RL_BOLT )
		rl.bolt_off = rl.bolt_grab_off;
	else
	{
		float to = ws->slide_back ? travel : 0.0f;

		rl.bolt_off += ( to - rl.bolt_off ) * Q_min( 1.0f, dt * 45.0f );

		if( fabs( to - rl.bolt_off ) < 0.01f )
			rl.bolt_off = to;
	}

	rl.bolt_rot = ( ws->slide_back && RL_IsMP5( )) ? -vr_rl_mp5_rot.value : 0.0f;
	rl.bolt_lift = ( ws->slide_back && RL_IsMP5( )) ? 0.95f : 0.0f;

	// ---- what the game must not see ----
	*mask |= 1 << RLB_B;

	// nothing in the chamber, the slide held back, or a hand working the gun: no shot
	if( ws->empty_chamber || ws->slide_back || rl.state != RL_READY )
		*mask |= 1 << RLB_RTRIGGER;

	if( rl_held.valid || rl.state != RL_READY )
	{
		*mask |= 1 << RLB_LTRIGGER;
		*noswing = true;
	}

	RL_SetHold( RL_TrueClip() == 0 || ws->empty_chamber || ws->slide_back || rl.state == RL_BOLT );

	if( vr_rl_debug.value && gp_cl->time > rl.dbg_next )
	{
		rl.dbg_next = gp_cl->time + 0.5;
		gEngfuncs.Con_Printf( "VR reload: %s | clip %d carried %d | mag %s, chamber %s%s | hand to well %.1f, bolt %.1f, at pouch %.0f | mag depth %.1f\n",
			rl_state_names[rl.state], RL_TrueClip(), RL_Reserve(), ws->mag_out ? "out" : "in", ws->empty_chamber ? "empty" : "loaded",
			ws->slide_back ? ", held back" : "", RL_Dist( lpos, well ), RL_Dist( lpos, bolt ), (float)RL_AtPouch( lpos ), depth );
	}
}

static void RL_GripPoint( vec3_t out );

qboolean VR_ReloadForeEnd( vec3_t at )
{
	if( !rl.def )
		return false;

	RL_GripPoint( at );
	return true;
}

static void RL_GripPoint( vec3_t out )
{
	vec3_t org, ang, a, fwd, right, up;

	if( VR_GetViewModelPose( org, ang ))
	{
		a[PITCH] = -ang[PITCH];
		a[YAW] = ang[YAW];
		a[ROLL] = ang[ROLL];
		AngleVectors( a, fwd, right, up );

		VectorMA( org, vr_rl_grip_x.value, fwd, out );
		VectorMA( out, -vr_rl_grip_y.value, right, out );
		VectorMA( out, vr_rl_grip_z.value, up, out );
		return;
	}

	VectorMA( rl.gun_org, vr_rl_grip_x.value, rl.gun_fwd, out );
	VectorMA( out, vr_rl_grip_y.value, rl.gun_left, out );
	VectorMA( out, vr_rl_grip_z.value, rl.gun_up, out );
}

static void RL_SetNoGame( qboolean on )
{
	static int sent = -1;

	if( (int)on == sent )
		return;

	sent = on;
	gEngfuncs.Cvar_SetValue( "vr_in_nogame", on ? 1.0f : 0.0f );
}

static void RL_SetHold( qboolean on )
{
	if( (int)on == rl.hold_sent )
		return;

	rl.hold_sent = on;
	gEngfuncs.Cvar_SetValue( "vr_in_hold", on ? 1.0f : 0.0f );
}

// ---------------------------------------------------------------------------------------------
// the shotgun
//
// The pump: with the left hand gripping the gun, hold the left trigger and move the hand along the gun, back and forward. It works
// wherever your hand is, whenever. A shot has to be followed by the pump back and forward, also the last one. Shells go in whenever
// the gun is not full: take one from your hip with the left trigger, bring it to the loading gate under the gun. When the gun was
// empty (the pump was worked on nothing), it needs one more pump once there are shells in.
// ---------------------------------------------------------------------------------------------
static int RL_Reserve( void )
{
	static cvar_t *cv;

	if( !cv )
		cv = gEngfuncs.pfnGetCvarPointer( "vr_in_reserve" );

	return cv ? (int)cv->value : -1;
}

// where the shells go in: under the gun, a little behind the grip of the left hand
static void RL_ShellGate( const vec3_t grip_pt, vec3_t out )
{
	VectorMA( grip_pt, -vr_rl_sg_gate_back.value, rl.gun_fwd, out );
	VectorMA( out, vr_rl_sg_gate_up.value, rl.gun_up, out );
	VectorMA( out, vr_rl_sg_gate_side.value, rl.gun_left, out );
}

static void RL_PumpDone( void )
{
	RL_Sound( RLE_BOLTFWD );
	RL_Haptic( RLH_BOTH, 1500.0f );

	rl.sg_unpumped = false;
	rl.sg_unchambered = ( RL_TrueClip() <= 0 );
	ws->sg_open = false;

	if( !rl.sg_unchambered )
		RL_Ready();

	if( vr_rl_debug.value )
		gEngfuncs.Con_Printf( "VR reload: the pump was worked (%s)\n", rl.sg_unchambered ? "nothing to chamber, shells needed" : "ready to shoot" );
}

static void RL_ShotgunTick( int buttons, int pressed, const vec3_t lpos, const vec3_t pouch, const vec3_t grip_pt, int *mask, qboolean *noswing )
{
	int clip = RL_TrueClip(), reserve = RL_Reserve(), maxclip = rl.def->shells;
	qboolean trigger = ( buttons & ( 1 << RLB_LTRIGGER )) != 0;
	qboolean can_load = clip >= 0 && clip < maxclip;
	float pull = Q_max( 1.0f, vr_rl_sg_pull.value ), dt = (float)( gp_cl->time - rl.sg_last_time );
	float target = 0.0f;
	vec3_t gate;

	rl.sg_last_time = gp_cl->time;

	if( dt <= 0.0f || dt > 0.2f )
		dt = 0.011f;

	// a gun taken out of the holster that has no round in it has nothing in the chamber
	if( !rl.sg_init )
	{
		rl.sg_init = true;
		rl.sg_unpumped = ws->seen && ws->sg_unpumped;
		rl.sg_unchambered = ws->seen ? ws->sg_unchambered : ( clip == 0 );
		rl.sg_pump_off = ws->sg_open ? RL_Travel() : 0.0f;
		ws->seen = true;
		rl.sg_shot_seen = rl.shot_serial;
		rl.sg_pumping = false;
		rl.sg_holding = false;
		rl.sg_pump_off = 0.0f;
		rl.sg_phase = 0;
	}

	// a shot was fired
	if( rl.shot_serial != rl.sg_shot_seen )
	{
		rl.sg_shot_seen = rl.shot_serial;
		rl.sg_unpumped = true;
		rl.sg_pumping = false;
		rl.sg_phase = 0;
	}

	// ---- the pump ----
	if( !rl.sg_pumping )
	{
		if( rl.twohand && !rl_held.valid && ( pressed & ( 1 << RLB_LTRIGGER )))
		{
			rl.sg_pumping = true;
			rl.sg_phase = 0;
			rl.sg_p0 = RL_AlongGun( lpos, rl.gun_fwd );

			// the pump was left back: it goes forward from there
			if( ws->sg_open )
			{
				rl.sg_phase = 1;
				rl.sg_p0 += pull;
				ws->sg_open = false;
			}
			RL_Haptic( RLH_LEFT, 800.0f );
		}
	}
	else if( !rl.twohand || !trigger )
	{
		// let go. A pump that was pulled back and a hand that is back near where it started was the forward stroke too (the trigger is easy to
		// lose on the way); otherwise the pump springs back and nothing counts
		if( rl.sg_phase == 1 && rl.twohand && bound( 0.0f, ( rl.sg_p0 - RL_AlongGun( lpos, rl.gun_fwd )) / pull, 1.0f ) <= 0.55f )
		{
			rl.sg_phase = 0;
			RL_PumpDone();
		}
		else if( rl.sg_phase == 1 && clip == 0 )
		{
			// empty and left back: the port is open, a shell can be dropped straight into it
			ws->sg_open = true;
		}

		rl.sg_pumping = false;
		rl.sg_phase = 0;
	}

	if( rl.sg_pumping )
	{
		float d = rl.sg_p0 - RL_AlongGun( lpos, rl.gun_fwd );	// toward you = back
		float t = bound( 0.0f, d / pull, 1.0f );

		target = t * RL_Travel();

		if( rl.sg_phase == 0 && t >= 0.8f )
		{
			rl.sg_phase = 1;
			RL_Sound( RLE_BOLTBACK );
			RL_Haptic( RLH_BOTH, 1200.0f );

			if( rl.sg_unpumped )
			{
				RL_EjectRound();	// the empty case
				rl.sg_unpumped = false;
				rl.sg_unchambered = true;
			}
			// the pump was not needed: it throws the shell in the chamber out, and it can be picked up again
			else if( !rl.sg_unchambered && clip > 0 && vr_rl_sg_eject.value )
			{
				RL_EjectLive();
				RL_ClipAdd( -1 );
				rl.sg_unchambered = true;

				if( vr_rl_debug.value )
					gEngfuncs.Con_Printf( "VR reload: the pump threw a shell out (%d -> %d)\n", clip, clip - 1 );
			}
		}
		else if( rl.sg_phase == 1 && t <= 0.45f )
		{
			rl.sg_phase = 0;
			RL_PumpDone();
		}

		// follow the hand closely, so the pump feels glued to it
		rl.sg_pump_off += ( target - rl.sg_pump_off ) * Q_min( 1.0f, dt * 40.0f );
	}
	else
	{
		rl.sg_pump_off = ws->sg_open ? RL_Travel() : Q_max( 0.0f, rl.sg_pump_off - dt * 40.0f );
	}

	rl.bolt_off = rl.sg_pump_off;

	// ---- the shells ----
	RL_ShellGate( grip_pt, gate );
	RL_Place( RLP_GATE, gate, gate );

	if(( pressed & ( 1 << RLB_LTRIGGER )) && !rl_held.valid && !rl.twohand && !rl.sg_pumping && !RL_GrabItem( lpos ))
		RL_GrabPouch( lpos, pouch );

	if( RL_HeldIs( VRI_ROUND ) && !rl.twohand )
	{
		qboolean port = ws->sg_open && clip == 0;
		vec3_t obj, seated, axis, axes[3], hax[3];
		float s = -1.0f, width = 4.0f;

		RL_HeldPos( obj, hax );
		RL_GunAxes( axes );

		if( port )
		{
			// straight into the open port from the side
			VectorMA( grip_pt, vr_rl_sg_port_x.value, rl.gun_fwd, seated );
			VectorMA( seated, vr_rl_sg_port_y.value * 0.4f, rl.gun_left, seated );
			VectorMA( seated, vr_rl_sg_port_z.value, rl.gun_up, seated );
			RL_Place( RLP_PORT, seated, seated );
			VectorScale( rl.gun_left, -0.92f, axis );
			VectorMA( axis, 0.4f, rl.gun_up, axis );
		}
		else
		{
			// into the loading gate underneath, pushed forward and up
			VectorMA( gate, 1.0f, rl.gun_fwd, seated );
			VectorScale( rl.gun_fwd, -0.7f, axis );
			VectorMA( axis, -0.71f, rl.gun_up, axis );
		}

		if( can_load && vr_rl_rail.value )
			s = RL_Rail( obj, seated, axis, 3.0f, width, (const vec3_t *)axes );
		else rl_held.railed = false;

		if( can_load && ( RL_RailDone( s, buttons ) || ( !vr_rl_rail.value && RL_Dist( lpos, port ? seated : gate ) < vr_rl_sg_gate_radius.value )))
		{
			RL_ClipAdd( 1 );
			RL_Sound( RLE_INSERT );
			RL_Haptic( RLH_BOTH, 1800.0f );
			rl_held.valid = false;
		}
	}
	else if( rl_held.valid )
		rl_held.railed = false;

	// ---- what the game must not see ----
	*mask |= 1 << RLB_B;	// no reload button: the gun is loaded by hand

	ws->sg_unpumped = rl.sg_unpumped;
	ws->sg_unchambered = rl.sg_unchambered;
	clip = RL_TrueClip();

	// and it must not start its own reload when it runs empty (the reload animation after the last shot)
	RL_SetHold( rl.sg_unpumped || rl.sg_unchambered || ws->sg_open || clip == 0 );

	if( rl.sg_unpumped || rl.sg_unchambered || ws->sg_open )
		*mask |= 1 << RLB_RTRIGGER;	// it can not shoot until the pump was worked

	if( rl.sg_pumping || rl_held.valid )
	{
		*mask |= 1 << RLB_LTRIGGER;
		*noswing = true;
	}

	if( vr_rl_debug.value && gp_cl->time > rl.dbg_next )
	{
		rl.dbg_next = gp_cl->time + 0.5;
		gEngfuncs.Con_Printf( "VR shotgun: clip %d, carried %d | %s%s%s | pump %.1f | hand to loading gate %.1f, to pouch %.1f\n", clip, reserve,
			rl.sg_unpumped ? "needs the pump" : ( rl.sg_unchambered ? "needs shells and a pump" : "ready" ),
			rl.sg_pumping ? ", pumping" : "", rl.sg_holding ? ", holding a shell" : "", rl.sg_pump_off, RL_Dist( lpos, gate ), RL_Dist( lpos, pouch ));
	}
}

// ---------------------------------------------------------------------------------------------
// the revolver
//
// B opens the cylinder. With the cylinder open, tilt the gun muzzle up: every cartridge falls out, spent or live (a reload is a full reload, the
// rounds that were still in it are lost). Until then all of them stay in it, also the ones you shot. Then put in as many rounds as you carry (as many as fit): take one from your hip with the left trigger and
// bring it to the cylinder. B closes the cylinder (once it is full, or you have no more rounds). Only then it can shoot.
// ---------------------------------------------------------------------------------------------
static void RL_RevolverTick( int buttons, int pressed, const vec3_t lpos, const vec3_t pouch, int *mask, qboolean *noswing )
{
	int clip = RL_TrueClip(), maxclip = rl.def->cyl;
	float tilt = rl.gun_fwd[2], tilt_need = sin( DEG2RAD( bound( 5.0f, vr_rl_rv_tilt.value, 85.0f )));
	float dt = (float)( gp_cl->time - rl.sg_last_time ), open = bound( 20.0f, vr_rl_rv_angle.value, 110.0f );
	float right_speed;
	qboolean can_load, close_it;
	vec3_t gate, v, hand_v;

	rl.sg_last_time = gp_cl->time;

	if( dt <= 0.0f || dt > 0.2f )
		dt = 0.011f;

	// there can't be more rounds in the gun than cartridges in the cylinder (a loaded save). shooting never takes a cartridge
	// away: the spent case stays in its chamber
	if( !rl.rv_open && clip >= 0 && clip > maxclip - ws->rv_gone )
		ws->rv_gone = Q_max( 0, maxclip - clip );

	// how fast the gun moves to the right (without the head's own motion, so walking does not count)
	{
		vec3_t head, rel, dd;
		float hy;

		VR_GetHeadGame( head, &hy );
		VectorSubtract( rl.gun_org, head, rel );

		if( rl.rv_rel_valid )
		{
			VectorSubtract( rel, rl.rv_rel, dd );

			if( DotProduct( dd, dd ) < 20.0f * 20.0f )
				rl.rv_swing = rl.rv_swing * 0.5f + ( -DotProduct( dd, rl.gun_left ) / dt ) * 0.5f;
		}

		VectorCopy( rel, rl.rv_rel );
		rl.rv_rel_valid = true;
	}

	right_speed = rl.rv_swing;
	VectorSubtract( rl.lvel, rl.gvel, hand_v );

	// where the cylinder is (its bones, as drawn)
	if( rl.zone_have[RLZ_BOLT] )
		VectorCopy( rl.zone[RLZ_BOLT], gate );
	else VectorCopy( rl.gun_org, gate );

	// a hand that brought a round to the cylinder has to leave it before it can push or brush the cylinder
	if( rl_held.valid )
	{
		rl.rv_hand_busy = true;
		rl.rv_busy_until = gp_cl->time + 0.8;
	}
	else if( gp_cl->time > rl.rv_busy_until && RL_Dist( lpos, gate ) > 9.0f )
		rl.rv_hand_busy = false;

	// B: the cylinder out. B, a jolt to the right, or a push with the left hand: the cylinder in
	close_it = false;

	if(( pressed & ( 1 << RLB_B )) && !rl.rv_open )
	{
		rl.rv_open = true;
		rl.rv_emptied = false;
		rl.rv_swing_ok = gp_cl->time + 0.5;
		RL_Sound( RLE_EJECT );
		RL_Haptic( RLH_RIGHT, 1500.0f );
	}
	else if( rl.rv_open )
	{
		if( pressed & ( 1 << RLB_B ))
			close_it = true;
		else if( right_speed > 1.2f * vr_rl_rv_swing.value && gp_cl->time > rl.rv_swing_ok && !( rl_held.valid && rl_held.railed ))
			close_it = true;
		else if( !rl_held.valid && !rl.rv_hand_busy && gp_cl->time > rl.rv_swing_ok && RL_Dist( lpos, gate ) < 4.5f && -DotProduct( hand_v, rl.gun_left ) > 22.0f )
			close_it = true;	// the palm pushing it home from the left

		if( close_it && vr_rl_rv_must_fill.value && ( !rl.rv_emptied || ( clip < maxclip && RL_Reserve() != 0 )))
		{
			close_it = false;
			RL_Haptic( RLH_RIGHT, 600.0f );
		}

		if( close_it )
		{
			rl.rv_open = false;
			rl.rv_vel = -open * 9.0f;	// it goes in with some force
		}
	}

	// tilting the gun with the cylinder open: every cartridge falls out. live ones can be picked up again
	if( rl.rv_open && !rl.rv_emptied && tilt > tilt_need && rl.rv_ang > open * 0.5f )
	{
		int live = Q_max( 0, clip ), k;
		vec3_t at, vel, axes[3];
		vr_item_t it;

		rl.rv_emptied = true;
		RL_DropRounds( maxclip - ws->rv_gone - live );	// the spent cases
		RL_GunAxes( axes );
		VectorMA( gate, -1.5f, rl.gun_fwd, at );

		for( k = 0; k < live; k++ )
		{
			RL_MakeRound( &it );

			for( int j = 0; j < 3; j++ )
			{
				vel[j] = -rl.gun_fwd[j] * gEngfuncs.COM_RandomFloat( 15.0f, 30.0f ) + gEngfuncs.COM_RandomFloat( -12.0f, 12.0f );
				v[j] = at[j] + gEngfuncs.COM_RandomFloat( -0.5f, 0.5f );
			}

			VR_ItemSpawn( &it, v, vel, (const vec3_t *)axes );
		}

		ws->rv_gone = maxclip;
		RL_ClipSet( 0 );
		clip = 0;
		RL_Sound( RLE_MAGDROP );
		RL_Haptic( RLH_RIGHT, 2500.0f );
	}

	// (any chamber without a cartridge can be filled, whether the rest was tipped out or not)
	can_load = rl.rv_open && ws->rv_gone > 0 && rl.rv_ang > open * 0.5f && clip >= 0 && clip < maxclip;

	// ---- the rounds ----
	VectorMA( gate, vr_rl_rv_gate_x.value, rl.gun_fwd, gate );
	VectorMA( gate, vr_rl_rv_gate_y.value, rl.gun_left, gate );
	VectorMA( gate, vr_rl_rv_gate_z.value, rl.gun_up, gate );
	RL_Place( RLP_GATE, gate, gate );

	if(( pressed & ( 1 << RLB_LTRIGGER )) && !rl_held.valid && !rl.twohand && !RL_GrabItem( lpos ))
		RL_GrabPouch( lpos, pouch );

	if( RL_HeldIs( VRI_ROUND ))
	{
		vec3_t obj, seated, axis, axes[3], hax[3];
		float s = -1.0f;

		RL_HeldPos( obj, hax );
		RL_GunAxes( axes );
		VectorMA( gate, 1.0f, rl.gun_fwd, seated );
		VectorScale( rl.gun_fwd, -1.0f, axis );

		if( can_load && vr_rl_rail.value )
			s = RL_Rail( obj, seated, axis, 3.0f, 3.5f, (const vec3_t *)axes );
		else rl_held.railed = false;

		if( can_load && ( RL_RailDone( s, buttons ) || ( !vr_rl_rail.value && RL_Dist( lpos, gate ) < vr_rl_rv_gate_radius.value )))
		{
			RL_ClipAdd( 1 );
			RL_Sound( RLE_INSERT );
			RL_Haptic( RLH_BOTH, 1800.0f );
			rl_held.valid = false;
			ws->rv_gone = Q_max( 0, ws->rv_gone - 1 );
		}
	}
	else if( rl_held.valid )
		rl_held.railed = false;

	// ---- the crane: a hinge. open, it hangs and moves with the gun; closed by force it snaps in ----
	{
		float target = 0.0f, stiff = 420.0f, damp = 30.0f, sway = bound( 0.0f, vr_rl_rv_sway.value, 2.0f );

		if( rl.rv_open )
		{
			// gravity pulls it: more open with the gun level, towards closed with the gun rolled to the right
			float a = DEG2RAD( rl.rv_ang );
			float g = sin( a ) * rl.gun_up[2] - cos( a ) * rl.gun_left[2];

			target = open + sway * ( g * 12.0f - bound( -18.0f, right_speed * 0.45f, 34.0f ));
			target = bound( open * 0.45f, target, open * 1.18f );
			stiff = 160.0f;
			damp = 9.0f;
		}

		rl.rv_vel += (( target - rl.rv_ang ) * stiff - rl.rv_vel * damp ) * Q_min( dt, 0.02f );
		rl.rv_ang += rl.rv_vel * Q_min( dt, 0.02f );

		if( rl.rv_open )
		{
			// the stops of the crane
			if( rl.rv_ang > open * 1.2f )
			{
				rl.rv_ang = open * 1.2f;
				rl.rv_vel *= -0.3f;
			}
		}
		else if( rl.rv_ang <= 1.0f )
		{
			// home
			if( rl.rv_ang != 0.0f || rl.rv_vel != 0.0f )
			{
				RL_Sound( RLE_MAGIN );
				RL_Haptic( RLH_RIGHT, 1800.0f );

				if( clip > 0 )
					RL_Ready();
			}

			rl.rv_ang = rl.rv_vel = 0.0f;
		}
	}

	// ---- the cylinder spins on its axle when the left hand brushes over it ----
	if( rl.rv_open && !rl_held.valid && !rl.rv_hand_busy && rl.rv_ang > open * 0.4f && RL_Dist( lpos, gate ) < 4.0f && fabs( DotProduct( hand_v, rl.gun_up )) > 14.0f )
		rl.rv_spin_vel = bound( -1800.0f, -DotProduct( hand_v, rl.gun_up ) * 28.0f, 1800.0f );

	if( fabs( rl.rv_spin_vel ) > 1.0f )
	{
		int click = (int)floor( rl.rv_spin / 72.0f );

		rl.rv_spin += rl.rv_spin_vel * dt;
		rl.rv_spin_vel -= rl.rv_spin_vel * Q_min( 1.0f, dt * 1.6f );

		if( click != (int)floor( rl.rv_spin / 72.0f ))
			RL_Haptic( RLH_RIGHT, 600.0f );	// it spins in the gun: the hand that holds the gun feels it
	}
	else
	{
		// it comes to rest with a chamber in line
		float notch = floor( rl.rv_spin / 72.0f + 0.5f ) * 72.0f;

		rl.rv_spin_vel = 0.0f;
		rl.rv_spin += ( notch - rl.rv_spin ) * Q_min( 1.0f, dt * 12.0f );
	}

	if( !rl.rv_open )
	{
		rl.rv_spin = rl.rv_spin_vel = 0.0f;
	}

	// ---- what the game must not see ----
	*mask |= 1 << RLB_B;

	if( rl.rv_open || rl.rv_ang > 1.0f )
		*mask |= 1 << RLB_RTRIGGER;	// no shooting with the cylinder out

	if( rl_held.valid )
	{
		*mask |= 1 << RLB_LTRIGGER;
		*noswing = true;
	}

	// an empty revolver must not reload on its own either
	RL_SetHold( rl.rv_open || clip == 0 );

	if( vr_rl_debug.value && gp_cl->time > rl.dbg_next )
	{
		rl.dbg_next = gp_cl->time + 0.5;
		gEngfuncs.Con_Printf( "VR revolver: clip %d | %s, crane %.0f deg | muzzle up %.0f (needs %.0f) | hand to cylinder %.1f\n", clip,
			rl.rv_open ? ( rl.rv_emptied ? "open, empty" : "open" ) : "closed", rl.rv_ang,
			RAD2DEG( asin( bound( -1.0f, tilt, 1.0f ))), RAD2DEG( asin( tilt_need )), RL_Dist( lpos, gate ));
	}
}

// ---------------------------------------------------------------------------------------------
// the bolt-action rifle
//
// The bolt is worked with the left hand (not gripping the gun): hold the left trigger at the bolt handle and move the hand UP to lift
// the handle, BACK to pull the bolt, and when it is closed again, FORWARD and DOWN to lock it. Every shot has to be followed by that.
// Pulling the bolt back throws the round in the chamber out: the empty case after a shot, or a live round (one less in the rifle) when
// nothing was shot. A bolt pulled all the way back stays there when you let go. That is when the rounds go in: take one from your hip
// with the left trigger and bring it to the open action. Once you have started putting rounds in, the bolt only goes forward when the
// rifle is full, or you carry no more.
// ---------------------------------------------------------------------------------------------
// where the hand is on the rifle's bolt handle: its bone, or a place of your choosing that moves with the bolt
static void RL_RifleBoltPlace( vec3_t out )
{
	if( rl.zone_seen[RLZ_BOLT] )
	{
		VectorCopy( rl.zone[RLZ_BOLT], out );
		return;
	}

	VectorMA( rl.gun_org, vr_rl_rf_bolt_x.value, rl.gun_fwd, out );
	VectorMA( out, vr_rl_rf_bolt_y.value, rl.gun_left, out );
	VectorMA( out, vr_rl_rf_bolt_z.value, rl.gun_up, out );
	VectorMA( out, -rl.bolt_off * rl.gun_scale, rl.gun_fwd, out );
	VectorMA( out, rl.bolt_lift * rl.gun_scale, rl.gun_up, out );
}

static void RL_RifleTick( int buttons, int pressed, const vec3_t lpos, const vec3_t pouch, int *mask, qboolean *noswing )
{
	int clip = RL_TrueClip(), reserve = RL_Reserve(), maxclip = rl.def->rifle;
	qboolean trigger = ( buttons & ( 1 << RLB_LTRIGGER )) != 0, ready;
	qboolean can_load = rl.rf_open && rl.rf_lift > 0.85f && clip >= 0 && clip < maxclip;
	float pull = Q_max( 1.0f, vr_rl_rf_pull.value ), lift_dist = Q_max( 0.5f, vr_rl_rf_lift.value ), travel = RL_Travel();
	float dt = (float)( gp_cl->time - rl.sg_last_time );
	vec3_t bolt, gate, grab;

	rl.sg_last_time = gp_cl->time;

	if( dt <= 0.0f || dt > 0.2f )
		dt = 0.011f;

	if( !rl.rf_init )
	{
		rl.rf_init = true;
		rl.rf_open = rl.rf_grab = rl.rf_holding = rl.rf_unbolted = rl.rf_reloading = rl.rf_back_done = rl.rf_unlocked = false;
		rl.rf_open = ws->seen && ws->rf_open;
		rl.rf_unbolted = ws->seen && ws->rf_unbolted;
		ws->seen = true;
		rl.rf_f = rl.rf_lift = rl.rf_open ? 1.0f : 0.0f;
		rl.rf_back_done = rl.rf_open;
		rl.rf_shot_seen = rl.shot_serial;
		rl.bolt_off = rl.bolt_lift = 0.0f;
	}

	// a shot was fired: the bolt has to be worked
	if( rl.shot_serial != rl.rf_shot_seen )
	{
		rl.rf_shot_seen = rl.shot_serial;
		rl.rf_unbolted = true;
		rl.rf_grab = false;
	}

	// where the bolt handle is: the bolt of the model (its bone), or a place of your choosing
	RL_RifleBoltPlace( bolt );
	RL_Place( RLP_BOLT, bolt, grab );

	// ---- the bolt ----
	if( !rl.rf_grab )
	{
		if( !rl.twohand && !rl_held.valid && ( pressed & ( 1 << RLB_LTRIGGER )) && RL_Dist( lpos, grab ) < RL_Radius( RLP_BOLT, vr_rl_bolt_radius.value ))
		{
			rl.rf_grab = true;
			RL_Haptic( RLH_LEFT, 800.0f );
			rl.rf_p0 = RL_AlongGun( lpos, rl.gun_fwd );
			rl.rf_u0 = RL_AlongGun( lpos, rl.gun_up );
			rl.rf_f0 = rl.rf_f;
			rl.rf_l0 = rl.rf_lift;
			rl.rf_unlocked = rl.rf_lift >= 0.85f;
			rl.rf_back_done = rl.rf_open;
		}
	}
	else if( !trigger || rl.twohand )
	{
		// let go
		rl.rf_grab = false;

		// let go of an open bolt on its way forward: the rest of the stroke is done for you
		if( rl.rf_open && rl.rf_f < 0.6f && !( vr_rl_rf_must_fill.value && rl.rf_reloading && clip < maxclip && reserve != 0 ))
		{
			rl.rf_open = rl.rf_back_done = rl.rf_reloading = false;
			rl.rf_f = rl.rf_lift = 0.0f;
			RL_Sound( RLE_BOLTFWD );
			RL_Haptic( RLH_BOTH, 1600.0f );

			if( !rl.rf_unbolted && clip > 0 )
				RL_Ready();
		}
		else if( rl.rf_open )
		{
			rl.rf_f = rl.rf_lift = 1.0f;	// a bolt that was pulled all the way back stays there
		}
		else if( rl.rf_f <= 0.2f )
		{
			rl.rf_f = 0.0f;			// forward, but with the handle all the way up it is not locked yet

			// let go on its way down (or only part of the way up): it drops shut
			if( rl.rf_lift < 0.85f )
			{
				rl.rf_lift = 0.0f;

				if( clip > 0 && !rl.rf_unbolted )
					RL_Ready();
			}
		}
		else
		{
			rl.rf_f = rl.rf_lift = 0.0f;	// not pulled far enough: it falls shut
		}
	}

	if( rl.rf_grab )
	{
		float dBack = rl.rf_p0 - RL_AlongGun( lpos, rl.gun_fwd );	// toward you = back
		float dUp = RL_AlongGun( lpos, rl.gun_up ) - rl.rf_u0;
		float l = bound( rl.rf_f > 0.2f ? 1.0f : 0.0f, rl.rf_l0 + dUp / lift_dist, 1.0f );
		float fnew = rl.rf_f;
		qboolean may_close = !( rl.rf_reloading && vr_rl_rf_must_fill.value && clip < maxclip && reserve != 0 );

		// the bolt can only move once the handle is up, and the travel counts from there
		if( !rl.rf_unlocked && l >= 0.85f )
		{
			rl.rf_unlocked = true;
			RL_Haptic( RLH_BOTH, 900.0f );
			rl.rf_p0 = RL_AlongGun( lpos, rl.gun_fwd );
			rl.rf_f0 = rl.rf_f;
			dBack = 0.0f;
		}
		else if( rl.rf_unlocked && l < 0.5f && rl.rf_f <= 0.2f )
		{
			rl.rf_unlocked = false;
		}

		if( rl.rf_unlocked )
			fnew = bound( 0.0f, rl.rf_f0 + dBack / pull, 1.0f );

		// started to put rounds in: it stays open until it is full
		if( !may_close && fnew < 0.5f )
			fnew = 0.5f;

		if( !rl.rf_back_done && fnew >= 0.85f )
		{
			rl.rf_back_done = true;
			rl.rf_open = true;
			RL_Sound( RLE_BOLTBACK );
			RL_Haptic( RLH_BOTH, 1400.0f );

			if( rl.rf_unbolted )
			{
				RL_EjectRound();	// the empty case came out
				rl.rf_unbolted = false;
			}
			else if( clip > 0 )
			{
				// a live round came out: it can be picked up again
				RL_EjectLive();
				RL_ClipAdd( -1 );

				if( vr_rl_debug.value )
					gEngfuncs.Con_Printf( "VR reload: the bolt threw a round out (%d -> %d)\n", clip, clip - 1 );
			}
		}
		else if( rl.rf_back_done && fnew <= 0.3f && may_close )
		{
			rl.rf_back_done = false;
			rl.rf_open = false;
			rl.rf_reloading = false;
			RL_Sound( RLE_BOLTFWD );
			RL_Haptic( RLH_BOTH, 1600.0f );

			if( vr_rl_debug.value )
				gEngfuncs.Con_Printf( "VR reload: the bolt is forward (%d rounds), push the handle down\n", clip );
		}

		if( !rl.rf_open && fnew <= 0.2f && l < 0.15f && rl.rf_lift >= 0.15f )
		{
			RL_Haptic( RLH_BOTH, 1200.0f );	// locked

			if( clip > 0 )
				RL_Ready();
		}

		rl.rf_f = fnew;
		rl.rf_lift = l;
	}

	// for the eye
	rl.bolt_off += ( rl.rf_f * travel - rl.bolt_off ) * Q_min( 1.0f, dt * 40.0f );
	rl.bolt_lift += ( rl.rf_lift * Q_max( 0.0f, vr_rl_rf_lift_vis.value ) - rl.bolt_lift ) * Q_min( 1.0f, dt * 40.0f );
	rl.bolt_rot += ( rl.rf_lift * vr_rl_rf_rot.value - rl.bolt_rot ) * Q_min( 1.0f, dt * 40.0f );

	ready = !rl.rf_open && !rl.rf_unbolted && rl.rf_lift < 0.15f;

	// ---- the rounds ----
	VectorMA( bolt, vr_rl_rf_gate_x.value, rl.gun_fwd, gate );
	VectorMA( gate, vr_rl_rf_gate_y.value, rl.gun_left, gate );
	VectorMA( gate, vr_rl_rf_gate_z.value, rl.gun_up, gate );
	RL_Place( RLP_GATE, gate, gate );

	if(( pressed & ( 1 << RLB_LTRIGGER )) && !rl_held.valid && !rl.rf_grab && !rl.twohand && !RL_GrabItem( lpos ))
		RL_GrabPouch( lpos, pouch );

	if( RL_HeldIs( VRI_ROUND ) && !rl.twohand )
	{
		vec3_t obj, seated, axis, axes[3], hax[3];
		float s = -1.0f;

		RL_HeldPos( obj, hax );
		RL_GunAxes( axes );
		VectorMA( gate, -1.0f, rl.gun_up, seated );
		VectorCopy( rl.gun_up, axis );

		if( can_load && vr_rl_rail.value )
			s = RL_Rail( obj, seated, axis, 3.0f, 4.0f, (const vec3_t *)axes );
		else rl_held.railed = false;

		if( can_load && ( RL_RailDone( s, buttons ) || ( !vr_rl_rail.value && RL_Dist( lpos, gate ) < vr_rl_rf_gate_radius.value )))
		{
			RL_ClipAdd( 1 );
			RL_Sound( RLE_INSERT );
			RL_Haptic( RLH_BOTH, 1800.0f );
			rl_held.valid = false;
			rl.rf_reloading = true;
		}
	}
	else if( rl_held.valid )
		rl_held.railed = false;

	ws->rf_open = rl.rf_open;
	ws->rf_unbolted = rl.rf_unbolted;
	clip = RL_TrueClip();

	// ---- what the game must not see ----
	*mask |= 1 << RLB_B;

	if( !ready )
		*mask |= 1 << RLB_RTRIGGER;

	if( rl.rf_grab || rl_held.valid )
	{
		*mask |= 1 << RLB_LTRIGGER;
		*noswing = true;
	}

	// it must not reload on its own when it runs empty
	RL_SetHold( !ready || clip == 0 );

	if( vr_rl_debug.value && gp_cl->time > rl.dbg_next )
	{
		rl.dbg_next = gp_cl->time + 0.5;
		gEngfuncs.Con_Printf( "VR rifle: clip %d, carried %d | %s%s%s | bolt %.2f lift %.2f | hand to bolt %.1f, to open action %.1f, to pouch %.1f\n", clip, reserve,
			rl.rf_unbolted ? "needs the bolt" : ( rl.rf_open ? "bolt back" : ( ready ? "ready" : "handle up" )), rl.rf_grab ? ", holding the bolt" : "",
			rl_held.valid ? ", holding a round" : "", rl.rf_f, rl.rf_lift, RL_Dist( lpos, bolt ), RL_Dist( lpos, gate ), RL_Dist( lpos, pouch ));
	}
}

// once per weapon whose bones were only guessed: the renderer prints its bones and animations (what the reload needs to know)
qboolean VR_ReloadWantsModelDump( void )
{
	if( !rl.active || !rl.def || rl.dumped || !vr_rl_debug.value )
		return false;

	if( !( rl.def->fallback || rl.def->shells || rl.def->cyl || rl.def->rifle ))
		return false;

	rl.dumped = true;
	return true;
}

/*
vr_rl_fb_learn <mag|bolt|gate>: with the weapon in your right hand and the LEFT controller held where the part is (the magazine well, the
charging handle / bolt handle, the place where the rounds go in), this takes the place and keeps it. For a weapon whose model
has not been looked at yet. (Put it on a key of the keyboard: bind F5 "vr_rl_fb_learn bolt")
*/
static void RL_SetXYZ( const char *prefix, float x, float y, float z )
{
	char name[64];
	const char axis[3] = { 'x', 'y', 'z' };
	const float v[3] = { x, y, z };
	int i;

	for( i = 0; i < 3; i++ )
	{
		Q_snprintf( name, sizeof( name ), "%s%c", prefix, axis[i] );
		gEngfuncs.Cvar_SetValue( name, v[i] );
	}
}

static void RL_FbLearn_f( void )
{
	const char *what = gEngfuncs.Cmd_Argc() > 1 ? gEngfuncs.Cmd_Argv( 1 ) : "";
	vec3_t d, base;
	float x, y, z;

	if( !rl.active || !rl.def )
	{
		gEngfuncs.Con_Printf( "vr_rl_fb_learn: hold the weapon (and have the reload on) first\n" );
		return;
	}

	if( !Q_stricmp( what, "mag" ) )
		VectorCopy( rl.gun_org, base );
	else if( !Q_stricmp( what, "bolt" ))
		VectorCopy( rl.gun_org, base );
	else if( !Q_stricmp( what, "gate" ))
	{
		if( rl.def->cyl || rl.def->rifle )
			VectorCopy( rl.zone_have[RLZ_BOLT] ? rl.zone[RLZ_BOLT] : rl.gun_org, base );
		else
		{
			gEngfuncs.Con_Printf( "vr_rl_fb_learn gate: for the revolver and the rifle (the shotgun's gate: vr_rl_sg_gate_*)\n" );
			return;
		}
	}
	else
	{
		gEngfuncs.Con_Printf( "usage: vr_rl_fb_learn <mag|bolt|gate>, with the left controller held at that place\n" );
		return;
	}

	VectorSubtract( rl.lhand, base, d );
	x = DotProduct( d, rl.gun_fwd );
	y = DotProduct( d, rl.gun_left );
	z = DotProduct( d, rl.gun_up );

	if( !Q_stricmp( what, "mag" ))
		RL_SetXYZ( "vr_rl_fb_mag_", x, y, z );
	else if( !Q_stricmp( what, "bolt" ))
		RL_SetXYZ( rl.def->rifle ? "vr_rl_rf_bolt_" : "vr_rl_fb_bolt_", x, y, z );
	else RL_SetXYZ( rl.def->rifle ? "vr_rl_rf_gate_" : "vr_rl_rv_gate_", x, y, z );

	gEngfuncs.Con_Printf( "vr_rl_fb_learn %s: %.1f forward, %.1f left, %.1f up\n", what, x, y, z );
}

// the left arm of the weapon model goes with the pump while it is worked
qboolean VR_ReloadBoltFollows( const char *bonename )
{
	return rl.active && rl.def && rl.def->shells && rl.sg_pump_off > 0.001f && RL_InList( rl.def->left_bones, bonename );
}

// a weapon whose magazine / bolt bones are only guessed: when such a bone has never been seen, its zone sits at a place of your choosing
static void RL_FallbackZones( void )
{
	if( !rl.def->fallback )
		return;

	if( !rl.zone_seen[RLZ_MAG] )
	{
		VectorMA( rl.gun_org, vr_rl_fb_mag_x.value, rl.gun_fwd, rl.zone[RLZ_MAG] );
		VectorMA( rl.zone[RLZ_MAG], vr_rl_fb_mag_y.value, rl.gun_left, rl.zone[RLZ_MAG] );
		VectorMA( rl.zone[RLZ_MAG], vr_rl_fb_mag_z.value, rl.gun_up, rl.zone[RLZ_MAG] );
		rl.zone_have[RLZ_MAG] = true;
	}

	if( !rl.zone_seen[RLZ_BOLT] )
	{
		VectorMA( rl.gun_org, vr_rl_fb_bolt_x.value, rl.gun_fwd, rl.zone[RLZ_BOLT] );
		VectorMA( rl.zone[RLZ_BOLT], vr_rl_fb_bolt_y.value, rl.gun_left, rl.zone[RLZ_BOLT] );
		VectorMA( rl.zone[RLZ_BOLT], vr_rl_fb_bolt_z.value, rl.gun_up, rl.zone[RLZ_BOLT] );
		rl.zone_have[RLZ_BOLT] = true;
	}
}

// a hand with nothing to do but pick things up (no manual reload weapon out): dropped magazines can always be collected
static void RL_FreeHand( int buttons, int pressed, const vec3_t lpos, const vec3_t pouch, int *mask, qboolean *noswing )
{
	if(( pressed & ( 1 << RLB_LTRIGGER )) && !rl_held.valid && !rl.twohand )
		RL_GrabItem( lpos );

	rl_held.railed = false;
	RL_HeldRelease( buttons, lpos, pouch );

	if( rl_held.valid )
	{
		*mask |= 1 << RLB_LTRIGGER;
		*noswing = true;
	}
}

// how fast the hand and the gun move, and how fast the gun is turned
static void RL_Motion( const vec3_t lpos )
{
	double dt = gp_cl->time - rl.lprev_time;

	if( dt > 0.001 && dt < 0.2 )
	{
		vec3_t v, turn;
		float scale = (float)( 1.0 / dt ), k;

		VectorSubtract( lpos, rl.lprev, v );
		VectorScale( v, scale, v );

		for( k = 0; k < 3; k++ )
			rl.lvel[(int)k] = rl.lvel[(int)k] * 0.6f + v[(int)k] * 0.4f;

		VectorSubtract( rl.gun_org, rl.prev_g, v );
		VectorScale( v, scale, v );

		for( k = 0; k < 3; k++ )
			rl.gvel[(int)k] = rl.gvel[(int)k] * 0.6f + v[(int)k] * 0.4f;

		VectorSubtract( rl.gun_fwd, rl.prev_f, turn );
		rl.gun_spin = rl.gun_spin * 0.5f + VectorLength( turn ) * scale * 0.5f;

		// a jump (teleport, level change) is not a movement
		if( VectorLength( rl.gvel ) > 600.0f )
		{
			VectorClear( rl.gvel );
			VectorClear( rl.lvel );
			rl.gun_spin = 0.0f;
		}
	}
	else
	{
		VectorClear( rl.lvel );
		VectorClear( rl.gvel );
		rl.gun_spin = 0.0f;
	}

	VectorCopy( lpos, rl.lprev );
	VectorCopy( rl.gun_org, rl.prev_g );
	VectorCopy( rl.gun_fwd, rl.prev_f );
	rl.lprev_time = gp_cl->time;
}

void VR_ReloadTick( void )
{
	static cvar_t *cv_buttons, *cv_menu;
	vec3_t lpos, lfwd, lleft, lup, head, pouch, grip_pt;
	float head_yaw;
	int buttons, pressed, mask = 0;
	qboolean noswing = false;
	qboolean in_menu, gun_ok, left_busy, handled, near_gun = false;

	if( !cv_buttons )
	{
		cv_buttons = gEngfuncs.pfnGetCvarPointer( "vr_in_buttons" );
		cv_menu = gEngfuncs.pfnGetCvarPointer( "vr_in_menu" );
	}

	// a save was loaded (the clock went back): what was in the guns and in your hand belongs to the other time
	{
		static double last_time;

		if( gp_cl->time < last_time - 0.5 )
		{
			memset( rl_guns, 0, sizeof( rl_guns ));
			ws = &rl_guns[0];
			rl_held.valid = false;
			rl.base[0] = 0;
			rl.noammo_next = rl.noclick_next = rl.eject_next = rl.insert_after = 0.0;
			rl.dbg_next = rl.rv_swing_ok = rl.rv_busy_until = 0.0;
			rl.rv_hand_busy = false;
		}

		last_time = gp_cl->time;
	}

	RL_CarryWithHand();

	// what was dropped goes on falling, whatever else happens
	VR_ItemsUpdate();
	RL_CasingsUpdate();

	buttons = cv_buttons ? (int)cv_buttons->value : 0;
	in_menu = cv_menu && cv_menu->value > 0.5f;
	pressed = buttons & ~rl.prev_buttons;
	rl.prev_buttons = buttons;

	RL_CheckWeapon();
	RL_UpdateTuning();

	// the weapon has to have been drawn very recently, otherwise it is not in your hand (dead, holstered, menu)
	gun_ok = ( gp_cl->time - rl.gun_time ) < 0.5 && !VR_HolsterHidesWeapon();

	// a dual wield has a weapon in the left hand: that hand cannot grip the gun in the right one, or reload it by hand
	{
		char dual_model[64];

		left_busy = VR_CofDualModel( dual_model, sizeof( dual_model ));
	}

	rl.active = rl.def && gun_ok && !in_menu && !left_busy;

	// a gun that is reloaded by hand must not do its own reload (the engine cancels it as it starts)
	handled = vr_rl_manual.value && rl.active && ( rl.def->reload || RL_HandLoaded( ));
	RL_SetNoGame( handled );
	gEngfuncs.Cvar_SetValue( "vr_in_nobrass", ( handled && ( rl.def->shells || rl.def->rifle )) ? 1.0f : 0.0f );

	if( !VR_GetHandBasis( 0, lpos, lfwd, lleft, lup ))
	{
		gEngfuncs.Cvar_SetValue( "vr_in_mask", 0.0f );
		RL_SetHold( false );
		return;
	}

	VectorCopy( lpos, rl.lhand );
	VectorCopy( lfwd, rl.lb[0] );
	VectorCopy( lleft, rl.lb[1] );
	VectorCopy( lup, rl.lb[2] );
	RL_Motion( lpos );

	// where the pouch is: below the head, turning slowly with it
	VR_GetHeadGame( head, &head_yaw );

	if( !rl.pouch_init )
	{
		rl.pouch_yaw = head_yaw;
		rl.pouch_init = true;
	}
	else
	{
		float diff = head_yaw - rl.pouch_yaw;

		while( diff > 180.0f ) diff -= 360.0f;
		while( diff < -180.0f ) diff += 360.0f;
		rl.pouch_yaw += diff * 0.05f;
	}

	{
		float c = cos( DEG2RAD( rl.pouch_yaw )), s = sin( DEG2RAD( rl.pouch_yaw ));

		pouch[0] = head[0] + c * vr_rl_pouch_fwd.value - s * vr_rl_pouch_side.value;
		pouch[1] = head[1] + s * vr_rl_pouch_fwd.value + c * vr_rl_pouch_side.value;
		pouch[2] = head[2] - vr_rl_pouch_down.value;
	}

	VectorCopy( pouch, rl.pouch_pos );
	rl.pouch_valid = true;

	if( !rl.active )
	{
		if( rl.def && ( !gun_ok || left_busy ) && rl.state != RL_READY )
			RL_SetState( RL_READY );

		rl.twohand = false;
		rl.bolt_off = 0.0f;
		rl.sg_pumping = false;
		rl.sg_pump_off = 0.0f;
		rl.rf_grab = false;
		rl.bolt_lift = rl.bolt_rot = 0.0f;
		rl_held.railed = false;
		RL_SetHold( false );

		// the left hand has a weapon in it (dual wield): what it held is put away, or falls
		if( left_busy && rl_held.valid )
		{
			if( RL_HeldIsFull( ))
				RL_HeldToPouch();
			else RL_HeldDrop();
		}

		if( !in_menu && !left_busy )
			RL_FreeHand( buttons, pressed, lpos, pouch, &mask, &noswing );

		gEngfuncs.Cvar_SetValue( "vr_in_mask", (float)mask );
		gEngfuncs.Cvar_SetValue( "vr_in_noswing", noswing ? 1.0f : 0.0f );
		return;
	}

	RL_FallbackZones();

	// two hands on the gun
	RL_GripPoint( grip_pt );
	VectorCopy( grip_pt, rl_grip_center );
	rl_grip_valid = true;
	rl_grip_inside = RL_Dist( lpos, grip_pt ) < vr_rl_grip_radius.value;

	if( rl.state == RL_READY )
	{
		qboolean close = RL_Dist( lpos, grip_pt ) < vr_rl_grip_radius.value;

		if( rl.twohand )
		{
			if( !( buttons & ( 1 << RLB_LGRIP )))
				rl.twohand = false;
		}
		else if(( pressed & ( 1 << RLB_LGRIP )) && close && !rl_held.valid )
		{
			rl.twohand = true;

			// a grab sound and a pulse when the left hand takes hold (nothing when it lets go)
			gEngfuncs.Cbuf_AddText( "play weapons/sledgehammer/sledgehammer_grab.wav\n" );
			RL_Haptic( RLH_LEFT, 900.0f );
		}

		near_gun = close || rl.twohand;
	}
	else rl.twohand = false;

	if( !handled )
	{
		// no manual reload for this one: the two-handed grip, and picking things up
		RL_SetHold( false );

		if( rl.state != RL_READY )
			RL_SetState( RL_READY );

		rl.bolt_off = 0.0f;
		RL_FreeHand( buttons, pressed, lpos, pouch, &mask, &noswing );
	}
	else
	{
		if( rl.def->rifle )
			RL_RifleTick( buttons, pressed, lpos, pouch, &mask, &noswing );
		else if( rl.def->cyl )
			RL_RevolverTick( buttons, pressed, lpos, pouch, &mask, &noswing );
		else if( rl.def->shells )
			RL_ShotgunTick( buttons, pressed, lpos, pouch, grip_pt, &mask, &noswing );
		else RL_MagTick( buttons, pressed, lpos, pouch, &mask, &noswing );

		RL_HeldRelease( buttons, lpos, pouch );
		RL_FireBlockedFeedback( mask, pressed );
	}

	// the left grip that holds the weapon is not a use key (a free one is)
	if( near_gun || rl.twohand )
		mask |= 1 << RLB_LGRIP;

	gEngfuncs.Cvar_SetValue( "vr_in_mask", (float)mask );
	gEngfuncs.Cvar_SetValue( "vr_in_noswing", noswing ? 1.0f : 0.0f );
}

void VR_ReloadInitCvars( void )
{
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_manual );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_instant );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_debug );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_pouch_down );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_pouch_side );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_pouch_fwd );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_pouch_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_sg_pull );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_sg_eject );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_sg_gate_back );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_sg_gate_up );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_sg_gate_side );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_sg_gate_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_tilt );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_must_fill );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_open );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_gate_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_gate_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_gate_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_gate_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_long_travel );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rail );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rail_width );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_mag_lift );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_slap_speed );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_mp5_lock );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_mp5_notch );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_mp5_rot );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_flick_speed );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_flick_turn );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_sg_port_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_sg_port_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_sg_port_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_chamber_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_chamber_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_chamber_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_angle );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_sway );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_must_fill );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_hip_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_hip_height );
	RL_PlaceRegister();
	RL_HandLookRegister();
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_eject_fx );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rifle_model );
	VR_ItemsInit();
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_recoil );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_eject_size );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_lift );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_lift_vis );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_rot );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rv_swing );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_fb_mag_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_fb_mag_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_fb_mag_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_fb_bolt_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_fb_bolt_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_fb_bolt_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_pull );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_force );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_bolt_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_bolt_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_bolt_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_gate_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_gate_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_gate_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_rf_gate_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_bullet_model );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_shell_model );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_shell_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_shell_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_shell_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_shell_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_shell_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_shell_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_shell_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_mag_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_bolt_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_grip_radius );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_grip_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_grip_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_grip_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_grip_debug );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_travel_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_always_rack );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_mute );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_mute_on );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_ownsound );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_tune );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_x );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_y );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_z );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_yaw );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_roll );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_scale );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_cut );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_cut_pitch );
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_cut_yaw );
	gEngfuncs.Cmd_AddCommand( "vr_rl_adjust", RL_Adjust_f, "vr_rl_adjust <mag|slide|gun|off>: move the left hand that holds the magazine, the left hand on the slide, or the right hand while reloading (then vr_rl_x/y/z/pitch/yaw/roll/scale/cut, then vr_rl_save)" );
	gEngfuncs.Cmd_AddCommand( "vr_rl_fb_learn", RL_FbLearn_f, "vr_rl_fb_learn <mag|bolt|gate>: take the place of the magazine well / bolt handle / where the rounds go in from the left controller, for a weapon whose model is not known yet" );
	gEngfuncs.Cmd_AddCommand( "vr_rl_save", RL_Save_f, "save the reload hand positions (vr_rl_tune) for the weapon you hold" );
	gEngfuncs.Cmd_AddCommand( "vr_rl_sound", RL_Sound_f, "vr_rl_sound <eject|maggrab|magin|boltback|boltfwd> <sound path>: sound for a phase of the reload (saved with vr_rl_save)" );
	gEngfuncs.Cmd_AddCommand( "vr_rl_set", RL_Set_f, "(used by the saved file) vr_rl_set <slot> x y z pitch yaw roll" );
}

// the grip sphere, as three circles (called while the controllers' debug lines are drawn)
qboolean VR_GripDebug( void )
{
	return vr_rl_grip_debug.value != 0.0f && rl_grip_valid && rl.active;
}

// one sphere, as three circles
static void RL_DrawZone( const vec3_t center, float r, qboolean inside, float cr, float cg, float cb )
{
	int axis, i;

	pglColor4f( inside ? 0.2f : cr, inside ? 1.0f : cg, inside ? 0.2f : cb, 1.0f );

	for( axis = 0; axis < 3; axis++ )
	{
		pglBegin( GL_LINE_LOOP );

		for( i = 0; i < 32; i++ )
		{
			float a = i * ( M_PI_F * 2.0f / 32.0f ), c = cos( a ) * r, s = sin( a ) * r;
			vec3_t p;

			VectorCopy( center, p );
			p[axis] += c;
			p[( axis + 1 ) % 3] += s;
			pglVertex3fv( p );
		}

		pglEnd();
	}
}

static void RL_DebugZone( int zone, const vec3_t base, float usual, float cr, float cg, float cb )
{
	vec3_t at;
	float r = RL_Radius( zone, usual );

	RL_Place( zone, base, at );
	RL_DrawZone( at, r, RL_Dist( rl.lhand, at ) < r, cr, cg, cb );
}

// all the zones of the weapon in your hand: the two-hand grip (yellow), the magazine well (blue), the slide / bolt (purple) and the
// magazine pouch (orange). A zone turns green while your left hand is inside it
void VR_DrawGripSphere( void )
{
	vec3_t center;

	if( !VR_GripDebug())
		return;

	// where the sphere is NOW (see RL_GripPoint)
	RL_GripPoint( center );

	pglLineWidth( 2.0f );
	RL_DrawZone( center, vr_rl_grip_radius.value, rl_grip_inside, 1.0f, 1.0f, 0.1f );

	if( !rl.def || !vr_rl_manual.value || !( rl.def->reload || RL_HandLoaded( )))
		return;

	// every zone where it now is, your offsets included: well (blue), slide / bolt (purple), gate (cyan), port (red), chamber (yellow)
	{
		vec3_t base, at, gate;

		if( rl.def->reload )
		{
			if( rl.zone_have[RLZ_MAG] )
				RL_DebugZone( RLP_MAG, rl.zone[RLZ_MAG], vr_rl_mag_radius.value, 0.2f, 0.4f, 1.0f );

			if( rl.def->rule != RULE_NONE && rl.zone_have[RLZ_BOLT] )
				RL_DebugZone( RLP_BOLT, rl.zone[RLZ_BOLT], vr_rl_bolt_radius.value, 0.8f, 0.3f, 1.0f );
		}
		else if( rl.def->shells )
		{
			vec3_t grip;

			RL_GripPoint( grip );
			RL_ShellGate( grip, gate );
			RL_DebugZone( RLP_GATE, gate, vr_rl_sg_gate_radius.value, 0.2f, 1.0f, 1.0f );
		}
		else
		{
			if( rl.def->rifle )
			{
				RL_RifleBoltPlace( base );
				RL_DebugZone( RLP_BOLT, base, vr_rl_bolt_radius.value, 0.8f, 0.3f, 1.0f );
				VectorMA( base, vr_rl_rf_gate_x.value, rl.gun_fwd, gate );
				VectorMA( gate, vr_rl_rf_gate_y.value, rl.gun_left, gate );
				VectorMA( gate, vr_rl_rf_gate_z.value, rl.gun_up, gate );
				RL_DebugZone( RLP_GATE, gate, vr_rl_rf_gate_radius.value, 0.2f, 1.0f, 1.0f );
			}
			else
			{
				VectorCopy( rl.zone_have[RLZ_BOLT] ? rl.zone[RLZ_BOLT] : rl.gun_org, base );
				VectorMA( base, vr_rl_rv_gate_x.value, rl.gun_fwd, gate );
				VectorMA( gate, vr_rl_rv_gate_y.value, rl.gun_left, gate );
				VectorMA( gate, vr_rl_rv_gate_z.value, rl.gun_up, gate );
				RL_DebugZone( RLP_GATE, gate, vr_rl_rv_gate_radius.value, 0.2f, 1.0f, 1.0f );
			}
		}

		// where cases leave, and where a press check shows the round: small marks
		RL_PortPos( at, NULL );
		RL_DrawZone( at, 0.5f, false, 1.0f, 0.2f, 0.2f );

		if( rl.def->reload && rl.zone_have[RLZ_BOLT] )
		{
			VectorMA( rl.zone[RLZ_BOLT], vr_rl_chamber_x.value, rl.gun_fwd, at );
			VectorMA( at, vr_rl_chamber_y.value, rl.gun_left, at );
			VectorMA( at, vr_rl_chamber_z.value, rl.gun_up, at );
			RL_Place( RLP_CHAMBER, at, at );
			RL_DrawZone( at, 0.4f, false, 1.0f, 1.0f, 0.3f );
		}
	}

	// the pouch: a ring around your hips
	{
		vec3_t head, p;
		float yaw, r = vr_rl_hip_radius.value;
		qboolean in = RL_AtPouch( rl.lhand );

		VR_GetHeadGame( head, &yaw );
		pglColor4f( in ? 0.2f : 1.0f, in ? 1.0f : 0.55f, 0.1f, 1.0f );

		for( int ring = -1; ring <= 1; ring += 2 )
		{
			pglBegin( GL_LINE_LOOP );

			for( int k = 0; k < 32; k++ )
			{
				p[0] = head[0] + cos( DEG2RAD( k * 11.25f )) * r;
				p[1] = head[1] + sin( DEG2RAD( k * 11.25f )) * r;
				p[2] = head[2] - vr_rl_pouch_down.value + ring * vr_rl_hip_height.value;
				pglVertex3fv( p );
			}

			pglEnd();
		}
	}
}
