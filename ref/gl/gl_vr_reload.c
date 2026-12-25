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
	RLB_RTRIGGER = 0, RLB_LTRIGGER, RLB_RGRIP, RLB_LGRIP, RLB_A, RLB_B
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
		{ 1.0f, -1.0f, -2.0f, 0.0f, 0.0f, 60.0f, 1.0f, 4.0f, 30.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_g43", {
		{ -5.0f, 3.0f, -1.0f, 20.0f, -60.0f, 0.0f, 1.0f, 5.0f, 0.0f, 0.0f },
		{ -2.0f, 2.5f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 5.0f, 30.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_glock", {
		{ 0.0f, -12.0f, -1.0f, -80.0f, 40.0f, 150.0f, 1.0f, 4.4f, 30.0f, 0.0f },
		{ 1.5f, 2.0f, -2.0f, 0.0f, 0.0f, 70.0f, 1.0f, 6.0f, 30.0f, 0.0f },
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
		{ -2.0f, -10.0f, 3.0f, -20.0f, 0.0f, 140.0f, 1.0f, 3.5f, -20.0f, -40.0f },
		{ 2.0f, -2.0f, -0.5f, 0.0f, 40.0f, 70.0f, 1.0f, 6.0f, 30.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 6.0f, 30.0f, 0.0f } }},
	{ "v_vp70", {
		{ 0.0f, -6.0f, 5.0f, 0.0f, 0.0f, 120.0f, 1.0f, 5.5f, -30.0f, 0.0f },
		{ 2.0f, 3.0f, -1.8f, 0.0f, 0.0f, 70.0f, 1.0f, 8.0f, 30.0f, 0.0f },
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
	{ "v_p345",	{ RS( "weapons_new/p345/p345_magout.wav" ), RSN, RS( "weapons_new/p345/p345_magin.wav" ), RS( "weapons_new/p345/p345_rackback.wav" ), RS( "weapons_new/p345/p345_slide.wav" ), RSN, RSN }},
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
	RL_READY = 0,	// normal play. the bolt can still be worked for fun
	RL_NOMAG,	// the magazine is out, get a new one from your hip
	RL_HOLDMAG,	// the left hand holds a magazine
	RL_MAGIN,	// the magazine is in, the bolt may still be needed
	RL_BOLT,	// the left hand works the bolt
	RL_GAME		// the sequence is done, the game does its own reload (we keep the pose still)
} rl_state_t;

static const char *rl_state_names[] = { "ready", "no magazine", "holding magazine", "magazine in", "working the bolt", "game reload" };

enum { RLZ_NONE = 0, RLZ_MAG, RLZ_BOLT };

static CVAR_DEFINE_AUTO( vr_rl_manual, "0", FCVAR_ARCHIVE, "1 = reload by hand (eject, magazine from your hip, bolt). 0 = the reload button just reloads, like the base game" );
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
static CVAR_DEFINE_AUTO( vr_rl_travel_scale, "1", FCVAR_ARCHIVE, "multiplies how far slides and bolts travel (1 = table value)" );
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
	int		rv_gone;	// revolver: chambers with no cartridge in them, live or spent. Zero = all full
	double		kick_time;	// shotgun / rifle: when the last shot was fired (the replacement recoil)
	vec3_t		anchor_pt;	// where the left hand sits on a bolt (also the cut of the arm)
	qboolean	dumped;		// the bones and animations of the model were printed
} rl;

static const float rl_zero[6];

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

static qboolean RL_HoldingRound( void )
{
	if( !rl.def )
		return false;

	return rl.def->shells ? rl.sg_holding : ( rl.def->cyl ? rl.rv_holding : ( rl.def->rifle && rl.rf_holding ));
}

static float RL_Travel( void )
{
	// the bolts and pumps of long guns (no slide animation to follow) were too short: they move vr_rl_long_travel times as far
	float k = ( rl.def && rl.def->bolt_seq < 0 ) ? bound( 0.5f, vr_rl_long_travel.value, 5.0f ) : 1.0f;

	return rl.def ? rl.def->travel * k * bound( 0.1f, vr_rl_travel_scale.value, 5.0f ) : 0.0f;
}

static void RL_RestoreOwnClip( void );

static void RL_SetState( rl_state_t s )
{
	if( rl.state == s )
		return;

	if( vr_rl_debug.value )
		gEngfuncs.Con_Printf( "VR reload: %s -> %s\n", rl_state_names[rl.state], rl_state_names[s] );

	rl.state = s;

	// given up half way (the weapon was put away, a menu opened): the magazine that is out goes back as it was
	if( s == RL_READY && rl.own_valid )
		RL_RestoreOwnClip();
}

// the rounds of the magazine that was taken out go back into the weapon (the magazine was put back, or the reload was given up)
static void RL_RestoreOwnClip( void )
{
	if( !rl.own_valid )
		return;

	rl.own_valid = false;
	rl.holding_own = false;
	gEngfuncs.Cvar_SetValue( "vr_in_clip_set", (float)rl.own_clip );

	if( vr_rl_debug.value )
		gEngfuncs.Con_Printf( "VR reload: the magazine is back, %d rounds\n", rl.own_clip );
}

static void RL_Pulse( qboolean on )
{
	gEngfuncs.Cvar_SetValue( "vr_in_reload", on ? 1.0f : 0.0f );
}

// the game's own reload starts when the magazine comes out, so it runs while you do the manual part (vr_rl_instant 0)
static void RL_StartGameReload( void )
{
	rl.pulse_frames = 12;
	RL_Pulse( true );
}

