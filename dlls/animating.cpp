/***
*
*	Copyright (c) 1996-2001, Valve LLC. All rights reserved.
*	
*	This product contains software technology licensed from Id 
*	Software, Inc. ("Id Technology").  Id Technology (c) 1996 Id Software, Inc. 
*	All Rights Reserved.
*
*   Use, distribution, and modification of this source code and/or resulting
*   object code is restricted to non-commercial enhancements to products from
*   Valve LLC.  All other use, distribution, or modification is prohibited
*   without written permission from Valve LLC.
*
****/
/*

===== monsters.cpp ========================================================

  Monster-related utility code

*/

#include "extdll.h"
#include "util.h"
#include "cbase.h"
#include "animation.h"
#include "saverestore.h"

#define MAX_ANIMTIME_INTERVAL 0.2

#define clamp( val, min, max ) ( ((val) > (max)) ? (max) : ( ((val) < (min)) ? (min) : (val) ) )

TYPEDESCRIPTION CBaseAnimating::m_SaveData[] =
	{
		DEFINE_FIELD(CBaseMonster, m_flFrameRate, FIELD_FLOAT),
		DEFINE_FIELD(CBaseMonster, m_flGroundSpeed, FIELD_FLOAT),
		DEFINE_FIELD(CBaseMonster, m_flLastEventCheck, FIELD_FLOAT),
		DEFINE_FIELD(CBaseMonster, m_fSequenceFinished, FIELD_BOOLEAN),
		DEFINE_FIELD(CBaseMonster, m_fSequenceLoops, FIELD_BOOLEAN),
		DEFINE_FIELD(CBaseAnimating, m_flPrevAnimTime, FIELD_TIME),
};

IMPLEMENT_SAVERESTORE(CBaseAnimating, CBaseDelay);


float CBaseAnimating::GetAnimTimeInterval(void)
{
	float flInterval;
	if (pev->animtime < gpGlobals->time)
	{
		// estimate what it'll be this frame
		flInterval = clamp(gpGlobals->time - pev->animtime, 0, MAX_ANIMTIME_INTERVAL);
	}
	else
	{
		// report actual
		flInterval = clamp(pev->animtime - m_flPrevAnimTime, 0, MAX_ANIMTIME_INTERVAL);
	}
	return flInterval;
}

//=========================================================
// StudioFrameAdvance - advance the animation frame up some interval (default 0.1) into the future
//=========================================================
//float CBaseAnimating::StudioFrameAdvance(float flInterval)
void CBaseAnimating::StudioFrameAdvance(void)
{
	//if (flInterval == 0.0)
	if (!m_flPrevAnimTime)
	{
		m_flPrevAnimTime = pev->animtime;
	}

	// Time since last animation
	float flInterval = gpGlobals->time - pev->animtime;
	flInterval = clamp(flInterval, 0, MAX_ANIMTIME_INTERVAL);

	if (flInterval <= 0.001)
	{
		//ALERT(at_aiconsole, "%s : %s : %5.3f (skip)\n", STRING(pev->classname), GetSequenceName( m_nSequence ), pev->frame );
		return;
	}

	// Latch prev
	m_flPrevAnimTime = pev->animtime;
	// Set current
	pev->animtime = gpGlobals->time;
	// Drive frame
	pev->frame += flInterval * m_flFrameRate * pev->framerate;

	if (pev->frame < 0.0 || pev->frame >= 256.0)
	{
		if (m_fSequenceLoops)
			pev->frame -= (int)(pev->frame / 256.0) * 256.0;
		else
			pev->frame = (pev->frame < 0.0) ? 0 : 256;
		m_fSequenceFinished = true; // just in case it wasn't caught in GetEvents
	}
}

//=========================================================
// LookupActivity
//=========================================================
int CBaseAnimating::LookupActivity(int activity)
{
	ASSERT(activity != 0);
	void* pmodel = GET_MODEL_PTR(ENT(pev));

	return ::LookupActivity(pmodel, pev, activity);
}

//=========================================================
// LookupActivityHeaviest
//
// Get activity with highest 'weight'
//
//=========================================================
int CBaseAnimating::LookupActivityHeaviest(int activity)
{
	void* pmodel = GET_MODEL_PTR(ENT(pev));

	return ::LookupActivityHeaviest(pmodel, pev, activity);
}

//=========================================================
//=========================================================
int CBaseAnimating::LookupSequence(const char* label)
{
	void* pmodel = GET_MODEL_PTR(ENT(pev));

	return ::LookupSequence(pmodel, label);
}

const char *CBaseAnimating::GetSequenceName(int iSequence)
{
	void *pmodel = GET_MODEL_PTR(edict());

	if (iSequence == -1)
	{
		return "Not Found!";
	}

	if (!pmodel)
		return "No model!";

	return ::GetSequenceName(pmodel, iSequence);
}




//=========================================================
//=========================================================
void CBaseAnimating::ResetSequenceInfo()
{
	void* pmodel = GET_MODEL_PTR(ENT(pev));

	GetSequenceInfo(pmodel, pev, &m_flFrameRate, &m_flGroundSpeed);
	m_fSequenceLoops = ((GetSequenceFlags() & STUDIO_LOOPING) != 0);
	//pev->animtime = gpGlobals->time;
	pev->framerate = 1.0;
	m_fSequenceFinished = false;
	//m_flLastEventCheck = gpGlobals->time;
	m_flLastEventCheck = 0;
}



//=========================================================
//=========================================================
int CBaseAnimating::GetSequenceFlags()
{
	void* pmodel = GET_MODEL_PTR(ENT(pev));

	return ::GetSequenceFlags(pmodel, pev);
}

