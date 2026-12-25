/*
gl_vr_input.c - SteamVR controller polling (legacy controller state)
Cry of Fear VR project, milestone 2: walk, turn, press buttons.
Copyright (C) 2026 contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

The controller state is published into engine cvars (vr_in_*), which the engine reads in
engine/client/input/in_vr.c. The renderer DLL cannot call the engine's input code directly.
*/
#include "gl_vr.h"
#include "xash3d_mathlib.h"

#define OPENVR_API_NODLL
#include <stdint.h>
#include <stdbool.h>
#include "openvr_capi.h"

#define VR_DEVICE_INVALID	0xFFFFFFFFu
#define VR_ROLE_LEFT		1
#define VR_ROLE_RIGHT		2
#define VR_STICK_DEADZONE	0.2f

// button ids as SteamVR reports them for Touch controllers in legacy mode
#define VR_BTN( id )		(1ULL << ( id ))
#define VR_BTN_APPMENU		1	// B / Y
#define VR_BTN_GRIP		2
#define VR_BTN_A		7	// A / X
#define VR_BTN_STICK		32	// thumbstick click (axis 0)
#define VR_BTN_TRIGGER		33

// bit layout of vr_in_buttons (must match engine/client/input/in_vr.c)
enum
{
	VRB_RTRIGGER = 0, VRB_LTRIGGER, VRB_RGRIP, VRB_LGRIP, VRB_A, VRB_B, VRB_X, VRB_Y, VRB_LSTICK, VRB_RSTICK
};

static uint32_t vr_devices[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };	// left, right

uint32_t VR_InputGetDevice( int hand )
{
	return vr_devices[hand & 1];
}

static CVAR_DEFINE_AUTO( vr_input_debug, "0", 0, "print raw controller button masks when they change" );

// Overrides for controllers that report themselves in a way that is not understood (-1 = work it out, see VR_ControllerLayout).
// They are the numbers vr_input_info prints
static CVAR_DEFINE_AUTO( vr_in_axis_stick, "-1", FCVAR_ARCHIVE, "which controller axis (0-4) is the thumbstick. -1 = find out from the controller" );
static CVAR_DEFINE_AUTO( vr_in_axis_trigger, "-1", FCVAR_ARCHIVE, "which controller axis (0-4) is the trigger. -1 = find out from the controller" );
static CVAR_DEFINE_AUTO( vr_in_axis_grip, "-1", FCVAR_ARCHIVE, "which controller axis (0-4) is the grip. -1 = find out from the controller" );
static CVAR_DEFINE_AUTO( vr_in_btn_a, "-1", FCVAR_ARCHIVE, "SteamVR button number of the A / X button. -1 = 7" );
static CVAR_DEFINE_AUTO( vr_in_btn_b, "-1", FCVAR_ARCHIVE, "SteamVR button number of the B / Y button. -1 = 1" );

// Valve Index controllers only (these do nothing for any other controller)
static CVAR_DEFINE_AUTO( vr_index_trackpad, "0", FCVAR_ARCHIVE, "Valve Index: 0 = the trackpads do nothing (only the thumbsticks move and turn you). 1 = the left trackpad moves you too when the left thumbstick is not touched" );
static CVAR_DEFINE_AUTO( vr_index_sprint, "0", FCVAR_ARCHIVE, "Valve Index: what sprints. 0 = a click of the left thumbstick, 1 = pushing the left thumbstick all the way forward, 2 = a click of the left trackpad, 3 = nothing" );
static CVAR_DEFINE_AUTO( vr_index_sprint_push, "0.98", FCVAR_ARCHIVE, "Valve Index: how far forward the left thumbstick has to be pushed to sprint when vr_index_sprint is 1 (0.5..1)" );
static CVAR_DEFINE_AUTO( vr_haptic_strength, "1", FCVAR_ARCHIVE, "controller vibration: 0 = off, 1 = normal, up to 2 = longer and stronger" );
static CVAR_DEFINE_AUTO( vr_index_grip, "0.4", FCVAR_ARCHIVE, "Valve Index: how far the grip has to be squeezed to count (0.1..1). It lets go a little below that" );
static CVAR_DEFINE_AUTO( vr_index_a_grip, "0", FCVAR_ARCHIVE, "Valve Index: 1 = the A button (SteamVR calls it the grip button) counts as a grip squeeze, and not as A. For a controller where squeezing the grip only shows up as that button" );