// the manual part is done: the game's reload starts now and is ended at once (the engine does that, see IN_VRWeaponTick), so the
// weapon is ready the moment you are
static void RL_StartGameReloadInstant( void )
{
	gEngfuncs.Cvar_SetValue( "vr_in_reload_finish", 1.0f );
	rl.pulse_frames = 12;
	RL_Pulse( true );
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

	// the bolt, the pump or the slide going back throws the round in the chamber out
	if( ev == RLE_BOLTBACK )
		RL_EjectRound();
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
	memset( rl.snd, 0, sizeof( rl.snd ));
	memset( rl.zone_have, 0, sizeof( rl.zone_have ));
	memset( rl.zone_seen, 0, sizeof( rl.zone_seen ));
	memset( rl.acc_n, 0, sizeof( rl.acc_n ));
	memset( rl.ofs, 0, sizeof( rl.ofs ));
	RL_DefaultOfs();
	rl.own_valid = false;
	rl.holding_own = false;
	rl.drop_active = false;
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
	RL_Pulse( false );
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
	else if( !Q_stricmp( what, "off" ))
	{
		gEngfuncs.Cvar_SetValue( "vr_rl_tune", -1.0f );
		gEngfuncs.Con_Printf( "Adjusting is off.\n" );
		return;
	}
	else
	{
		gEngfuncs.Con_Printf( "usage: vr_rl_adjust <mag|slide|gun|off>\n" );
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
	char text[1024], file[96];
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

	RL_File( file, sizeof( file ));

	if( gEngfuncs.fsapi->WriteFile( file, text, len ))
		gEngfuncs.Con_Printf( "VR reload: saved hand positions for %s to %s\n", rl.base, file );
	else gEngfuncs.Con_Printf( S_ERROR "VR reload: can't write %s\n", file );
}

static void RL_UpdateTuning( void )
{
	int t = (int)vr_rl_tune.value;
	float *o;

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
		return;
	}

	o[0] = vr_rl_x.value; o[1] = vr_rl_y.value; o[2] = vr_rl_z.value;
	o[3] = vr_rl_pitch.value; o[4] = vr_rl_yaw.value; o[5] = vr_rl_roll.value;
	o[6] = bound( 0.1f, vr_rl_scale.value, 5.0f ); o[7] = vr_rl_cut.value; o[8] = vr_rl_cut_pitch.value; o[9] = vr_rl_cut_yaw.value;
}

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

	for( i = 0; i < (int)( sizeof( rl_default_ofs ) / sizeof( rl_default_ofs[0] )); i++ )
	{
		if( !Q_stricmp( rl_default_ofs[i].model, base ))
		{
			memcpy( rl.ofs, rl_default_ofs[i].ofs, sizeof( rl.ofs ));
			rl.tune_prev = -2;
			break;
		}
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
		// a magazine that fell: only the magazine
		if( rl.drop_pass )
			return !RL_InList( rl.def->mag_bones, bonename );

		// the left hand drawn from the weapon model: only the left arm (and the magazine in it)
		if( rl.left_mode == 1 )
			return !( RL_InList( rl.def->left_bones, bonename ) || RL_InList( rl.def->mag_bones, bonename ));

		if( rl.left_mode == 2 )
			return !RL_InList( rl.def->left_bones, bonename );

		return base_hidden;
	}

	// the weapon in the right hand
	if( rl.twohand && RL_InList( rl.def->left_bones, bonename ))
		return false;

	if(( rl.state == RL_NOMAG || rl.state == RL_HOLDMAG ) && RL_InList( rl.def->mag_bones, bonename ))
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
			if(( digit - '0' ) > rl.def->cyl - rl.rv_gone )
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

	// the cylinder of a revolver swings out to the left
	if( rl.def->cyl )
	{
		if( rl.cyl_off < 0.001f )
			return false;

		off[0] = off[2] = 0.0f;
		off[1] = rl.cyl_off;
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
	return rl.active && ( rl.twohand || rl.sg_holding || rl.rv_holding || rl.rf_grab || rl.rf_holding || rl.state == RL_HOLDMAG || rl.state == RL_BOLT );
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

	return rl.state != RL_READY || (int)vr_rl_tune.value == 2;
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

	if( rl.state != RL_READY || (int)vr_rl_tune.value == 2 )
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
	rl.drop_pass = false;
	VR_SetLeftHandAnchor( NULL, NULL, NULL );

	if( rl.active && rl.def )
		RL_FallbackZones();

	if( !rl.active || !rl.def )
		return false;

	// shotgun, revolver, rifle: the ordinary left hand holds the shell or round (vr_rl_adjust mag places it)
	if( RL_HandLoaded() && ( tune == 0 || ( RL_HoldingRound() && !rl.twohand )))
	{
		VR_SetLeftHandAnchor( rl.lhand, rl.ofs[0], NULL );
		rl.left_mode = 5;
		return false;
	}

	if( tune == 0 )
		mode = 1;
	else if( tune == 1 && rl.def->bolt_seq >= 0 )
		mode = 2;
	else if( rl.twohand )
		mode = 3;
	else if( rl.state == RL_HOLDMAG )
		mode = 1;
	else if( rl.state == RL_BOLT && rl.def->bolt_seq >= 0 )
		mode = 2;

	if( !mode )
	{
		vec3_t anchor;
		qboolean on = false;

		// the bolt of a long gun (no slide animation to show): the ordinary left hand, but it sits ON the bolt and goes back with it,
		// not wherever the controller wanders to. The place is worked out here, from the weapon as it was drawn a moment ago in this
		// same eye: a place worked out earlier lags behind the gun, differently in each eye
		if(( rl.state == RL_BOLT || ( tune == 1 && !rl.twohand )) && rl.def->bolt_seq < 0 && rl.def->rule != RULE_NONE && rl.zone_have[RLZ_BOLT] )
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
		d->seq = rl.def->mag_seq;
		d->seq_auto = ( rl.def->mag_seq == -2 );
		d->frame = (float)rl.def->mag_frame;

		// the pose turns the hand around the controller (VR_GetLeftHandPoseAxes), so it stays fixed to it whatever pitch and yaw are
		if( !VR_GetLeftHandPoseAxes( d->origin, d->angles, o, d->axes ))
			d->hide = true;
		else d->axes_on = true;

		VectorCopy( d->origin, rl.left_org );
		VectorCopy( d->angles, rl.left_ang );
		return true;
	}

	// glued to the weapon, on the bolt. the bolt itself is moved by VR_ReloadBoltOffset
	o = rl.ofs[1];
	d->seq = rl.def->bolt_seq;
	d->frame = (float)rl.def->bolt_frame;

	{
		vec3_t G[3], M[3], pivot, rel, org;
		float shift = ( rl.bolt_off - RL_Travel() ) * rl.gun_scale;
		float ra, rb, rc;

		VectorCopy( rl.gun_fwd, G[0] ); VectorCopy( rl.gun_left, G[1] ); VectorCopy( rl.gun_up, G[2] );
		VectorCopy( G[0], M[0] ); VectorCopy( G[1], M[1] ); VectorCopy( G[2], M[2] );

		// bolt animation shows the hand with the bolt all the way back, so at "forward" the hand sits further forward
		VectorMA( rl.gun_org, -shift, rl.gun_fwd, org );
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

	if( rl.drop_pass )
	{
		*off = true;
		return true;
	}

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

	return true;
}

// a magazine that was let go of, falling: drawn like the hand that held it, with only the magazine (VR_ReloadBoneHidden)
qboolean VR_ReloadDropDraw( vr_rl_left_t *d )
{
	if( !rl.def || !rl.drop_active || ( rl.def->mag_seq < 0 && rl.def->mag_seq != -2 ))
		return false;

	memset( d, 0, sizeof( *d ));
	d->weapon_model = true;
	d->seq = rl.def->mag_seq;
	d->seq_auto = ( rl.def->mag_seq == -2 );
	d->frame = (float)rl.def->mag_frame;
	d->scale = VR_GetViewModelScale() * rl.ofs[0][6];
	VectorCopy( rl.drop_pos, d->origin );
	VectorCopy( rl.drop_ang, d->angles );
	rl.drop_pass = true;
	return true;
}

void VR_ReloadDropEnd( void )
{
	rl.drop_pass = false;
}

// the falling magazine: gravity, the floor, and a sound from the place where it lands. Then it is gone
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
	vec3_t port, right;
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

	VectorNegate( rl.gun_left, right );

	if( rl.zone_have[RLZ_BOLT] )
		VectorCopy( rl.zone[RLZ_BOLT], port );
	else VectorCopy( rl.gun_org, port );

	VectorMA( port, 1.5f, right, port );
	VectorMA( port, 1.0f, rl.gun_up, port );

	rl.cas[slot].live = true;
	rl.cas[slot].rest = false;
	VectorCopy( port, rl.cas[slot].org );
	VectorScale( right, gEngfuncs.COM_RandomFloat( 90.0f, 150.0f ), rl.cas[slot].vel );
	VectorMA( rl.cas[slot].vel, gEngfuncs.COM_RandomFloat( 50.0f, 110.0f ), rl.gun_up, rl.cas[slot].vel );
	VectorMA( rl.cas[slot].vel, gEngfuncs.COM_RandomFloat( -40.0f, 15.0f ), rl.gun_fwd, rl.cas[slot].vel );

	// the angles of an entity keep the pitch negated: it is only a spin, it does not matter
	VectorSet( rl.cas[slot].ang, gEngfuncs.COM_RandomFloat( 0.0f, 360.0f ), gEngfuncs.COM_RandomFloat( 0.0f, 360.0f ), gEngfuncs.COM_RandomFloat( 0.0f, 360.0f ));
	VectorSet( rl.cas[slot].spin, gEngfuncs.COM_RandomFloat( -900.0f, 900.0f ), gEngfuncs.COM_RandomFloat( -900.0f, 900.0f ), gEngfuncs.COM_RandomFloat( -900.0f, 900.0f ));
	rl.cas[slot].last = gp_cl->time;
	rl.cas[slot].end = gp_cl->time + 5.0;
	rl.cas[slot].scale = bound( 0.2f, vr_rl_eject_size.value, 6.0f );
	rl.cas[slot].length = RL_RoundLength();
	Q_strncpy( rl.cas[slot].model, rl.def->shells ? "models/shotgunshell.mdl" : "models/shell.mdl", sizeof( rl.cas[slot].model ));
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

static void RL_DropUpdate( void )
{
	float dt;
	vec3_t np;
	pmtrace_t tr_;
	int i;

	if( !rl.drop_active )
		return;

	dt = bound( 0.001f, (float)( gp_cl->time - rl.drop_last ), 0.05f );
	rl.drop_last = gp_cl->time;

	if( rl.drop_hit )
	{
		// it lies there for a moment, then it is gone
		if( gp_cl->time >= rl.drop_end )
			rl.drop_active = false;

		return;
	}

	rl.drop_vel[2] -= 800.0f * dt;
	VectorMA( rl.drop_pos, dt, rl.drop_vel, np );

	for( i = 0; i < 3; i++ )
		rl.drop_ang[i] += rl.drop_spin[i] * dt;

	tr_ = gEngfuncs.CL_TraceLine( rl.drop_pos, np, PM_WORLD_ONLY );

	if( tr_.fraction < 1.0f || tr_.startsolid )
	{
		VectorMA( tr_.endpos, 0.5f, tr_.plane.normal, rl.drop_pos );
		VectorClear( rl.drop_vel );
		VectorClear( rl.drop_spin );
		rl.drop_hit = true;
		rl.drop_end = gp_cl->time + 0.4;
		RL_SoundAt( RLE_MAGDROP, rl.drop_pos );
		return;
	}

	VectorCopy( np, rl.drop_pos );

	if( gp_cl->time > rl.drop_end )
		rl.drop_active = false;
}

// the magazine that the eject button threw out: it falls from the magazine well
static void RL_StartDropAtWell( void )
{
	vec3_t at;

	if( rl.zone_have[RLZ_MAG] )
		VectorCopy( rl.zone[RLZ_MAG], at );
	else VectorCopy( rl.gun_org, at );

	rl.drop_active = true;
	rl.drop_hit = false;

	// the falling magazine is drawn in the pose of a hand that holds it. The magazine sits at the well, so the hand does: that pose, with
	// the gun's axes for the hand's
	{
		vec3_t fr[3];

		VectorCopy( rl.gun_fwd, fr[0] );
		VectorCopy( rl.gun_left, fr[1] );
		VectorCopy( rl.gun_up, fr[2] );
		VR_LeftHandPoseAt( at, (const vec3_t *)fr, rl.ofs[0], rl.drop_pos, rl.drop_ang );
	}

	VectorSet( rl.drop_vel, 0.0f, 0.0f, -40.0f );
	rl.drop_spin[0] = gEngfuncs.COM_RandomFloat( -240.0f, 240.0f );
	rl.drop_spin[1] = gEngfuncs.COM_RandomFloat( -120.0f, 120.0f );
	rl.drop_spin[2] = gEngfuncs.COM_RandomFloat( -240.0f, 240.0f );
	rl.drop_last = gp_cl->time;
	rl.drop_end = gp_cl->time + 3.0;
}

// the magazine in the left hand is let go of: it falls from where it was, with the speed the hand had
static void RL_StartDrop( void )
{
	rl.drop_active = true;
	rl.drop_hit = false;
	VectorCopy( rl.left_org, rl.drop_pos );
	VectorCopy( rl.left_ang, rl.drop_ang );
	VectorScale( rl.lvel, 0.8f, rl.drop_vel );
	rl.drop_spin[0] = gEngfuncs.COM_RandomFloat( -240.0f, 240.0f );
	rl.drop_spin[1] = gEngfuncs.COM_RandomFloat( -120.0f, 120.0f );
	rl.drop_spin[2] = gEngfuncs.COM_RandomFloat( -240.0f, 240.0f );
	rl.drop_last = gp_cl->time;
	rl.drop_end = gp_cl->time + 3.0;
}

// ---------------------------------------------------------------------------------------------
// the state machine, once per frame
// ---------------------------------------------------------------------------------------------
// the manual part is done (or cancelled). if the game is still busy with its own reload we keep the pose until it is done
static void RL_Finish( void )
{
	if( vr_rl_debug.value )
		gEngfuncs.Con_Printf( "VR reload: manual part took %.1f s, the game's own reload is %s\n", gp_cl->time - rl.eject_time,
			RL_LabelHas( rl.obs, "reload" ) ? "still running (that is the wait you feel)" : "already done" );

	rl.bolt_off = 0.0f;
	rl.fun_bolt = false;
	rl.unseen_since = 0.0;
	rl.own_valid = false;
	rl.holding_own = false;

	if( vr_rl_instant.value )
	{
		// the game's reload starts now and is ended at once. The pose stays still for the moment it takes the game to show it
		RL_StartGameReloadInstant();
		rl.game_start = gp_cl->time;
		rl.game_grace = gp_cl->time + 0.35;
		rl.seen_reload = true;
		RL_SetState( RL_GAME );
		return;
	}

	if( RL_LabelHas( rl.obs, "reload" ))
	{
		rl.game_start = gp_cl->time;
		rl.seen_reload = true;
		RL_SetState( RL_GAME );
	}
	else
	{
		RL_SetState( RL_READY );
	}
}

static float RL_Dist( const vec3_t a, const vec3_t b )
{
	vec3_t d;

	VectorSubtract( a, b, d );
	return VectorLength( d );
}

// the rounds the game says are in the weapon (-1 = not known)
static int RL_TrueClip( void )
{
	static cvar_t *cv_clip;

	if( !cv_clip )
		cv_clip = gEngfuncs.pfnGetCvarPointer( "vr_in_clip" );

	return cv_clip ? (int)cv_clip->value : -1;
}

// the magazine comes out: remember if the gun was empty, and take its rounds out of the counter (they come back with that same magazine)
static void RL_Eject( qboolean empty_now, rl_state_t next )
{
	int clip = RL_TrueClip();

	rl.own_valid = vr_rl_instant.value && clip >= 0;
	rl.own_clip = clip;
	rl.holding_own = ( next == RL_HOLDMAG );
	rl.own_grab_until = ( next == RL_NOMAG ) ? gp_cl->time + 2.5 : 0.0;	// pressing B: the magazine can be caught for a moment

	if( rl.own_valid )
		gEngfuncs.Cvar_SetValue( "vr_in_clip_set", 0.0f );

	rl.was_empty = empty_now || vr_rl_always_rack.value || rl.def->force_rack;
	rl.bolt_off = ( rl.was_empty && rl.def->rule == RULE_LOCKED ) ? RL_Travel() : 0.0f;
	rl.bolt_back_seen = false;
	rl.mag_clear = false;
	rl.eject_time = gp_cl->time;

	if( !vr_rl_instant.value )
		RL_StartGameReload();

	RL_Sound( RLE_EJECT );

	if( next == RL_NOMAG )
		RL_Haptic( RLH_RIGHT, 1500.0f );
	else RL_Haptic( RLH_BOTH, 1400.0f );

	// the eject button: the magazine falls to the floor (it can not be caught)
	if( next == RL_NOMAG )
	{
		RL_StartDropAtWell();
		rl.own_valid = false;
		rl.own_grab_until = 0.0;
	}

	RL_SetState( next );
}

// the grip point of the gun in the world, from the pose the weapon is drawn at right now (the pose stored while it was drawn is up to a
// frame old, and the world moves under it while the player walks)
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

// where the left hand is on a gun held with two hands: forward, left, up from the weapon's origin (it goes with the pump)
qboolean VR_ReloadGripOffset( float off[3] )
{
	if( !rl.active || !rl.def )
		return false;

	off[0] = vr_rl_grip_x.value - ( rl.def->shells ? rl.sg_pump_off * rl.gun_scale : 0.0f );
	off[1] = vr_rl_grip_y.value;
	off[2] = vr_rl_grip_z.value;
	return true;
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

	if( vr_rl_debug.value )
		gEngfuncs.Con_Printf( "VR reload: the pump was worked (%s)\n", rl.sg_unchambered ? "nothing to chamber, shells needed" : "ready to shoot" );
}

static void RL_ShotgunTick( int buttons, int pressed, const vec3_t lpos, const vec3_t pouch, const vec3_t grip_pt, int *mask, qboolean *noswing )
{
	int clip = RL_TrueClip(), reserve = RL_Reserve(), maxclip = rl.def->shells;
	qboolean trigger = ( buttons & ( 1 << RLB_LTRIGGER )) != 0;
	qboolean can_load = clip >= 0 && clip < maxclip && reserve != 0;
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
		rl.sg_unpumped = false;
		rl.sg_unchambered = ( clip == 0 );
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
		if( rl.twohand && !rl.sg_holding && ( pressed & ( 1 << RLB_LTRIGGER )))
		{
			rl.sg_pumping = true;
			rl.sg_phase = 0;
			rl.sg_p0 = RL_AlongGun( lpos, rl.gun_fwd );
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

			// the pump was not needed: it throws the round in the chamber out
			if( !rl.sg_unpumped && !rl.sg_unchambered && clip > 0 && vr_rl_sg_eject.value )
			{
				gEngfuncs.Cvar_SetValue( "vr_in_rack", (float)( ++rl.rack_serial ));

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
		rl.sg_pump_off = Q_max( 0.0f, rl.sg_pump_off - dt * 40.0f );
	}

	rl.bolt_off = rl.sg_pump_off;

	// ---- the shells ----
	RL_ShellGate( grip_pt, gate );

	if( rl.sg_holding )
	{
		float dg = RL_Dist( lpos, gate );

		if( !can_load || rl.twohand )
		{
			// the gun filled up meanwhile, or the hand took hold of the gun
			rl.sg_holding = false;
		}
		else if( dg < vr_rl_sg_gate_radius.value )
		{
			// the shell goes in, the game counts it (engine, vr_in_shell)
			gEngfuncs.Cvar_SetValue( "vr_in_shell", (float)maxclip );
			RL_Sound( RLE_INSERT );
			RL_Haptic( RLH_BOTH, 1800.0f );
			rl.sg_holding = false;
		}
		else if( !trigger )
		{
			// let go of it
			rl.sg_holding = false;

			if( vr_rl_debug.value )
				gEngfuncs.Con_Printf( "VR reload: the shell was let go\n" );
		}
	}
	else if( !rl.twohand && !rl.sg_pumping && reserve == 0 && clip >= 0 && clip < maxclip && ( pressed & ( 1 << RLB_LTRIGGER )) && RL_Dist( lpos, pouch ) < vr_rl_pouch_radius.value )
	{
		RL_NoAmmoFeedback();
	}
	else if( !rl.twohand && !rl.sg_pumping && can_load && ( pressed & ( 1 << RLB_LTRIGGER )) && RL_Dist( lpos, pouch ) < vr_rl_pouch_radius.value )
	{
		rl.sg_holding = true;
		RL_Sound( RLE_MAGGRAB );
		RL_Haptic( RLH_LEFT, 900.0f );
	}

	// ---- what the game must not see ----
	*mask |= 1 << RLB_B;	// no reload button: the gun is loaded by hand

	// and it must not start its own reload when it runs empty (the reload animation after the last shot)
	RL_SetHold( rl.sg_unpumped || rl.sg_unchambered || clip == 0 );

	if( rl.sg_unpumped || rl.sg_unchambered )
		*mask |= 1 << RLB_RTRIGGER;	// it can not shoot until the pump was worked

	if( rl.sg_pumping || rl.sg_holding )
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
	int clip = RL_TrueClip(), reserve = RL_Reserve(), maxclip = rl.def->cyl;
	qboolean trigger = ( buttons & ( 1 << RLB_LTRIGGER )) != 0;
	qboolean can_load, tilted;
	float tilt = rl.gun_fwd[2], tilt_need = sin( DEG2RAD( bound( 5.0f, vr_rl_rv_tilt.value, 85.0f )));
	float dt = (float)( gp_cl->time - rl.sg_last_time ), target;
	vec3_t gate;

	rl.sg_last_time = gp_cl->time;

	if( dt <= 0.0f || dt > 0.2f )
		dt = 0.011f;

	can_load = rl.rv_open && rl.rv_emptied && clip >= 0 && clip < maxclip && reserve != 0;
	tilted = tilt > tilt_need;

	// there can't be more rounds in the gun than cartridges in the cylinder (a loaded save, a reload by the game). Shooting never
	// takes a cartridge away: the spent case stays in its chamber
	if( !rl.rv_open && clip >= 0 && clip > maxclip - rl.rv_gone )
		rl.rv_gone = Q_max( 0, maxclip - clip );

	// how fast the gun is swung to the right (to the right of the head's own motion, so walking does not count)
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

	// B: the cylinder out. B or a swing of the gun to the right: the cylinder in
	if(( pressed & ( 1 << RLB_B )) && !rl.rv_open )
	{
		rl.rv_open = true;
		rl.rv_emptied = false;
		rl.rv_holding = false;
		rl.rv_swing_ok = gp_cl->time + 0.7;
		RL_Sound( RLE_EJECT );
		RL_Haptic( RLH_RIGHT, 1500.0f );

		if( vr_rl_debug.value )
			gEngfuncs.Con_Printf( "VR reload: the cylinder is open, tilt the gun to empty it\n" );
	}
	else if( rl.rv_open && (( pressed & ( 1 << RLB_B )) || ( rl.rv_emptied && rl.rv_swing > vr_rl_rv_swing.value && gp_cl->time > rl.rv_swing_ok )))
	{
		if( rl.rv_emptied && ( !vr_rl_rv_must_fill.value || clip >= maxclip || reserve == 0 ))
		{
			rl.rv_open = false;
			rl.rv_holding = false;
			RL_Sound( RLE_MAGIN );
			RL_Haptic( RLH_RIGHT, 1800.0f );

			if( vr_rl_debug.value )
				gEngfuncs.Con_Printf( "VR reload: the cylinder is closed (%d rounds)\n", clip );
		}
		else
		{
			// not yet: the rounds are still in it, or it is not full
			RL_Haptic( RLH_RIGHT, 600.0f );
			rl.rv_swing_ok = gp_cl->time + 0.7;

			if( vr_rl_debug.value )
				gEngfuncs.Con_Printf( "VR reload: the cylinder can not be closed yet (%s)\n", rl.rv_emptied ? "it is not full" : "tilt the gun so the rounds fall out" );
		}
	}

	// tilting the gun with the cylinder open: all the rounds fall out, the ones that were not shot too
	if( rl.rv_open && !rl.rv_emptied && tilted )
	{
		rl.rv_emptied = true;
		RL_DropRounds( maxclip - rl.rv_gone );
		rl.rv_gone = maxclip;
		gEngfuncs.Cvar_SetValue( "vr_in_clip_set", 0.0f );
		RL_Sound( RLE_MAGDROP );
		RL_Haptic( RLH_RIGHT, 2500.0f );

		if( vr_rl_debug.value )
			gEngfuncs.Con_Printf( "VR reload: the rounds fell out (%d lost)\n", clip > 0 ? clip : 0 );
	}

	// where the rounds go in: the middle of the cylinder (its bone, when it has been found), or the weapon's own origin
	if( rl.zone_have[RLZ_BOLT] )
		VectorCopy( rl.zone[RLZ_BOLT], gate );
	else VectorCopy( rl.gun_org, gate );

	VectorMA( gate, vr_rl_rv_gate_x.value, rl.gun_fwd, gate );
	VectorMA( gate, vr_rl_rv_gate_y.value, rl.gun_left, gate );
	VectorMA( gate, vr_rl_rv_gate_z.value, rl.gun_up, gate );

	if( rl.rv_holding )
	{
		if( !can_load || rl.twohand )
		{
			rl.rv_holding = false;
		}
		else if( RL_Dist( lpos, gate ) < vr_rl_rv_gate_radius.value )
		{
			gEngfuncs.Cvar_SetValue( "vr_in_shell", (float)maxclip );
			RL_Sound( RLE_INSERT );
			RL_Haptic( RLH_BOTH, 1800.0f );
			rl.rv_holding = false;
			rl.rv_gone = Q_max( 0, rl.rv_gone - 1 );
		}
		else if( !trigger )
		{
			rl.rv_holding = false;
		}
	}
	else if( rl.rv_open && rl.rv_emptied && !rl.twohand && reserve == 0 && clip >= 0 && clip < maxclip && ( pressed & ( 1 << RLB_LTRIGGER )) && RL_Dist( lpos, pouch ) < vr_rl_pouch_radius.value )
	{
		RL_NoAmmoFeedback();
	}
	else if( can_load && !rl.twohand && ( pressed & ( 1 << RLB_LTRIGGER )) && RL_Dist( lpos, pouch ) < vr_rl_pouch_radius.value )
	{
		rl.rv_holding = true;
		RL_Sound( RLE_MAGGRAB );
		RL_Haptic( RLH_LEFT, 900.0f );
	}

	// the cylinder swings out and in, for the eye
	target = rl.rv_open ? Q_max( 0.0f, vr_rl_rv_open.value ) : 0.0f;
	rl.cyl_off += ( target - rl.cyl_off ) * Q_min( 1.0f, dt * 14.0f );

	if( fabs( target - rl.cyl_off ) < 0.01f )
		rl.cyl_off = target;

	// what the game must not see
	*mask |= 1 << RLB_B;

	if( rl.rv_open )
		*mask |= 1 << RLB_RTRIGGER;	// no shooting with the cylinder out

	if( rl.rv_holding )
	{
		*mask |= 1 << RLB_LTRIGGER;
		*noswing = true;
	}

	// an empty revolver must not reload on its own either (the game does that when it runs empty)
	RL_SetHold( rl.rv_open || clip == 0 );

	if( vr_rl_debug.value && gp_cl->time > rl.dbg_next )
	{
		rl.dbg_next = gp_cl->time + 0.5;
		gEngfuncs.Con_Printf( "VR revolver: clip %d, carried %d | %s%s%s | muzzle up %.0f deg (needs %.0f) | hand to cylinder %.1f, to pouch %.1f\n", clip, reserve,
			rl.rv_open ? ( rl.rv_emptied ? "cylinder open, empty" : "cylinder open, tilt it" ) : "closed", rl.rv_holding ? ", holding a round" : "", "",
			RAD2DEG( asin( bound( -1.0f, tilt, 1.0f ))), RAD2DEG( asin( tilt_need )), RL_Dist( lpos, gate ), RL_Dist( lpos, pouch ));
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
	qboolean can_load = rl.rf_open && rl.rf_lift > 0.85f && clip >= 0 && clip < maxclip && reserve != 0;
	float pull = Q_max( 1.0f, vr_rl_rf_pull.value ), lift_dist = Q_max( 0.5f, vr_rl_rf_lift.value ), travel = RL_Travel();
	float dt = (float)( gp_cl->time - rl.sg_last_time );
	vec3_t bolt, gate;

	rl.sg_last_time = gp_cl->time;

	if( dt <= 0.0f || dt > 0.2f )
		dt = 0.011f;

	if( !rl.rf_init )
	{
		rl.rf_init = true;
		rl.rf_open = rl.rf_grab = rl.rf_holding = rl.rf_unbolted = rl.rf_reloading = rl.rf_back_done = rl.rf_unlocked = false;
		rl.rf_f = rl.rf_lift = 0.0f;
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

	// ---- the bolt ----
	if( !rl.rf_grab )
	{
		if( !rl.twohand && !rl.rf_holding && ( pressed & ( 1 << RLB_LTRIGGER )) && RL_Dist( lpos, bolt ) < vr_rl_bolt_radius.value )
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

		if( rl.rf_open )
		{
			rl.rf_f = rl.rf_lift = 1.0f;	// a bolt that was pulled all the way back stays there
		}
		else if( rl.rf_f <= 0.2f )
		{
			rl.rf_f = 0.0f;			// forward, but with the handle up it is not locked yet
			if( rl.rf_lift < 0.15f )
				rl.rf_lift = 0.0f;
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
		qboolean may_close = !( rl.rf_reloading && vr_rl_rf_force.value && clip < maxclip && reserve != 0 );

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
				rl.rf_unbolted = false;	// the empty case came out
			}
			else if( clip > 0 )
			{
				// a live round came out
				gEngfuncs.Cvar_SetValue( "vr_in_rack", (float)( ++rl.rack_serial ));

				if( vr_rl_debug.value )
					gEngfuncs.Con_Printf( "VR reload: the bolt threw a round out (%d -> %d)\n", clip, clip - 1 );
			}
		}
		else if( rl.rf_back_done && fnew <= 0.2f && may_close )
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
			RL_Haptic( RLH_BOTH, 1200.0f );	// locked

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

	if( rl.rf_holding )
	{
		if( !can_load || rl.twohand )
		{
			rl.rf_holding = false;
		}
		else if( RL_Dist( lpos, gate ) < vr_rl_rf_gate_radius.value )
		{
			gEngfuncs.Cvar_SetValue( "vr_in_shell", (float)maxclip );
			RL_Sound( RLE_INSERT );
			RL_Haptic( RLH_BOTH, 1800.0f );
			rl.rf_holding = false;
			rl.rf_reloading = true;
		}
		else if( !trigger )
		{
			rl.rf_holding = false;
		}
	}
	else if( rl.rf_open && rl.rf_lift > 0.85f && !rl.rf_grab && !rl.twohand && reserve == 0 && clip >= 0 && clip < maxclip && ( pressed & ( 1 << RLB_LTRIGGER )) && RL_Dist( lpos, pouch ) < vr_rl_pouch_radius.value )
	{
		RL_NoAmmoFeedback();
	}
	else if( can_load && !rl.rf_grab && !rl.twohand && ( pressed & ( 1 << RLB_LTRIGGER )) && RL_Dist( lpos, pouch ) < vr_rl_pouch_radius.value )
	{
		rl.rf_holding = true;
		RL_Sound( RLE_MAGGRAB );
		RL_Haptic( RLH_LEFT, 900.0f );
	}

	// ---- what the game must not see ----
	*mask |= 1 << RLB_B;

	if( !ready )
		*mask |= 1 << RLB_RTRIGGER;

	if( rl.rf_grab || rl.rf_holding )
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
			rl.rf_holding ? ", holding a round" : "", rl.rf_f, rl.rf_lift, RL_Dist( lpos, bolt ), RL_Dist( lpos, gate ), RL_Dist( lpos, pouch ));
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

// the shell in the left hand: where, and what it is
qboolean VR_ReloadShellDraw( vec3_t origin, vec3_t angles, float *scale, float *length, char *model, size_t modelsize )
{
	vec3_t F[3], M[3];
	int i;

	if( !rl.active || !rl.def || !( RL_HoldingRound() || ( RL_HandLoaded() && (int)vr_rl_tune.value == 0 )))
		return false;

	*length = RL_RoundLength();

	for( i = 0; i < 3; i++ )
	{
		VectorCopy( rl.lb[i], F[i] );
		VectorCopy( rl.lb[i], M[i] );
	}

	VR_TurnFrame( F, M, vr_rl_shell_pitch.value, vr_rl_shell_yaw.value, vr_rl_shell_roll.value );

	VectorMA( rl.lhand, vr_rl_shell_x.value, rl.lb[0], origin );
	VectorMA( origin, vr_rl_shell_y.value, rl.lb[1], origin );
	VectorMA( origin, vr_rl_shell_z.value, rl.lb[2], origin );

	VR_AxesToAngles( M[0], M[1], M[2], angles );
	*scale = vr_rl_shell_scale.value > 0.0f ? vr_rl_shell_scale.value : 1.0f;
	Q_strncpy( model, rl.def->shells ? vr_rl_shell_model.string : vr_rl_bullet_model.string, modelsize );
	return model[0] != 0;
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

void VR_ReloadTick( void )
{
	static cvar_t *cv_buttons, *cv_menu;
	vec3_t lpos, lfwd, lleft, lup, head, pouch, grip_pt;
	float head_yaw;
	int buttons, pressed, released, mask = 0;
	qboolean noswing = false;
	qboolean in_menu, gun_ok, left_busy, empty_now, near_gun = false;

	if( !cv_buttons )
	{
		cv_buttons = gEngfuncs.pfnGetCvarPointer( "vr_in_buttons" );
		cv_menu = gEngfuncs.pfnGetCvarPointer( "vr_in_menu" );
	}

	// a magazine that was let go of goes on falling, whatever else happens
	if( rl.drop_active )
		RL_DropUpdate();
		RL_CasingsUpdate();

	buttons = cv_buttons ? (int)cv_buttons->value : 0;
	in_menu = cv_menu && cv_menu->value > 0.5f;
	pressed = buttons & ~rl.prev_buttons;
	released = ~buttons & rl.prev_buttons;
	rl.prev_buttons = buttons;

	// the reload key press lasts a fixed number of frames, whatever else happens
	if( rl.pulse_frames > 0 && --rl.pulse_frames == 0 )
		RL_Pulse( false );

	RL_CheckWeapon();
	RL_UpdateTuning();

	// a gun that is loaded by hand must not do its own reload (the engine cancels it as it starts)
	RL_SetNoGame( rl.active && rl.def && ( rl.def->shells || rl.def->cyl || rl.def->rifle ) && vr_rl_manual.value );

	// the weapon has to have been drawn very recently, otherwise it is not in your hand (dead, holstered, menu)
	gun_ok = ( gp_cl->time - rl.gun_time ) < 0.5;

	// a dual wield has a weapon in the left hand: that hand cannot grip the gun in the right one, or reload it by hand.
	// Only the empty (universal) left hand can
	{
		char dual_model[64];

		left_busy = VR_CofDualModel( dual_model, sizeof( dual_model ));
	}

	rl.active = rl.def && gun_ok && !in_menu && !left_busy;

	if( !rl.active )
	{
		if( rl.def && ( !gun_ok || left_busy ) && rl.state != RL_READY )
			RL_SetState( RL_READY );

		rl.twohand = false;
		rl.bolt_off = 0.0f;
		rl.sg_pumping = false;
		rl.sg_holding = false;
		rl.sg_pump_off = 0.0f;
		rl.rv_holding = false;
		rl.cyl_off = 0.0f;
		rl.rf_grab = rl.rf_holding = false;
		rl.bolt_lift = rl.bolt_rot = 0.0f;
		RL_SetHold( false );

		if( rl.mute_sent )
		{
			rl.mute_sent = false;
			gEngfuncs.Cvar_SetValue( "vr_rl_mute_on", 0.0f );
		}

		gEngfuncs.Cvar_SetValue( "vr_in_mask", 0.0f );
		gEngfuncs.Cvar_SetValue( "vr_in_noswing", 0.0f );
		return;
	}

	if( !VR_GetHandBasis( 0, lpos, lfwd, lleft, lup ))
	{
		gEngfuncs.Cvar_SetValue( "vr_in_mask", 0.0f );
		RL_SetHold( false );
		return;
	}

	// empty? The game's own weapon object knows exactly (vr_in_clip). Without it, the animation says
	{
		static cvar_t *cv_clip;
		int clip = -1;

		if( !cv_clip )
			cv_clip = gEngfuncs.pfnGetCvarPointer( "vr_in_clip" );

		if( cv_clip )
			clip = (int)cv_clip->value;

		if( clip >= 0 )
			empty_now = ( clip == 0 );
		else empty_now = RL_LabelHas( rl.obs, "noshot" ) || RL_LabelHas( rl.obs, "empty" ) || RL_LabelHas( rl.obs, "dry" ) || RL_LabelHas( rl.obs, "nomag" );
	}

	RL_FallbackZones();

	VectorCopy( lpos, rl.lhand );
	VectorCopy( lfwd, rl.lb[0] );
	VectorCopy( lleft, rl.lb[1] );
	VectorCopy( lup, rl.lb[2] );

	// how fast the left hand moves (a magazine let go of keeps that speed)
	{
		double dt = gp_cl->time - rl.lprev_time;

		if( dt > 0.001 && dt < 0.2 )
		{
			vec3_t v;

			VectorSubtract( lpos, rl.lprev, v );
			VectorScale( v, (float)( 1.0 / dt ), v );
			VectorScale( rl.lvel, 0.6f, rl.lvel );
			VectorMA( rl.lvel, 0.4f, v, rl.lvel );
		}
		else VectorClear( rl.lvel );

		VectorCopy( lpos, rl.lprev );
		rl.lprev_time = gp_cl->time;
	}

	// two hands on the gun
	RL_GripPoint( grip_pt );
	VectorCopy( grip_pt, rl_grip_center );
	rl_grip_valid = true;
	rl_grip_inside = RL_Dist( lpos, grip_pt ) < vr_rl_grip_radius.value;

	if( rl.state == RL_READY || rl.state == RL_GAME )
	{
		qboolean close = RL_Dist( lpos, grip_pt ) < vr_rl_grip_radius.value;

		if( rl.twohand )
		{
			if( !( buttons & ( 1 << RLB_LGRIP )))
				rl.twohand = false;
		}
		else if(( pressed & ( 1 << RLB_LGRIP )) && close )
		{
			rl.twohand = true;

			// a grab sound when the left hand takes hold (nothing when it lets go)
			gEngfuncs.Cbuf_AddText( "play weapons/sledgehammer/sledgehammer_grab.wav\n" );

			// the left hand feels the gun: one short, light pulse
			gEngfuncs.Cvar_SetValue( "vr_in_haptic_len", 900.0f );
			gEngfuncs.Cvar_SetValue( "vr_in_haptic", 1.0f );	// 100 * 0 (left hand) + 1 short pulse
		}

		near_gun = close || rl.twohand;
	}
	else
	{
		rl.twohand = false;
	}

	// weapons without manual reloading, or manual reloading switched off: only the two-handed grip
	if(( !rl.def->reload && !rl.def->shells && !rl.def->cyl && !rl.def->rifle ) || !vr_rl_manual.value )
	{
		RL_SetHold( false );

		if( rl.state != RL_READY )
			RL_SetState( RL_READY );

		rl.bolt_off = 0.0f;

		if( rl.mute_sent )
		{
			rl.mute_sent = false;
			gEngfuncs.Cvar_SetValue( "vr_rl_mute_on", 0.0f );
		}

		// the left grip that holds the weapon is not a use key (a free one is)
		if( near_gun || rl.twohand )
			mask |= 1 << RLB_LGRIP;

		gEngfuncs.Cvar_SetValue( "vr_in_mask", (float)mask );
		gEngfuncs.Cvar_SetValue( "vr_in_noswing", 0.0f );
		return;
	}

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

	// the bolt-action rifle: the bolt by hand, rounds in with the bolt back
	if( rl.def->rifle )
	{
		qboolean rf_noswing = false;

		RL_RifleTick( buttons, pressed, lpos, pouch, &mask, &rf_noswing );
		RL_FireBlockedFeedback( mask, pressed );

		if( near_gun || rl.twohand )
			mask |= 1 << RLB_LGRIP;

		gEngfuncs.Cvar_SetValue( "vr_in_mask", (float)mask );
		gEngfuncs.Cvar_SetValue( "vr_in_noswing", rf_noswing ? 1.0f : 0.0f );
		return;
	}

	// the revolver: cylinder out, tilt, rounds in, cylinder in
	if( rl.def->cyl )
	{
		qboolean rv_noswing = false;

		RL_RevolverTick( buttons, pressed, lpos, pouch, &mask, &rv_noswing );
		RL_FireBlockedFeedback( mask, pressed );

		if( near_gun || rl.twohand )
			mask |= 1 << RLB_LGRIP;

		gEngfuncs.Cvar_SetValue( "vr_in_mask", (float)mask );
		gEngfuncs.Cvar_SetValue( "vr_in_noswing", rv_noswing ? 1.0f : 0.0f );
		return;
	}

	// the shotgun is worked by hand in its own way (the pump, shell by shell)
	if( rl.def->shells )
	{
		qboolean sg_noswing = false;

		RL_ShotgunTick( buttons, pressed, lpos, pouch, grip_pt, &mask, &sg_noswing );
		RL_FireBlockedFeedback( mask, pressed );

		if( near_gun || rl.twohand )
			mask |= 1 << RLB_LGRIP;

		gEngfuncs.Cvar_SetValue( "vr_in_mask", (float)mask );
		gEngfuncs.Cvar_SetValue( "vr_in_noswing", sg_noswing ? 1.0f : 0.0f );
		return;
	}

	// the game may be doing a reload on its own (an empty gun, a keyboard key): hold the pose still for it
	// the game plays a different reload animation when the gun was empty: that tells us even if the shooting
	// animations of this gun have no telltale name
	if(( rl.state == RL_NOMAG || rl.state == RL_HOLDMAG ) && RL_LabelHas( rl.obs, "reload" ) && !rl.was_empty
		&& ( RL_LabelHas( rl.obs, "noshot" ) || RL_LabelHas( rl.obs, "empty" ) || RL_LabelHas( rl.obs, "dry" ) || RL_LabelHas( rl.obs, "nomag" )))
	{
		rl.was_empty = true;

		if( rl.def->rule == RULE_LOCKED )
			rl.bolt_off = RL_Travel();

		if( vr_rl_debug.value )
			gEngfuncs.Con_Printf( "VR reload: the game's reload animation '%s' says the gun was empty\n", rl.obs );
	}

	if( rl.state == RL_READY && gp_cl->time > rl.ignore_until && RL_LabelHas( rl.obs, "reload" ))
	{
		rl.twohand = false;
		rl.game_start = gp_cl->time;
		rl.seen_reload = true;
		rl.unseen_since = 0.0;
		RL_SetState( RL_GAME );
	}

	if( !( buttons & ( 1 << RLB_LTRIGGER )))
		rl.need_release = false;

	switch( rl.state )
	{
	case RL_READY:
		// the eject button takes the magazine out
		if( pressed & ( 1 << RLB_B ))
		{
			RL_Eject( empty_now, RL_NOMAG );
			break;
		}

		// or reach for the magazine or the slide, whichever is closer. holding the trigger while you get there works too
		if(( buttons & ( 1 << RLB_LTRIGGER )) && !rl.need_release )
		{
			float dm = rl.zone_have[RLZ_MAG] ? RL_Dist( lpos, rl.zone[RLZ_MAG] ) : 9999.0f;
			float db = ( rl.def->rule != RULE_NONE && rl.zone_have[RLZ_BOLT] ) ? RL_Dist( lpos, rl.zone[RLZ_BOLT] ) : 9999.0f;
			qboolean take_mag = dm < vr_rl_mag_radius.value && dm <= db;
			qboolean take_bolt = db < vr_rl_bolt_radius.value && !take_mag;

			if( take_mag )
			{
				RL_Eject( empty_now, RL_HOLDMAG );
				break;
			}

			if( !take_bolt )
				break;


			RL_Haptic( RLH_LEFT, 800.0f );
			rl.fun_bolt = true;
			rl.bolt_start = 0.0f;
			rl.bolt_back_seen = false;
			rl.rack_done = false;
			rl.bolt_fwd_sounded = true;
			VectorCopy( lpos, rl.grab_pos );
			RL_SetState( RL_BOLT );
		}
		break;

	case RL_NOMAG:
		if( pressed & ( 1 << RLB_LTRIGGER ))
		{
			if( rl.own_valid && gp_cl->time < rl.own_grab_until && rl.zone_have[RLZ_MAG] && RL_Dist( lpos, rl.zone[RLZ_MAG] ) < vr_rl_mag_radius.value )
			{
				// the magazine that was just ejected is caught in the air
				rl.holding_own = true;
				rl.mag_clear = false;
				RL_Haptic( RLH_LEFT, 1200.0f );
				RL_SetState( RL_HOLDMAG );
			}
			else if( RL_Dist( lpos, pouch ) < vr_rl_pouch_radius.value && RL_Reserve() == 0 && !rl.def->unlimited )
			{
				// nothing left to take
				RL_NoAmmoFeedback();
			}
			else if( RL_Dist( lpos, pouch ) < vr_rl_pouch_radius.value )
			{
				// a new one from the pouch: the one that was ejected is gone
				rl.own_valid = false;
				rl.holding_own = false;
				rl.mag_clear = true;
				RL_Sound( RLE_MAGGRAB );
				RL_Haptic( RLH_LEFT, 1200.0f );
				RL_SetState( RL_HOLDMAG );
			}
		}

		// the ejected magazine that was not caught falls to the floor
		if( rl.own_valid && !rl.holding_own && rl.own_grab_until > 0.0 && gp_cl->time > rl.own_grab_until )
		{
			rl.own_valid = false;
			rl.own_grab_until = 0.0;

			if( rl.zone_have[RLZ_MAG] )
				RL_SoundAt( RLE_MAGDROP, rl.zone[RLZ_MAG] );
		}
		break;

	case RL_HOLDMAG:
	{
		qboolean holding = ( buttons & ( 1 << RLB_LTRIGGER )) != 0;
		qboolean inside = rl.zone_have[RLZ_MAG] && RL_Dist( lpos, rl.zone[RLZ_MAG] ) < vr_rl_mag_radius.value;

		// a magazine you just pulled out of the gun can only go back in after your hand has left the magazine well
		if( !rl.mag_clear && ( !rl.zone_have[RLZ_MAG] || RL_Dist( lpos, rl.zone[RLZ_MAG] ) > vr_rl_mag_radius.value * 1.6f ))
			rl.mag_clear = true;

		if( !rl.mag_clear )
			inside = false;

		if( inside && ( holding || ( released & ( 1 << RLB_LTRIGGER ))))
		{
			// it goes in
			RL_Sound( RLE_MAGIN );
			RL_Haptic( RLH_BOTH, 2000.0f );
			rl.need_release = true;

			if( rl.holding_own && rl.own_valid )
			{
				// the same magazine: it has its rounds again, there is nothing to reload
				RL_RestoreOwnClip();
				rl.bolt_off = 0.0f;
				RL_SetState( RL_READY );
				break;
			}

			rl.own_valid = false;
			rl.holding_own = false;

			if( !rl.was_empty || rl.def->rule == RULE_NONE )
			{
				RL_Finish();
			}
			else
			{
				rl.bolt_off = rl.def->rule == RULE_LOCKED ? RL_Travel() : 0.0f;
				RL_SetState( RL_MAGIN );
			}
		}
		else if( !holding )
		{
			// let go in the air: it falls (and lands with a sound), take another
			if( rl.holding_own )
			{
				rl.own_valid = false;
				rl.holding_own = false;
			}

			RL_StartDrop();
			RL_SetState( RL_NOMAG );
		}
		break;
	}

	case RL_MAGIN:
		if( rl.def->eject_finishes && ( pressed & ( 1 << RLB_B )))
		{
			// the Ruger: the eject button lets the slide go
			RL_Sound( RLE_BOLTFWD );
			RL_Haptic( RLH_RIGHT, 1500.0f );
			RL_Finish();
			break;
		}

		if(( buttons & ( 1 << RLB_LTRIGGER )) && !rl.need_release && rl.zone_have[RLZ_BOLT] && RL_Dist( lpos, rl.zone[RLZ_BOLT] ) < vr_rl_bolt_radius.value )
		{
			RL_Haptic( RLH_LEFT, 800.0f );
			rl.fun_bolt = false;
			rl.bolt_start = rl.bolt_off;
			rl.bolt_back_seen = rl.bolt_off >= RL_Travel() * 0.85f;
			rl.bolt_fwd_sounded = !rl.bolt_back_seen;
			rl.rack_done = rl.bolt_back_seen;
			VectorCopy( lpos, rl.grab_pos );
			RL_SetState( RL_BOLT );
		}
		break;

	case RL_BOLT:
	{
		float travel = RL_Travel(), back;
		vec3_t d;

		// how far has the hand moved backwards along the barrel since the grab
		VectorSubtract( lpos, rl.grab_pos, d );
		back = -DotProduct( d, rl.gun_fwd ) / Q_max( 0.1f, rl.gun_scale );
		rl.bolt_off = bound( 0.0f, rl.bolt_start + back, travel );

		// pulled all the way back, then forward again, then back again ...: every stroke counts, with its sound and its round
		if( rl.bolt_back_seen && rl.bolt_off <= travel * 0.35f )
		{
			rl.bolt_back_seen = false;
			rl.bolt_fwd_sounded = true;
			RL_Sound( RLE_BOLTFWD );
			RL_Haptic( RLH_BOTH, 1500.0f );
		}

		if( !rl.bolt_back_seen && rl.bolt_off >= travel * 0.85f )
		{
			rl.bolt_back_seen = true;
			rl.rack_done = true;
			rl.bolt_fwd_sounded = false;
			RL_Sound( RLE_BOLTBACK );
			RL_Haptic( RLH_BOTH, 1800.0f );

			// a slide pulled back throws a round out of the weapon (the engine takes it out of the weapon, see IN_VRWeaponTick)
			gEngfuncs.Cvar_SetValue( "vr_in_rack", (float)( ++rl.rack_serial ));
		}

		if( !( buttons & ( 1 << RLB_LTRIGGER )))
		{
			if( rl.fun_bolt )
			{
				rl.bolt_off = 0.0f;
				rl.fun_bolt = false;

				if( !rl.bolt_fwd_sounded && rl.bolt_back_seen )
					RL_Sound( RLE_BOLTFWD );

				RL_SetState( RL_READY );
			}
			else if( rl.def->rule == RULE_LOCKED || rl.bolt_off >= travel * 0.85f || rl.rack_done )
			{
				if( !rl.bolt_fwd_sounded )
					RL_Sound( RLE_BOLTFWD );

				RL_Finish();
			}
			else
			{
				rl.bolt_off = 0.0f;
				RL_SetState( RL_MAGIN );
			}
		}
		break;
	}

	case RL_GAME:
		if( RL_LabelHas( rl.obs, "reload" ))
		{
			rl.unseen_since = 0.0;
		}
		else if( gp_cl->time >= rl.game_grace )
		{
			if( !rl.unseen_since )
				rl.unseen_since = gp_cl->time;

			if( gp_cl->time - rl.unseen_since > 0.15 )
				RL_SetState( RL_READY );
		}

		// never hold the weapon longer than a reload can take, and don't jump straight back in
		if( gp_cl->time - rl.game_start > 4.0 )
		{
			rl.ignore_until = gp_cl->time + 3.0;
			RL_SetState( RL_READY );
		}
		break;
	}

	// the game's own reload sounds are hidden while we are busy, and for a moment after
	if( rl.state != RL_READY )
		rl.mute_until = gp_cl->time + 0.6;

	{
		qboolean mute = gp_cl->time < rl.mute_until;

		if( mute != rl.mute_sent )
		{
			rl.mute_sent = mute;
			gEngfuncs.Cvar_SetValue( "vr_rl_mute_on", mute ? 1.0f : 0.0f );
		}
	}

	// what the game must not see
	if( rl.state == RL_READY )
	{
		mask |= 1 << RLB_B;
	}
	else if( rl.state == RL_GAME && vr_rl_instant.value )
	{
		// the game ends its reload at once: the weapon can be shot the moment it can (only the pose is held for the moment it takes)
		mask |= 1 << RLB_B;
	}
	else
	{
		mask |= ( 1 << RLB_RTRIGGER ) | ( 1 << RLB_B );
		noswing = true;
	}

	if( near_gun || rl.twohand )
		mask |= 1 << RLB_LGRIP;

	RL_FireBlockedFeedback( mask, pressed );
	gEngfuncs.Cvar_SetValue( "vr_in_mask", (float)mask );
	gEngfuncs.Cvar_SetValue( "vr_in_noswing", noswing ? 1.0f : 0.0f );
	RL_SetHold( false );

	if( vr_rl_debug.value && gp_cl->time > rl.dbg_next )
	{
		rl.dbg_next = gp_cl->time + 0.5;
		gEngfuncs.Con_Printf( "VR reload: %s%s | left hand to magazine well %.1f, bolt %.1f, pouch %.1f | empty %d | bolt %.1f/%.1f | game anim '%s'\n",
			rl_state_names[rl.state], rl.twohand ? " (two hands)" : "",
			rl.zone_have[RLZ_MAG] ? RL_Dist( lpos, rl.zone[RLZ_MAG] ) : -1.0f,
			rl.zone_have[RLZ_BOLT] ? RL_Dist( lpos, rl.zone[RLZ_BOLT] ) : -1.0f,
			RL_Dist( lpos, pouch ), rl.was_empty, rl.bolt_off, RL_Travel(), rl.obs );
	}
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
	gEngfuncs.Cvar_RegisterVariable( &vr_rl_eject_fx );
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

	if( RL_HandLoaded() && vr_rl_manual.value )
	{
		vec3_t at, gate;
		float gr;

		if( rl.def->shells )
		{
			vec3_t grip;

			RL_GripPoint( grip );
			RL_ShellGate( grip, gate );
			gr = vr_rl_sg_gate_radius.value;
		}
		else
		{
			if( rl.def->rifle )
			{
				RL_RifleBoltPlace( at );
				RL_DrawZone( at, vr_rl_bolt_radius.value, RL_Dist( rl.lhand, at ) < vr_rl_bolt_radius.value, 0.8f, 0.3f, 1.0f );
				VectorMA( at, vr_rl_rf_gate_x.value, rl.gun_fwd, gate );
				VectorMA( gate, vr_rl_rf_gate_y.value, rl.gun_left, gate );
				VectorMA( gate, vr_rl_rf_gate_z.value, rl.gun_up, gate );
				gr = vr_rl_rf_gate_radius.value;
			}
			else
			{
				VectorCopy( rl.zone_have[RLZ_BOLT] ? rl.zone[RLZ_BOLT] : rl.gun_org, at );
				VectorMA( at, vr_rl_rv_gate_x.value, rl.gun_fwd, gate );
				VectorMA( gate, vr_rl_rv_gate_y.value, rl.gun_left, gate );
				VectorMA( gate, vr_rl_rv_gate_z.value, rl.gun_up, gate );
				gr = vr_rl_rv_gate_radius.value;
			}
		}

		RL_DrawZone( gate, gr, RL_Dist( rl.lhand, gate ) < gr, 0.2f, 0.6f, 1.0f );

		if( rl.pouch_valid )
			RL_DrawZone( rl.pouch_pos, vr_rl_pouch_radius.value, RL_Dist( rl.lhand, rl.pouch_pos ) < vr_rl_pouch_radius.value, 1.0f, 0.55f, 0.1f );
	}
	else if( rl.def && rl.def->reload && vr_rl_manual.value )
	{
		if( rl.zone_have[RLZ_MAG] )
			RL_DrawZone( rl.zone[RLZ_MAG], vr_rl_mag_radius.value, RL_Dist( rl.lhand, rl.zone[RLZ_MAG] ) < vr_rl_mag_radius.value, 0.2f, 0.6f, 1.0f );

		if( rl.def->rule != RULE_NONE && rl.zone_have[RLZ_BOLT] )
			RL_DrawZone( rl.zone[RLZ_BOLT], vr_rl_bolt_radius.value, RL_Dist( rl.lhand, rl.zone[RLZ_BOLT] ) < vr_rl_bolt_radius.value, 0.8f, 0.3f, 1.0f );

		if( rl.pouch_valid )
			RL_DrawZone( rl.pouch_pos, vr_rl_pouch_radius.value, RL_Dist( rl.lhand, rl.pouch_pos ) < vr_rl_pouch_radius.value, 1.0f, 0.55f, 0.1f );
	}
}