//=========================================================
// DispatchAnimEvents
//=========================================================
void CBaseAnimating::DispatchAnimEvents(void)
{
	MonsterEvent_t event;

	void* pmodel = GET_MODEL_PTR(ENT(pev));

	if (!pmodel)
	{
		ALERT(at_aiconsole, "Gibbed monster is thinking!\n");
		return;
	}

	// don't fire events if the framerate is 0, and skip this altogether if there are no events
	if (pev->framerate == 0.0 /*|| pstudiohdr->pSeqdesc( m_nSequence )->numevents == 0*/)
	{
		return;
	}

	// look from when it last checked to some short time in the future	
	float flStart = m_flLastEventCheck;
	float flEnd = pev->frame;

	if (!m_fSequenceLoops && m_fSequenceFinished)
	{
		// This magic number here is necessary to fix
		// events on last frame getting skipped. 
		// To do so we go slightly further in the animation range so monster catches it before current think is over
		// Valve sets flEnd to 1.01 here
		// so we do the same but in Goldsrc's frame cycle range
		flEnd = 258.5f;
	}
	m_flLastEventCheck = flEnd;

	// FIXME: does not handle negative framerates!
	int index = 0;

	while ((index = GetAnimationEvent(pmodel, pev, &event, flStart, flEnd, index)) != 0)
	{
		HandleAnimEvent(&event);
	}
}


//=========================================================
//=========================================================
float CBaseAnimating::SetBoneController(int iController, float flValue)
{
	void* pmodel = GET_MODEL_PTR(ENT(pev));

	return SetController(pmodel, pev, iController, flValue);
}

//=========================================================
//=========================================================
void CBaseAnimating::InitBoneControllers()
{
	void* pmodel = GET_MODEL_PTR(ENT(pev));

	SetController(pmodel, pev, 0, 0.0);
	SetController(pmodel, pev, 1, 0.0);
	SetController(pmodel, pev, 2, 0.0);
	SetController(pmodel, pev, 3, 0.0);
}

//=========================================================
//=========================================================
float CBaseAnimating::SetBlending(int iBlender, float flValue)
{
	void* pmodel = GET_MODEL_PTR(ENT(pev));

	return ::SetBlending(pmodel, pev, iBlender, flValue);
}

//=========================================================
//=========================================================
void CBaseAnimating::GetBonePosition(int iBone, Vector& origin, Vector& angles)
{
	GET_BONE_POSITION(ENT(pev), iBone, origin, angles);
}

//=========================================================
//=========================================================
void CBaseAnimating::GetAttachment(int iAttachment, Vector& origin, Vector& angles)
{
	GET_ATTACHMENT(ENT(pev), iAttachment, origin, angles);
}

//=========================================================
//=========================================================
int CBaseAnimating::FindTransition(int iEndingSequence, int iGoalSequence, int* piDir)
{
	void* pmodel = GET_MODEL_PTR(ENT(pev));

	if (piDir == NULL)
	{
		int iDir;
		int sequence = ::FindTransition(pmodel, iEndingSequence, iGoalSequence, &iDir);
		if (iDir != 1)
			return -1;
		else
			return sequence;
	}

	return ::FindTransition(pmodel, iEndingSequence, iGoalSequence, piDir);
}

//=========================================================
//=========================================================
void CBaseAnimating::GetAutomovement(Vector& origin, Vector& angles, float flInterval)
{
}

void CBaseAnimating::SetBodygroup(int iGroup, int iValue)
{
	::SetBodygroup(GET_MODEL_PTR(ENT(pev)), pev, iGroup, iValue);
}

int CBaseAnimating::GetBodygroup(int iGroup)
{
	return ::GetBodygroup(GET_MODEL_PTR(ENT(pev)), pev, iGroup);
}


bool CBaseAnimating::ExtractBbox(int sequence, float* mins, float* maxs)
{
	return ::ExtractBbox(GET_MODEL_PTR(ENT(pev)), sequence, mins, maxs);
}

//=========================================================
//=========================================================

void CBaseAnimating::SetSequenceBox()
{
	Vector mins, maxs;

	// Get sequence bbox
	if (ExtractBbox(pev->sequence, mins, maxs))
	{
		// expand box for rotation
		// find min / max for rotations
		float yaw = pev->angles.y * (M_PI / 180.0);

		Vector xvector, yvector;
		xvector.x = cos(yaw);
		xvector.y = sin(yaw);
		yvector.x = -sin(yaw);
		yvector.y = cos(yaw);
		Vector bounds[2];

		bounds[0] = mins;
		bounds[1] = maxs;

		Vector rmin(9999, 9999, 9999);
		Vector rmax(-9999, -9999, -9999);
		Vector base, transformed;

		for (int i = 0; i <= 1; i++)
		{
			base.x = bounds[i].x;
			for (int j = 0; j <= 1; j++)
			{
				base.y = bounds[j].y;
				for (int k = 0; k <= 1; k++)
				{
					base.z = bounds[k].z;

					// transform the point
					transformed.x = xvector.x * base.x + yvector.x * base.y;
					transformed.y = xvector.y * base.x + yvector.y * base.y;
					transformed.z = base.z;

					if (transformed.x < rmin.x)
						rmin.x = transformed.x;
					if (transformed.x > rmax.x)
						rmax.x = transformed.x;
					if (transformed.y < rmin.y)
						rmin.y = transformed.y;
					if (transformed.y > rmax.y)
						rmax.y = transformed.y;
					if (transformed.z < rmin.z)
						rmin.z = transformed.z;
					if (transformed.z > rmax.z)
						rmax.z = transformed.z;
				}
			}
		}
		rmin.z = 0;
		rmax.z = rmin.z + 1;
		UTIL_SetSize(pev, rmin, rmax);
	}
}