/*
===============
The layout of a controller

This reads the controllers the way SteamVR's old (legacy) interface gives them: five axes and a mask of buttons. That interface is not the
raw hardware: SteamVR turns every kind of controller into it with a legacy binding of its own, so what is on which axis and which button is
different for every kind of controller (the numbers below are from Valve's openvr.h: EVRButtonId, EVRControllerAxisType, ETrackedDeviceProperty).

Touch controllers (the Quest): thumbstick on axis 0, trigger on 1, grip on 2. A = button 7, B / Y = button 1 (ApplicationMenu), grip = button 2,
the click of axis n is button 32 + n.

Valve Index controllers ("Knuckles"): a trackpad on axis 0, the trigger on axis 1, the grip squeeze on axis 2 and the thumbstick on axis 3.
The face buttons are named k_EButton_IndexController_A = k_EButton_Grip (2!), k_EButton_IndexController_B = k_EButton_ApplicationMenu (1) and the
thumbstick click k_EButton_IndexController_JoyStick = k_EButton_Axis3 (35). The A button is the legacy "grip" button, so read as a Touch
controller the A button was a grip and the trackpad was the thumbstick.

Every controller can say what its axes are (Prop_Axis0Type ... Prop_Axis4Type: 1 trackpad, 2 joystick, 3 trigger), so the layout is read from
the controller instead of assumed:
	the stick    = the first joystick axis, or when there is none (Vive wands) the trackpad
	the trigger  = the first trigger axis
	the grip     = the second trigger axis
	an Index controller (its model name says so) has its A on button 2, its B on button 1, and the grip only from its axis
A controller that does not say anything keeps the layout of the Touch controllers, which is exactly what was read before.
===============
*/
#define VR_PROP_MODEL_NUMBER		1001	// Prop_ModelNumber_String
#define VR_PROP_RENDER_MODEL		1003	// Prop_RenderModelName_String
#define VR_PROP_SUPPORTED_BUTTONS	3001	// Prop_SupportedButtons_Uint64
#define VR_PROP_AXIS0_TYPE		3002	// Prop_Axis0Type_Int32 ... Axis4 = 3006

typedef struct
{
	uint32_t	dev;
	int		stick, trigger, grip, pad;
	int		types[5];
	qboolean	valid, knuckles;
	char		model[64], render[96];
} vr_layout_t;

static vr_layout_t vr_layout[2];

static void VR_ControllerLayout( struct VR_IVRSystem_FnTable *sys, int hand, uint32_t dev )
{
	vr_layout_t *c = &vr_layout[hand];
	int i, joy = -1, pad = -1, trig = -1, grip = -1;
	qboolean told = false;

	if( c->valid && c->dev == dev )
		return;

	memset( c, 0, sizeof( *c ));
	c->dev = dev;

	for( i = 0; i < 5; i++ )
	{
		ETrackedPropertyError err = (ETrackedPropertyError)0;
		int t = sys->GetInt32TrackedDeviceProperty( dev, (ETrackedDeviceProperty)( VR_PROP_AXIS0_TYPE + i ), &err );

		c->types[i] = ( err == 0 ) ? t : -1;

		if( err != 0 )
			continue;

		if( t != 0 )
			told = true;

		if( t == 2 && joy < 0 ) joy = i;
		else if( t == 1 && pad < 0 ) pad = i;
		else if( t == 3 )
		{
			if( trig < 0 ) trig = i;
			else if( grip < 0 ) grip = i;
		}
	}

	// what kind of controller: the names it gives itself
	{
		ETrackedPropertyError err = (ETrackedPropertyError)0;
		char both[160], lower[160];

		sys->GetStringTrackedDeviceProperty( dev, (ETrackedDeviceProperty)VR_PROP_MODEL_NUMBER, c->model, sizeof( c->model ), &err );
		sys->GetStringTrackedDeviceProperty( dev, (ETrackedDeviceProperty)VR_PROP_RENDER_MODEL, c->render, sizeof( c->render ), &err );

		Q_snprintf( both, sizeof( both ), "%s %s", c->model, c->render );
		Q_strnlwr( both, lower, sizeof( lower ));

		c->knuckles = ( Q_strstr( lower, "knuckles" ) || Q_strstr( lower, "knu_" ) || Q_strstr( lower, "indexcontroller" ) || Q_strstr( lower, "valve index" )) ? true : false;
	}

	// a controller without a thumbstick (a Vive wand) has the trackpad for it
	if( joy < 0 )
		joy = pad;

	// a controller that said nothing: the layout of its kind (the Index controllers: trackpad 0, trigger 1, grip 2, thumbstick 3)
	if( !told )
	{
		joy = c->knuckles ? 3 : 0;
		trig = 1;
		grip = 2;
	}

	// an Index controller is the same on every PC: trackpad 0, trigger 1, grip squeeze 2, thumbstick 3. Its reported axis types are not
	// always filled in, and then the trackpad (the first axis that looks like a stick) was taken for the thumbstick: it moved you, and
	// its click was the sprint
	if( c->knuckles )
	{
		joy = 3;
		trig = 1;
		grip = 2;
	}

	// never "no axis": that would read button 31, which is not a controller button at all
	if( joy < 0 ) joy = 0;
	if( trig < 0 ) trig = 1;
	if( grip < 0 ) grip = 2;

	// what the player set by hand
	if( vr_in_axis_stick.value >= 0.0f ) joy = bound( 0, (int)vr_in_axis_stick.value, 4 );
	if( vr_in_axis_trigger.value >= 0.0f ) trig = bound( 0, (int)vr_in_axis_trigger.value, 4 );
	if( vr_in_axis_grip.value >= 0.0f ) grip = bound( 0, (int)vr_in_axis_grip.value, 4 );

	c->stick = joy;
	c->trigger = trig;
	c->grip = grip;
	c->pad = pad;
	c->valid = true;

	gEngfuncs.Con_Printf( "VR input: %s controller '%s' / '%s'%s: stick on axis %d, trigger on axis %d, grip on axis %d%s (axis types %d %d %d %d %d)\n",
		hand ? "right" : "left", c->model, c->render, c->knuckles ? " (Valve Index layout: A = button 2, B = button 1)" : "",
		c->stick, c->trigger, c->grip, told ? "" : " (it did not say, the layout of its kind is used)",
		c->types[0], c->types[1], c->types[2], c->types[3], c->types[4] );
}

static float VR_AxisX( const VRControllerState_t *st, int axis )
{
	return ( axis >= 0 && axis < 5 ) ? st->rAxis[axis].x : 0.0f;
}

static void VR_AxisXY( const VRControllerState_t *st, int axis, float *x, float *y )
{
	if( axis >= 0 && axis < 5 )
	{
		*x = st->rAxis[axis].x;
		*y = st->rAxis[axis].y;
	}
	else *x = *y = 0.0f;
}

// vr_input_info: what the controllers say about themselves and what this mod makes of it, to send in a bug report
static void VR_InputInfo_f( void )
{
	struct VR_IVRSystem_FnTable *sys = (struct VR_IVRSystem_FnTable *)VR_GetSystemTable();
	int hand;

	if( !sys )
	{
		gEngfuncs.Con_Printf( "VR is not running.\n" );
		return;
	}

	for( hand = 0; hand < 2; hand++ )
	{
		uint32_t dev = vr_devices[hand];
		ETrackedPropertyError err = (ETrackedPropertyError)0;
		unsigned long long mask;
		const vr_layout_t *c = &vr_layout[hand];

		if( dev == VR_DEVICE_INVALID )
		{
			gEngfuncs.Con_Printf( "%s: no controller\n", hand ? "right" : "left" );
			continue;
		}

		vr_layout[hand].valid = false;	// look again
		VR_ControllerLayout( sys, hand, dev );
		mask = (unsigned long long)sys->GetUint64TrackedDeviceProperty( dev, (ETrackedDeviceProperty)VR_PROP_SUPPORTED_BUTTONS, &err );

		gEngfuncs.Con_Printf( "%s controller: model '%s', render model '%s'%s\n  axis types (0 none, 1 trackpad, 2 joystick, 3 trigger, -1 unknown): %d %d %d %d %d\n  supported buttons mask: %llx\n  used: stick axis %d, trigger axis %d, grip axis %d, A button %d, B button %d\n",
			hand ? "right" : "left", c->model, c->render, c->knuckles ? " (Valve Index layout)" : "",
			c->types[0], c->types[1], c->types[2], c->types[3], c->types[4],
			mask, c->stick, c->trigger, c->grip,
			vr_in_btn_a.value >= 0.0f ? (int)vr_in_btn_a.value : ( c->knuckles ? 2 : VR_BTN_A ),
			vr_in_btn_b.value >= 0.0f ? (int)vr_in_btn_b.value : VR_BTN_APPMENU );
	}

	gEngfuncs.Con_Printf( "Turn on vr_input_debug 1 and press every button and move every stick: each line shows the raw buttons and axes.\n" );
}

void VR_InputInitCvars( void )
{
	gEngfuncs.Cvar_RegisterVariable( &vr_input_debug );
	gEngfuncs.Cvar_RegisterVariable( &vr_haptic_strength );
	gEngfuncs.Cvar_RegisterVariable( &vr_in_axis_stick );
	gEngfuncs.Cvar_RegisterVariable( &vr_in_axis_trigger );
	gEngfuncs.Cvar_RegisterVariable( &vr_in_axis_grip );
	gEngfuncs.Cvar_RegisterVariable( &vr_in_btn_a );
	gEngfuncs.Cvar_RegisterVariable( &vr_in_btn_b );
	gEngfuncs.Cvar_RegisterVariable( &vr_index_trackpad );
	gEngfuncs.Cvar_RegisterVariable( &vr_index_sprint );
	gEngfuncs.Cvar_RegisterVariable( &vr_index_sprint_push );
	gEngfuncs.Cvar_RegisterVariable( &vr_index_grip );
	gEngfuncs.Cvar_RegisterVariable( &vr_index_a_grip );
	gEngfuncs.Cmd_AddCommand( "vr_input_info", VR_InputInfo_f, "print what the controllers say about their buttons and sticks (for a bug report)" );
}

static void VR_Stick( float x, float y, float *ox, float *oy )
{
	float len = sqrt( x * x + y * y );

	if( len < VR_STICK_DEADZONE )
	{
		*ox = *oy = 0.0f;
		return;
	}

	// rescale so output ramps from 0 at the deadzone edge to 1 at full deflection
	len = Q_min( 1.0f, ( len - VR_STICK_DEADZONE ) / ( 1.0f - VR_STICK_DEADZONE )) / len;
	*ox = x * len;
	*oy = y * len;
}

// The grip of an Index controller: a squeeze past vr_index_grip (it lets go a little lower, so it does not flicker), the click of the
// squeeze axis, or the A button when vr_index_a_grip says so. SteamVR calls the A button the "grip" button (button 2), so when the grip
// is being squeezed that button does not count as A
static void VR_IndexButtons( const VRControllerState_t *st, const vr_layout_t *c, int hand, qboolean *grip, qboolean *a )
{
	static qboolean held[2];
	float thr = bound( 0.1f, vr_index_grip.value, 1.0f ), sq = VR_AxisX( st, c->grip );
	qboolean bit2 = ( st->ulButtonPressed & VR_BTN( VR_BTN_GRIP )) != 0;
	qboolean click = ( st->ulButtonPressed & VR_BTN( 32 + c->grip )) != 0;
	qboolean squeezed = held[hand] ? ( sq > thr * 0.65f ) : ( sq > thr );

	squeezed = squeezed || click;
	held[hand] = squeezed;

	*grip = squeezed || ( vr_index_a_grip.value && bit2 );
	*a = bit2 && !vr_index_a_grip.value && !squeezed && sq < 0.15f;
}

void VR_InputPoll( float head_yaw_relative, float head_pitch, qboolean physical_crouch )
{
	struct VR_IVRSystem_FnTable *sys = (struct VR_IVRSystem_FnTable *)VR_GetSystemTable();
	VRControllerState_t left, right;
	TrackedDeviceIndex_t li, ri;
	qboolean haveLeft = false, haveRight = false;
	int buttons = 0, clicks = 0;	// clicks: 1 = left thumbstick clicked, 2 = right
	float mx = 0, my = 0, tx = 0, ty = 0;
	static uint64_t last_l, last_r;

	if( !sys )
		return;

	// vibrations asked for with the cvar vr_in_haptic: 100 * hand (0 left, 1 right, 2 both) + number of pulses. vr_in_haptic_len
	// (600 .. 3999) says how strong. One SteamVR pulse lasts less than 4 thousandths of a second and can hardly be felt, so each
	// pulse asked for here is a short buzz: the controller is pulsed again every frame until its time is over
	{
		static cvar_t *req;
		static int pending, pulse_hand;
		static double next_pulse, buzz_until[2];
		static int buzz_power[2];
		double now = gp_host ? gp_host->realtime : 0.0;
		float amount = bound( 0.0f, vr_haptic_strength.value, 2.0f );
		int h;

		if( !req ) req = gEngfuncs.pfnGetCvarPointer( "vr_in_haptic" );

		if( req && req->value >= 1.0f )
		{
			int v = (int)req->value;

			gEngfuncs.Cvar_SetValue( "vr_in_haptic", 0.0f );
			pulse_hand = bound( 0, v / 100, 2 );	// 2 = both hands

			// the left hand is on the weapon: it feels what the right hand feels (shots, text messages...)
			if( pulse_hand == 1 && VR_LeftGripping( ))
				pulse_hand = 2;
			pending = bound( 1, v % 100, 8 );
			next_pulse = 0.0;
		}

		if( pending > 0 && now >= next_pulse )
		{
			static cvar_t *lenvar;
			float len = 1800.0f;
			double dur;
			int power;

			if( !lenvar ) lenvar = gEngfuncs.pfnGetCvarPointer( "vr_in_haptic_len" );
			if( lenvar ) len = bound( 100.0f, lenvar->value, 3999.0f );

			dur = bound( 0.025, len * 0.000035, 0.14 ) * amount;	// 30 .. 140 ms
			power = (int)bound( 0.0f, ( 1800.0f + len * 0.6f ) * amount, 3999.0f );

			for( h = 0; h < 2; h++ )
			{
				if( pulse_hand != 2 && pulse_hand != h )
					continue;

				// a weaker one does not cut a stronger one short
				if( now >= buzz_until[h] )
					buzz_power[h] = power;
				else buzz_power[h] = Q_max( buzz_power[h], power );

				buzz_until[h] = Q_max( buzz_until[h], now + dur );
			}

			pending--;
			next_pulse = now + 0.2;
		}

		for( h = 0; h < 2; h++ )
		{
			if( now < buzz_until[h] && buzz_power[h] > 0 && vr_devices[h] != VR_DEVICE_INVALID )
				sys->TriggerHapticPulse( vr_devices[h], 0, (unsigned short)buzz_power[h] );
		}
	}

	memset( &left, 0, sizeof( left ));
	memset( &right, 0, sizeof( right ));

	li = sys->GetTrackedDeviceIndexForControllerRole( (ETrackedControllerRole)VR_ROLE_LEFT );
	ri = sys->GetTrackedDeviceIndexForControllerRole( (ETrackedControllerRole)VR_ROLE_RIGHT );

	vr_devices[0] = li;
	vr_devices[1] = ri;

	if( li != VR_DEVICE_INVALID )
		haveLeft = sys->GetControllerState( li, &left, sizeof( left ));

	if( ri != VR_DEVICE_INVALID )
		haveRight = sys->GetControllerState( ri, &right, sizeof( right ));

	if( vr_input_debug.value && ( left.ulButtonPressed != last_l || right.ulButtonPressed != last_r ))
	{
		gEngfuncs.Con_Printf( "VR input: L %s mask %llx axes 0:%.2f,%.2f 1:%.2f,%.2f 2:%.2f,%.2f 3:%.2f,%.2f | R %s mask %llx axes 0:%.2f,%.2f 1:%.2f,%.2f 2:%.2f,%.2f 3:%.2f,%.2f\n",
			haveLeft ? "ok" : "none", (unsigned long long)left.ulButtonPressed, left.rAxis[0].x, left.rAxis[0].y, left.rAxis[1].x, left.rAxis[1].y, left.rAxis[2].x, left.rAxis[2].y, left.rAxis[3].x, left.rAxis[3].y,
			haveRight ? "ok" : "none", (unsigned long long)right.ulButtonPressed, right.rAxis[0].x, right.rAxis[0].y, right.rAxis[1].x, right.rAxis[1].y, right.rAxis[2].x, right.rAxis[2].y, right.rAxis[3].x, right.rAxis[3].y );
		last_l = left.ulButtonPressed;
		last_r = right.ulButtonPressed;
	}

	{
		int abit_over = vr_in_btn_a.value >= 0.0f ? bound( 0, (int)vr_in_btn_a.value, 63 ) : -1;
		int bbit = vr_in_btn_b.value >= 0.0f ? bound( 0, (int)vr_in_btn_b.value, 63 ) : VR_BTN_APPMENU;

		if( haveRight )
		{
			const vr_layout_t *c;
			float x, y;

			VR_ControllerLayout( sys, 1, ri );
			c = &vr_layout[1];

			// (an Index controller: its A button is the legacy grip button, so the grip is only read from its axis)
			if(( right.ulButtonPressed & VR_BTN( 32 + c->trigger )) || VR_AxisX( &right, c->trigger ) > 0.6f ) buttons |= 1 << VRB_RTRIGGER;
			if( c->knuckles )
			{
				qboolean g, a;

				VR_IndexButtons( &right, c, 1, &g, &a );

				if( g ) buttons |= 1 << VRB_RGRIP;
				if( a || ( abit_over >= 0 && abit_over != VR_BTN_GRIP && ( right.ulButtonPressed & VR_BTN( abit_over )))) buttons |= 1 << VRB_A;
			}
			else
			{
				if(( right.ulButtonPressed & VR_BTN( VR_BTN_GRIP )) || VR_AxisX( &right, c->grip ) > 0.6f ) buttons |= 1 << VRB_RGRIP;
				if( right.ulButtonPressed & VR_BTN( abit_over >= 0 ? abit_over : VR_BTN_A )) buttons |= 1 << VRB_A;
			}
			if( right.ulButtonPressed & VR_BTN( bbit )) buttons |= 1 << VRB_B;
			if( right.ulButtonPressed & VR_BTN( 32 + c->stick )) buttons |= 1 << VRB_RSTICK, clicks |= 2;
			VR_AxisXY( &right, c->stick, &x, &y );
			VR_Stick( x, y, &tx, &ty );
		}

		if( haveLeft )
		{
			const vr_layout_t *c;
			float x, y;

			VR_ControllerLayout( sys, 0, li );
			c = &vr_layout[0];

			{
				// the left trigger takes hold at a lighter pull than the right one shoots at, and lets go lower: grabbing a pump, a bolt or a
				// round should not need a hard squeeze (the click of the trigger button alone is a hard pull)
				static qboolean lt_held;
				float lt = VR_AxisX( &left, c->trigger );

				lt_held = ( lt > ( lt_held ? 0.25f : 0.45f ));

				if(( left.ulButtonPressed & VR_BTN( 32 + c->trigger )) || lt_held ) buttons |= 1 << VRB_LTRIGGER;
			}
			if( c->knuckles )
			{
				qboolean g, a;

				VR_IndexButtons( &left, c, 0, &g, &a );

				if( g ) buttons |= 1 << VRB_LGRIP;
				if( a || ( abit_over >= 0 && abit_over != VR_BTN_GRIP && ( left.ulButtonPressed & VR_BTN( abit_over )))) buttons |= 1 << VRB_X;
			}
			else
			{
				if(( left.ulButtonPressed & VR_BTN( VR_BTN_GRIP )) || VR_AxisX( &left, c->grip ) > 0.6f ) buttons |= 1 << VRB_LGRIP;
				if( left.ulButtonPressed & VR_BTN( abit_over >= 0 ? abit_over : VR_BTN_A )) buttons |= 1 << VRB_X;
			}

			if( left.ulButtonPressed & VR_BTN( bbit )) buttons |= 1 << VRB_Y;
			if( left.ulButtonPressed & VR_BTN( 32 + c->stick )) clicks |= 1;
			VR_AxisXY( &left, c->stick, &x, &y );
			VR_Stick( x, y, &mx, &my );

			if( c->knuckles )
			{
				// the left thumbstick walks. The trackpad does nothing unless asked (the thumb rests on it by accident), and what
				// sprints is chosen: the click of the stick, a full push forward, or the click of the trackpad
				int mode = bound( 0, (int)vr_index_sprint.value, 3 );
				qboolean sprint = false;

				if( vr_index_trackpad.value && mx == 0.0f && my == 0.0f && c->pad >= 0 && c->pad != c->stick )
				{
					VR_AxisXY( &left, c->pad, &x, &y );
					VR_Stick( x, y, &mx, &my );
				}

				if( mode == 0 ) sprint = ( left.ulButtonPressed & VR_BTN( 32 + c->stick )) != 0;
				else if( mode == 1 ) sprint = my > 0.0f && y >= bound( 0.5f, vr_index_sprint_push.value, 1.0f );
				else if( mode == 2 ) sprint = ( left.ulButtonPressed & VR_BTN( 32 + ( c->pad >= 0 ? c->pad : 0 ))) != 0;

				if( sprint ) buttons |= 1 << VRB_LSTICK;
			}
			else if( left.ulButtonPressed & VR_BTN( 32 + c->stick ))
			{
				buttons |= 1 << VRB_LSTICK;
			}
		}
	}

	// both stick clicks together: recenter (and neither of them counts as sprint / reload then)
	{
		static qboolean was_both;
		qboolean both = ( clicks == 3 );

		if( both && !was_both )
			gEngfuncs.Cbuf_AddText( "vr_recenter\n" );

		if( both )
			buttons &= ~(( 1 << VRB_LSTICK ) | ( 1 << VRB_RSTICK ));

		was_both = both;
	}

	// raw sticks. the engine decides how to rotate them (see vr_aim_gaze in in_vr.c)
	gEngfuncs.Cvar_SetValue( "vr_in_move_fwd", my );
	gEngfuncs.Cvar_SetValue( "vr_in_move_side", mx );
	gEngfuncs.Cvar_SetValue( "vr_in_turn", tx );
	gEngfuncs.Cvar_SetValue( "vr_in_stick_y", ty );
	gEngfuncs.Cvar_SetValue( "vr_in_head_yaw", head_yaw_relative );
	gEngfuncs.Cvar_SetValue( "vr_in_head_pitch", head_pitch );
	gEngfuncs.Cvar_SetValue( "vr_in_crouch", physical_crouch ? 1.0f : 0.0f );
	gEngfuncs.Cvar_SetValue( "vr_in_buttons", (float)buttons );
	gEngfuncs.Cvar_SetValue( "vr_in_active", ( haveLeft || haveRight ) ? 1.0f : 0.0f );
}
