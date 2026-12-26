//========= Copyright © 1996-2002, Valve LLC, All rights reserved. ============
//
// Purpose:
//
// $NoKeywords: $
//=============================================================================

#include <assert.h>
#include "hud.h"
#include "cl_util.h"
#include "const.h"
#include "com_model.h"
#include "studio.h"
#include "entity_state.h"
#include "cl_entity.h"
#include "dlight.h"
#include "triangleapi.h"

#include <stdio.h>
#include <string.h>
#include <memory.h>

#include "studio_util.h"
#include "r_studioint.h"

#include "StudioModelRenderer.h"
#include "GameStudioModelRenderer.h"
#include "Exports.h"

#include <math.h>

#include "StudioDecal.h"

//
// Override the StudioModelRender virtual member functions here to implement custom bone
// setup, blending, etc.
//

// Global engine <-> studio model rendering code interface
extern engine_studio_api_t IEngineStudio;

// The renderer object, created on the stack.
CGameStudioModelRenderer g_StudioRenderer;

// ============================================================
// BLOOD DECALS
// ============================================================

#define BLOOD_DECAL_LIFETIME    25.0f
#define BLOOD_DECAL_ALPHA       220

// Geometry decal storage. Impacts are captured once, while the target entity's
// Studio header and bone matrices are current. Fragments own model-space data.
static blood_decal_impact_t g_BDImpacts[BLOOD_DECAL_MAX_PENDING];
static blood_decal_fragment_t g_BDFragments[BLOOD_DECAL_MAX_FRAGMENTS];
static int g_BDFragmentCount = 0;
// Once the fragment array is full, new fragments replace slots in FIFO order.
static int g_BDFragmentOverwriteIndex = 0;
static int g_BDImpactWrite = 0;

// Read the same entity-level lighting terms used by the Studio renderer.
// This is evaluated during the entity's Studio pass, so dynamic/entity lighting
// is current. The decal texture is multiplied by this factor instead of being
// drawn at full unlit intensity.
static float BD_GetCurrentStudioLightScale(cl_entity_t* entity)
{
    if (!entity)
        return 1.0f;

    alight_t lighting;
    float lightDirection[3] = { 0.0f, 0.0f, 1.0f };
    memset(&lighting, 0, sizeof(lighting));
    lighting.plightvec = lightDirection;

    IEngineStudio.StudioDynamicLight(entity, &lighting);
    IEngineStudio.StudioEntityLight(&lighting);
    IEngineStudio.StudioSetupLighting(&lighting);

    // GoldSrc Studio lighting is represented as ambient + directional shade.
    // Normalize to [0,1], preserving dark environments rather than adding
    // an artificial minimum brightness (which would make blood glow).
    float scale = (float)(lighting.ambientlight + lighting.shadelight) / 255.0f;
    if (scale < 0.0f) scale = 0.0f;
    if (scale > 1.0f) scale = 1.0f;
    return scale;
}



static void BloodVectorCopy(
	const float* src,
	float* dst
)
{
	dst[0] = src[0];
	dst[1] = src[1];
	dst[2] = src[2];
}


static void BloodVectorSubtract(
	const float* a,
	const float* b,
	float* out
)
{
	out[0] = a[0] - b[0];
	out[1] = a[1] - b[1];
	out[2] = a[2] - b[2];
}


static float BloodVectorLength(const float* v)
{
	return (float)sqrt(
		v[0] * v[0] +
		v[1] * v[1] +
		v[2] * v[2]
	);
}


static void BloodVectorNormalize(float* v)
{
	float length = BloodVectorLength(v);

	if (length <= 0.0001f)
		return;

	v[0] /= length;
	v[1] /= length;
	v[2] /= length;
}


static void BloodVectorCross(
	const float* a,
	const float* b,
	float* out
)
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}


static float BloodVectorDistanceSquared(
	const float* a,
	const float* b
)
{
	float dx = a[0] - b[0];
	float dy = a[1] - b[1];
	float dz = a[2] - b[2];

	return dx * dx + dy * dy + dz * dz;
}


// Debug overlay: 1 = hit marker/normal, 2 = captured polygon edges, 4 = log counts.
// Change the mask and rebuild this file to select diagnostics.
#ifndef BLOOD_DECAL_DEBUG_MASK
#define BLOOD_DECAL_DEBUG_MASK 0
#endif

static void BD_DebugLine(const float* a, const float* b,
    float r, float g, float blue)
{
    glColor4f(r, g, blue, 1.0f);
    glBegin(GL_LINES);
    glVertex3f(a[0], a[1], a[2]);
    glVertex3f(b[0], b[1], b[2]);
    glEnd();
}

static void BD_DebugDrawHit(const blood_decal_impact_t& hit)
{
#if (BLOOD_DECAL_DEBUG_MASK & 1)
    const float s = hit.size * 0.12f;
    float a[3], b[3];
    for (int axis = 0; axis < 3; ++axis)
    {
        BloodVectorCopy(hit.position, a);
        BloodVectorCopy(hit.position, b);
        a[axis] -= s; b[axis] += s;
        BD_DebugLine(a, b, 0.0f, 1.0f, 0.0f); // green hit cross
    }
    BloodVectorCopy(hit.position, a);
    b[0] = a[0] + hit.normal[0] * hit.size;
    b[1] = a[1] + hit.normal[1] * hit.size;
    b[2] = a[2] + hit.normal[2] * hit.size;
    BD_DebugLine(a, b, 1.0f, 1.0f, 0.0f); // yellow impact normal
#endif
}

static void BD_DebugDrawFragment(const blood_decal_fragment_t& fragment,
    float (*boneMatrices)[MAXSTUDIOBONES][3][4])
{
#if (BLOOD_DECAL_DEBUG_MASK & 2)
    if (!fragment.active || fragment.polygonCount < 3 || !boneMatrices)
        return;
    float points[BLOOD_DECAL_MAX_POLY_VERTS][3];
    for (int i = 0; i < fragment.polygonCount; ++i)
        if (!BD_EvaluateFragmentVertex(fragment, i, boneMatrices, points[i]))
            return;
    glColor4f(0.0f, 1.0f, 1.0f, 1.0f); // cyan = final skinned decal polygon
    glBegin(GL_LINE_LOOP);
    for (int i = 0; i < fragment.polygonCount; ++i)
        glVertex3f(points[i][0], points[i][1], points[i][2]);
    glEnd();
#endif
}

static void BD_DebugBeginOverlay()
{
    glPushAttrib(GL_ENABLE_BIT | GL_LINE_BIT | GL_CURRENT_BIT | GL_COLOR_BUFFER_BIT |
                 GL_DEPTH_BUFFER_BIT | GL_TEXTURE_BIT);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glLineWidth(2.0f);
}

static void BD_DebugEndOverlay()
{
    glDepthMask(GL_TRUE);
    glPopAttrib();
}


// Log one representative rendered polygon per impact (not every triangle).
// Comparing its centroid with the saved hit point exposes draw-time drift.
static float BD_DebugPolygonArea3D(const float points[BLOOD_DECAL_MAX_POLY_VERTS][3], int count)
{
    if (count < 3) return 0.0f;
    float areaVector[3] = {0.0f, 0.0f, 0.0f};
    for (int i = 1; i + 1 < count; ++i)
    {
        float a[3] = { points[i][0]-points[0][0], points[i][1]-points[0][1], points[i][2]-points[0][2] };
        float b[3] = { points[i+1][0]-points[0][0], points[i+1][1]-points[0][1], points[i+1][2]-points[0][2] };
        float c[3];
        c[0] = a[1]*b[2]-a[2]*b[1];
        c[1] = a[2]*b[0]-a[0]*b[2];
        c[2] = a[0]*b[1]-a[1]*b[0];
        areaVector[0] += c[0]; areaVector[1] += c[1]; areaVector[2] += c[2];
    }
    return 0.5f * (float)sqrt(areaVector[0]*areaVector[0] + areaVector[1]*areaVector[1] + areaVector[2]*areaVector[2]);
}

// Log one representative polygon per impact. Capture-time and draw-time metrics
// reveal whether drift is introduced by bone evaluation/animation.
static void BD_DebugLogDrawSample(const blood_decal_fragment_t& fragment,
    float (*boneMatrices)[MAXSTUDIOBONES][3][4])
{
#if (BLOOD_DECAL_DEBUG_MASK & 4)
    static int lastEntity = -1;
    static float lastSpawnTime = -999999.0f;
    static float lastHit[3] = { 999999.0f, 999999.0f, 999999.0f };
    if (!fragment.active || fragment.polygonCount < 3 || !boneMatrices)
        return;
    float hitDelta[3] = { fragment.impactPosition[0] - lastHit[0],
                          fragment.impactPosition[1] - lastHit[1],
                          fragment.impactPosition[2] - lastHit[2] };
    bool sameImpact = lastEntity == fragment.entityIndex &&
        fabs(lastSpawnTime - fragment.spawnTime) < 0.0001f &&
        (hitDelta[0]*hitDelta[0] + hitDelta[1]*hitDelta[1] + hitDelta[2]*hitDelta[2]) < 0.0001f;
    if (sameImpact)
        return;

    float points[BLOOD_DECAL_MAX_POLY_VERTS][3];
    float drawCenter[3] = {0.0f, 0.0f, 0.0f};
    int evaluated = 0;
    for (int i = 0; i < fragment.polygonCount; ++i)
    {
        if (!BD_EvaluateFragmentVertex(fragment, i, boneMatrices, points[i]))
            return;
        for (int k = 0; k < 3; ++k) drawCenter[k] += points[i][k];
        ++evaluated;
    }
    if (evaluated < 3)
        return;
    for (int k = 0; k < 3; ++k) drawCenter[k] /= (float)evaluated;
    const float drawArea = BD_DebugPolygonArea3D(points, evaluated);
    const float captureOffset[3] = {
        fragment.captureCenter[0] - fragment.impactPosition[0],
        fragment.captureCenter[1] - fragment.impactPosition[1],
        fragment.captureCenter[2] - fragment.impactPosition[2] };
    const float drawOffset[3] = {
        drawCenter[0] - fragment.impactPosition[0],
        drawCenter[1] - fragment.impactPosition[1],
        drawCenter[2] - fragment.impactPosition[2] };
    const float drift[3] = {
        drawCenter[0] - fragment.captureCenter[0],
        drawCenter[1] - fragment.captureCenter[1],
        drawCenter[2] - fragment.captureCenter[2] };
    gEngfuncs.Con_Printf(
        "[BloodDecal METRICS] ent=%d hit=(%.2f %.2f %.2f) "
        "captureCenter=(%.2f %.2f %.2f) captureOffset=(%.2f %.2f %.2f) captureArea=%.4f "
        "drawCenter=(%.2f %.2f %.2f) drawOffset=(%.2f %.2f %.2f) drawArea=%.4f "
        "drift=(%.2f %.2f %.2f) polyVerts=%d evaluated=%d\n",
        fragment.entityIndex,
        fragment.impactPosition[0], fragment.impactPosition[1], fragment.impactPosition[2],
        fragment.captureCenter[0], fragment.captureCenter[1], fragment.captureCenter[2],
        captureOffset[0], captureOffset[1], captureOffset[2], fragment.captureArea,
        drawCenter[0], drawCenter[1], drawCenter[2],
        drawOffset[0], drawOffset[1], drawOffset[2], drawArea,
        drift[0], drift[1], drift[2], fragment.polygonCount, evaluated);
    lastEntity = fragment.entityIndex;
    lastSpawnTime = fragment.spawnTime;
    BloodVectorCopy(fragment.impactPosition, lastHit);
#endif
}

// Преобразование локальной точки кости в мировые координаты.
static void BloodTransformPoint(
	const float matrix[3][4],
	const float local[3],
	float world[3]
)
{
	world[0] =
		matrix[0][0] * local[0] +
		matrix[0][1] * local[1] +
		matrix[0][2] * local[2] +
		matrix[0][3];

	world[1] =
		matrix[1][0] * local[0] +
		matrix[1][1] * local[1] +
		matrix[1][2] * local[2] +
		matrix[1][3];

	world[2] =
		matrix[2][0] * local[0] +
		matrix[2][1] * local[1] +
		matrix[2][2] * local[2] +
		matrix[2][3];
}


// Преобразование локального направления кости в мировое.
static void BloodTransformDirection(
	const float matrix[3][4],
	const float local[3],
	float world[3]
)
{
	world[0] =
		matrix[0][0] * local[0] +
		matrix[0][1] * local[1] +
		matrix[0][2] * local[2];

	world[1] =
		matrix[1][0] * local[0] +
		matrix[1][1] * local[1] +
		matrix[1][2] * local[2];

	world[2] =
		matrix[2][0] * local[0] +
		matrix[2][1] * local[1] +
		matrix[2][2] * local[2];
}

void R_AddBloodDecal(
    int entityIndex,
    const float* position,
    const float* normal,
	int type,
    float size
)
{
    if (entityIndex <= 0 || !position || !normal || size <= 0.001f)
        return;

    blood_decal_impact_t* impact = &g_BDImpacts[g_BDImpactWrite];
    g_BDImpactWrite = (g_BDImpactWrite + 1) % BLOOD_DECAL_MAX_PENDING;
    memset(impact, 0, sizeof(*impact));
    impact->active = true;
	impact->type = type;
    impact->entityIndex = entityIndex;
    // Snapshot model identity at hit time; entity indices can be recycled.
    cl_entity_t* hitEntity = gEngfuncs.GetEntityByIndex(entityIndex);
    impact->ownerModel = hitEntity ? hitEntity->model : NULL;
    if (!impact->ownerModel)
    {
        impact->active = false;
        return;
    }
    BloodVectorCopy(position, impact->position);
    BloodVectorCopy(normal, impact->normal);
    BloodVectorNormalize(impact->normal);
    impact->size = size;
    impact->spawnTime = gEngfuncs.GetClientTime();
    impact->lifeTime = BLOOD_DECAL_LIFETIME;
}

/*
====================
CGameStudioModelRenderer

====================
*/
CGameStudioModelRenderer::CGameStudioModelRenderer()
{
}

////////////////////////////////////
// Hooks to class implementation
////////////////////////////////////

/*
====================
R_StudioDrawPlayer

====================
*/
int R_StudioDrawPlayer(int flags, entity_state_t* pplayer)
{
	return static_cast<int>(g_StudioRenderer.StudioDrawPlayer(flags, pplayer));
}

/*
====================
R_StudioDrawModel

====================
*/
int R_StudioDrawModel(int flags)
{
	return static_cast<int>(g_StudioRenderer.StudioDrawModel(flags));
}

/*
====================
R_StudioInit

====================
*/
void R_StudioInit()
{
	g_StudioRenderer.Init();
}

// The simple drawing interface we'll pass back to the engine
r_studio_interface_t studio =
	{
		STUDIO_INTERFACE_VERSION,
		R_StudioDrawModel,
		R_StudioDrawPlayer,
};

/*
====================
HUD_GetStudioModelInterface

Export this function for the engine to use the studio renderer class to render objects.
====================
*/
int DLLEXPORT HUD_GetStudioModelInterface(int version, struct r_studio_interface_s** ppinterface, struct engine_studio_api_s* pstudio)
{
	//	RecClStudioInterface(version, ppinterface, pstudio);

	if (version != STUDIO_INTERFACE_VERSION)
		return 0;

	// Point the engine to our callbacks
	*ppinterface = &studio;

	// Copy in engine helper functions
	memcpy(&IEngineStudio, pstudio, sizeof(IEngineStudio));

	// Initialize local variables, etc.
	R_StudioInit();

	// Success
	return 1;
}

#define BURN_SPRITE_PATH       "sprites/flames.spr"
#define BURN_SPRITE_FRAMES     23
// Animation speed for separate sprite frames.
#define BURN_SPRITE_FPS        15.0f

// World-space size of each flame.
#define BURN_SPRITE_WIDTH      20.0f
#define BURN_SPRITE_HEIGHT     32.0f

// ---------------------------------------------------------------------------
// Init
// ---------------------------------------------------------------------------

/*
void CGameStudioModelRenderer::Init()
{
	CStudioModelRenderer::Init();
}
*/


// ---------------------------------------------------------------------------
// Find bone by name
// ---------------------------------------------------------------------------

int CGameStudioModelRenderer::StudioFindBone(const char* name)
{
	int i;
	mstudiobone_t* bones;

	if (!m_pStudioHeader || !name)
		return -1;

	bones = (mstudiobone_t*)((byte*)m_pStudioHeader +
		m_pStudioHeader->boneindex);

	for (i = 0; i < m_pStudioHeader->numbones; i++)
	{
		if (BD_StrCaseCmp(bones[i].name, name) == 0)
			return i;
	}

	return -1;
}


// ---------------------------------------------------------------------------
// Draw burn sprites
// ---------------------------------------------------------------------------
#include "event_api.h"
void CGameStudioModelRenderer::StudioDrawBurnSprites()
{
	// Check current entity.
	if (!m_pCurrentEntity)
		return;

	// Check effect flag.
	if ((m_pCurrentEntity->curstate.effects & EF_SNIPERLASER) == 0)
		return;

	// Check bone transforms.
	if (!m_plighttransform || !m_pStudioHeader)
		return;

	static const char* boneNames[] =
	{
		"Bip01 Head",
		"Bip01 Spine2",
		"Bip01 Pelvis",
		"Bip01 L Arm1",
		"Bip01 R Arm1",
		"Bip01 L Leg1",
		"Bip01 R Leg1"
	};

	const int boneCount =
		sizeof(boneNames) / sizeof(boneNames[0]);

	int i;
	int frame;

	float halfWidth;
	float halfHeight;

	float center[3];

	float right[3];
	float up[3];

	float v0[3];
	float v1[3];
	float v2[3];
	float v3[3];

	int bone;

	// Check sprite.
	model_t* m_pBurnSprite = IEngineStudio.Mod_ForName(
		BURN_SPRITE_PATH,
		0
	);

	if (!m_pBurnSprite)
		return;
	if (m_pBurnSprite && m_pBurnSprite->type != mod_sprite)
	{
		m_pBurnSprite = NULL;
		return;
	}
	if (m_pBurnSprite->numframes <= 0)
	{
		m_pBurnSprite = NULL;
		return;
	}

	// Calculate animation frame.
	frame = (int)(m_clTime * BURN_SPRITE_FPS);

	frame %= m_pBurnSprite->numframes;

	if (frame < 0)
		frame = 0;

	halfWidth = BURN_SPRITE_WIDTH * 0.5f;
	halfHeight = BURN_SPRITE_HEIGHT * 0.5f;

	// Billboard orientation: camera right and up vectors.
	VectorCopy(m_vRight, right);
	VectorCopy(m_vUp, up);

	// Enable additive sprite rendering.
	gEngfuncs.pTriAPI->RenderMode(kRenderTransAdd);
	gEngfuncs.pTriAPI->Color4ub(255, 255, 255, 255);

	for (i = 0; i < boneCount; i++)
	{
		bone = StudioFindBone(boneNames[i]);

		if (bone < 0)
			continue;

		// Bone position in world coordinates.
		center[0] = (*m_plighttransform)[bone][0][3];
		center[1] = (*m_plighttransform)[bone][1][3];
		center[2] = (*m_plighttransform)[bone][2][3];

		// Top-left vertex.
		v0[0] = center[0] - right[0] * halfWidth + up[0] * halfHeight;
		v0[1] = center[1] - right[1] * halfWidth + up[1] * halfHeight;
		v0[2] = center[2] - right[2] * halfWidth + up[2] * halfHeight;

		// Top-right vertex.
		v1[0] = center[0] + right[0] * halfWidth + up[0] * halfHeight;
		v1[1] = center[1] + right[1] * halfWidth + up[1] * halfHeight;
		v1[2] = center[2] + right[2] * halfWidth + up[2] * halfHeight;

		// Bottom-right vertex.
		v2[0] = center[0] + right[0] * halfWidth - up[0] * halfHeight;
		v2[1] = center[1] + right[1] * halfWidth - up[1] * halfHeight;
		v2[2] = center[2] + right[2] * halfWidth - up[2] * halfHeight;

		// Bottom-left vertex.
		v3[0] = center[0] - right[0] * halfWidth - up[0] * halfHeight;
		v3[1] = center[1] - right[1] * halfWidth - up[1] * halfHeight;
		v3[2] = center[2] - right[2] * halfWidth - up[2] * halfHeight;

		// Select sprite texture/frame.
		gEngfuncs.pTriAPI->SpriteTexture(m_pBurnSprite, frame);

		// Draw billboard quad.
		gEngfuncs.pTriAPI->Begin(TRI_QUADS);

		gEngfuncs.pTriAPI->TexCoord2f(0.0f, 0.0f);
		gEngfuncs.pTriAPI->Vertex3f(v0[0], v0[1], v0[2]);

		gEngfuncs.pTriAPI->TexCoord2f(1.0f, 0.0f);
		gEngfuncs.pTriAPI->Vertex3f(v1[0], v1[1], v1[2]);

		gEngfuncs.pTriAPI->TexCoord2f(1.0f, 1.0f);
		gEngfuncs.pTriAPI->Vertex3f(v2[0], v2[1], v2[2]);

		gEngfuncs.pTriAPI->TexCoord2f(0.0f, 1.0f);
		gEngfuncs.pTriAPI->Vertex3f(v3[0], v3[1], v3[2]);

		gEngfuncs.pTriAPI->End();
	}

	// Restore the default render mode.
	gEngfuncs.pTriAPI->RenderMode(kRenderNormal);

	// Dynamic lighting
	float t = m_clTime * 3.0f;

	int r = 255;
	int g = 100 + (int)(70.0f * (0.5f + 0.5f * sin(t)));
	int b = 10 + (int)(15.0f * (0.5f + 0.5f * sin(t * 1.7f)));

	bone = StudioFindBone(boneNames[2]);
	center[0] = (*m_plighttransform)[bone][0][3];
	center[1] = (*m_plighttransform)[bone][1][3];
	center[2] = (*m_plighttransform)[bone][2][3];
	dlight_t *dl = gEngfuncs.pEfxAPI->CL_AllocDlight(m_pCurrentEntity->index);
	dl->origin = center;
	dl->die = gEngfuncs.GetClientTime() + 0.05f;
	dl->color.r = r;
	dl->color.g = g;
	dl->color.b = b;
	dl->radius = 128;
}


// ---------------------------------------------------------------------------
// StudioRenderModel
// ---------------------------------------------------------------------------

void CGameStudioModelRenderer::StudioRenderModel()
{
	// Draw the original studio model first.
	CStudioModelRenderer::StudioRenderModel();

	// Mirror M60 model in hallucinations
	// Mirrored pass.
	if (m_pCurrentEntity && m_pCurrentEntity->model &&
		!strcmp(m_pCurrentEntity->model->name, "models/v_nam_m60.mdl") &&
		gEngfuncs.GetViewModel() && m_pCurrentEntity == gEngfuncs.GetViewModel())
	{
		g_bRenderMirroredViewModel = true;
		CStudioModelRenderer::StudioSetupBones();

		// Recalculate attachments using mirrored bone transforms.
		CStudioModelRenderer::StudioCalcAttachments();

		// Process events for the mirrored pass.
		IEngineStudio.StudioClientEvents();

		CStudioModelRenderer::StudioRenderModel();
		g_bRenderMirroredViewModel = false;
	}

	// Draw additional burn sprites over the model.
	StudioDrawBurnSprites();

	// Capture pending hits from the real Studio mesh and draw persistent
	// geometry fragments. This path is intentionally OpenGL-only.
	StudioDrawGeometricBloodDecals();
}

// ---------------------------------------------------------------------------
// Geometry-based blood decals (OpenGL hardware renderer only)
// ---------------------------------------------------------------------------
// A decal fragment belongs to one concrete Studio bodygroup submodel.
// Keep it stored while hidden, but skip drawing until that exact model is selected again.
static bool BD_IsFragmentBodygroupVisible(
    const blood_decal_fragment_t& fragment,
    studiohdr_t* header,
    int bodyValue)
{
    if (!header || fragment.bodyPartIndex < 0 || fragment.subModelIndex < 0 ||
        fragment.bodyPartIndex >= header->numbodyparts || header->length < (int)sizeof(studiohdr_t))
        return false;

    if (!BD_StudioRangeValid(header, header->bodypartindex,
        (unsigned int)header->numbodyparts * sizeof(mstudiobodyparts_t)))
        return false;

    const byte* base = (const byte*)header;
    mstudiobodyparts_t* bodyParts = (mstudiobodyparts_t*)(base + header->bodypartindex);
    const mstudiobodyparts_t& bp = bodyParts[fragment.bodyPartIndex];
    if (bp.nummodels <= 0 || bp.nummodels > 4096 || bp.base <= 0 ||
        !BD_StudioRangeValid(header, bp.modelindex,
            (unsigned int)bp.nummodels * sizeof(mstudiomodel_t)))
        return false;

    const int selected = (bodyValue / bp.base) % bp.nummodels;
    return selected == fragment.subModelIndex;
}

void CGameStudioModelRenderer::StudioDrawGeometricBloodDecals()
{
    if (!IEngineStudio.IsHardware() || !m_pCurrentEntity ||
        !m_pStudioHeader || !m_pbonetransform ||
        m_pStudioHeader->numbodyparts <= 0)
        return;

    const int entityIndex = m_pCurrentEntity->index;
    const float now = gEngfuncs.GetClientTime();

    // Lifetime maintenance is global storage work: do it once per client frame,
    // not once for every Studio model rendered in that frame.
    static float s_lastMaintenanceTime = -1.0e30f;
    if (now != s_lastMaintenanceTime)
    {
        const int oldFragmentCount = g_BDFragmentCount;
        int write = 0;
        for (int i = 0; i < g_BDFragmentCount; ++i)
        {
            blood_decal_fragment_t& f = g_BDFragments[i];
            const float age = now - f.spawnTime;
            if (f.active && f.lifeTime > 0.0f && age >= 0.0f && age < f.lifeTime)
            {
                if (write != i) g_BDFragments[write] = f;
                ++write;
            }
        }
        for (int i = write; i < g_BDFragmentCount; ++i)
            BD_ClearFragment(g_BDFragments[i]);
        g_BDFragmentCount = write;
        if (write != oldFragmentCount)
            g_BDFragmentOverwriteIndex = 0;
        s_lastMaintenanceTime = now;
    }

    // Capture each pending impact exactly once against the currently selected
    // bodygroup submodels. StudioSetupModel follows the same bodypart selection
    // path as the normal Studio renderer.
    for (int hit = 0; hit < BLOOD_DECAL_MAX_PENDING; ++hit)
    {
        blood_decal_impact_t* impact = &g_BDImpacts[hit];
        if (!impact->active || impact->entityIndex != entityIndex ||
            impact->ownerModel != m_pCurrentEntity->model)
            continue;
        if (now - impact->spawnTime >= impact->lifeTime)
        {
            impact->active = false;
            continue;
        }

        int before = g_BDFragmentCount;
#if (BLOOD_DECAL_DEBUG_MASK & 1)
        BD_DebugBeginOverlay();
        BD_DebugDrawHit(*impact);
        BD_DebugEndOverlay();
#endif
        blood_decal_capture_stats_t stats;
        memset(&stats, 0, sizeof(stats));
        stats.minAbsPlaneDistance = 1.0e30f;
        stats.minClippedSignedDistance = 1.0e30f;
        stats.maxClippedSignedDistance = -1.0e30f;
        blood_decal_capture_context_t context;
        context.stats = &stats;
        context.currentBodyPartIndex = -1;
        context.currentSubModelIndex = -1;
        context.header = m_pStudioHeader;
        context.subModel = NULL;
        context.boneMatrices = m_pbonetransform;
        context.impact = impact;
        context.fragments = g_BDFragments;
        context.fragmentCapacity = BLOOD_DECAL_MAX_FRAGMENTS;
        context.fragmentCount = &g_BDFragmentCount;
        context.overwriteIndex = &g_BDFragmentOverwriteIndex;

        // First record what the engine helper returns. Then independently resolve
        // the selected bodygroup model from the Studio header, using the same
        // GoldSrc body/base formula. This separates API-state issues from bad offsets.
        unsigned int setupCalls = 0, nullBodyPart = 0, nullSubModel = 0;
        unsigned int directBodyParts = 0, directModels = 0, directInvalid = 0;
        const byte* headerBase = (const byte*)m_pStudioHeader;
        const int bodyValue = m_pCurrentEntity->curstate.body;
        const bool bodyPartsRangeOK = BD_StudioRangeValid(m_pStudioHeader,
            m_pStudioHeader->bodypartindex,
            (unsigned int)m_pStudioHeader->numbodyparts * sizeof(mstudiobodyparts_t));

        for (int bodyPart = 0;
             bodyPart < m_pStudioHeader->numbodyparts;
             ++bodyPart)
        {
            void* apiBodyPart = NULL;
            void* apiSubModel = NULL;
            ++setupCalls;
            IEngineStudio.StudioSetupModel(bodyPart, &apiBodyPart, &apiSubModel);
            if (!apiBodyPart) ++nullBodyPart;
            if (!apiSubModel) ++nullSubModel;

            // Use the bodypart table directly for diagnostics and capture fallback.
            if (!bodyPartsRangeOK) { ++directInvalid; continue; }
            mstudiobodyparts_t* bp = (mstudiobodyparts_t*)(headerBase +
                m_pStudioHeader->bodypartindex) + bodyPart;
            ++directBodyParts;
            if (bp->nummodels <= 0 || bp->nummodels > 4096 || bp->base <= 0 ||
                !BD_StudioRangeValid(m_pStudioHeader, bp->modelindex,
                    (unsigned int)bp->nummodels * sizeof(mstudiomodel_t)))
            { ++directInvalid; continue; }

            int selected = (bodyValue / bp->base) % bp->nummodels;
            if (selected < 0) selected = 0;
            mstudiomodel_t* directModel = (mstudiomodel_t*)(headerBase + bp->modelindex) + selected;
            ++directModels;

            // Prefer the engine-selected model when its pointer is inside this header;
            // otherwise use the independently selected bodygroup model.
            mstudiomodel_t* chosen = (mstudiomodel_t*)apiSubModel;
            const byte* chosenBytes = (const byte*)chosen;
            bool apiPointerOK = chosen && chosenBytes >= headerBase &&
                (unsigned int)(chosenBytes - headerBase) <= (unsigned int)m_pStudioHeader->length &&
                sizeof(mstudiomodel_t) <= (unsigned int)m_pStudioHeader->length - (unsigned int)(chosenBytes - headerBase);
            if (!apiPointerOK) chosen = directModel;

            // Resolve the chosen pointer back to its index in this bodypart's model array.
            // This records the actual submodel captured, including the engine API choice.
            int chosenModelIndex = selected;
            const byte* modelArray = headerBase + bp->modelindex;
            const byte* chosenModelBytes = (const byte*)chosen;
            const unsigned int modelArrayBytes = (unsigned int)bp->nummodels * sizeof(mstudiomodel_t);
            if (chosenModelBytes >= modelArray &&
                (unsigned int)(chosenModelBytes - modelArray) < modelArrayBytes &&
                ((unsigned int)(chosenModelBytes - modelArray) % sizeof(mstudiomodel_t)) == 0)
            {
                chosenModelIndex = (int)((unsigned int)(chosenModelBytes - modelArray) / sizeof(mstudiomodel_t));
            }
            context.currentBodyPartIndex = bodyPart;
            context.currentSubModelIndex = chosenModelIndex;
            BD_CaptureStudioSubModel(context, chosen);

#if (BLOOD_DECAL_DEBUG_MASK & 4)
            gEngfuncs.Con_Printf("[BloodDecal] BP%d apiBody=%p apiModel=%p direct=%p selected=%d nmodels=%d base=%d modelindex=%d\n",
                bodyPart, apiBodyPart, apiSubModel, directModel, selected,
                bp->nummodels, bp->base, bp->modelindex);
#endif
        }

        // Do not repeatedly recapture a hit if it missed the selected geometry.
#if (BLOOD_DECAL_DEBUG_MASK & 4)
        gEngfuncs.Con_Printf("[BloodDecal] ent=%d body=%d hdrLen=%d bpIndex=%d rangeOK=%d setup=%u nullBP=%u nullModel=%u directBP=%u directModels=%u directBad=%u submodels=%u meshes=%u tris=%u badSub=%u badBoneOfs=%u badVertOfs=%u badMeshOfs=%u badTriOfs=%u badCmd=%u badIdx=%u badBone=%u clipOut=%u planeTested=%u planeOut=%u planeRange=(%.2f,%.2f) degenerate=%u capacityOut=%u storeOut=%u stored=%u total=%d\n",
            entityIndex, bodyValue, m_pStudioHeader->length, m_pStudioHeader->bodypartindex, bodyPartsRangeOK ? 1 : 0,
            setupCalls, nullBodyPart, nullSubModel, directBodyParts, directModels, directInvalid,
            stats.submodels, stats.meshes, stats.triangles, stats.invalidSubModelRange,
            stats.invalidVertexBoneRange, stats.invalidVertexDataRange, stats.invalidMeshRange,
            stats.invalidTriIndex, stats.badCommandStream, stats.invalidIndices, stats.invalidBones,
            stats.clipRejected, stats.planeTested, stats.planeRejected,
            stats.minClippedSignedDistance, stats.maxClippedSignedDistance,
            stats.degeneratePolygons, stats.capacityRejected, stats.storeRejected,
            stats.stored, g_BDFragmentCount);
        if (stats.haveVertexBounds)
            gEngfuncs.Con_Printf("[BloodDecal] verts min=(%.1f %.1f %.1f) max=(%.1f %.1f %.1f) minPlaneDist=%.2f allowed=%.2f\n",
                stats.minVertex[0], stats.minVertex[1], stats.minVertex[2],
                stats.maxVertex[0], stats.maxVertex[1], stats.maxVertex[2],
                stats.minAbsPlaneDistance, impact->size * 0.75f + 2.0f);
        else
            gEngfuncs.Con_Printf("[BloodDecal] NO TRANSFORMED TRIANGLE VERTICES\n");
#endif
#if (BLOOD_DECAL_DEBUG_MASK & 4)
        gEngfuncs.Con_Printf(
            "[BloodDecal CAPTURE] ent=%d hit=(%.2f %.2f %.2f) size=%.2f added=%d\n",
            entityIndex, impact->position[0], impact->position[1], impact->position[2],
            impact->size, (int)stats.stored);
#endif
        impact->active = false;
    }

    // Resolve selected bodygroup models once per entity pass rather than doing
    // Studio-header range validation for every individual decal fragment.
    int selectedModels[256];
    const int bodyPartCount = m_pStudioHeader->numbodyparts;
    if (bodyPartCount > 256)
        return;
    for (int bpIndex = 0; bpIndex < bodyPartCount; ++bpIndex)
        selectedModels[bpIndex] = -1;

    const byte* headerBaseForBody = (const byte*)m_pStudioHeader;
    if (BD_StudioRangeValid(m_pStudioHeader, m_pStudioHeader->bodypartindex,
        (unsigned int)bodyPartCount * sizeof(mstudiobodyparts_t)))
    {
        mstudiobodyparts_t* bodyParts = (mstudiobodyparts_t*)(headerBaseForBody + m_pStudioHeader->bodypartindex);
        for (int bpIndex = 0; bpIndex < bodyPartCount; ++bpIndex)
        {
            const mstudiobodyparts_t& bp = bodyParts[bpIndex];
            if (bp.nummodels <= 0 || bp.nummodels > 4096 || bp.base <= 0 ||
                !BD_StudioRangeValid(m_pStudioHeader, bp.modelindex,
                    (unsigned int)bp.nummodels * sizeof(mstudiomodel_t)))
                continue;
            int selected = (m_pCurrentEntity->curstate.body / bp.base) % bp.nummodels;
            if (selected < 0) selected = 0;
            selectedModels[bpIndex] = selected;
        }
    }

    // Avoid even calculating Studio lighting or touching OpenGL for entities
    // that do not own any currently visible decal fragments.
    bool hasVisibleDecals = false;
    for (int i = 0; i < g_BDFragmentCount; ++i)
    {
        const blood_decal_fragment_t& fragment = g_BDFragments[i];
        if (!fragment.active || fragment.entityIndex != entityIndex ||
            fragment.ownerModel != m_pCurrentEntity->model ||
            fragment.bodyPartIndex < 0 || fragment.bodyPartIndex >= bodyPartCount ||
            selectedModels[fragment.bodyPartIndex] != fragment.subModelIndex)
            continue;
        float testAlpha = 0.0f;
        if (BD_UpdateFragmentLife(g_BDFragments[i], now, testAlpha))
        {
            hasVisibleDecals = true;
            break;
        }
    }
    if (!hasVisibleDecals)
        return;

#if (BLOOD_DECAL_DEBUG_MASK & 2)
    // Debug wireframes must be emitted outside the decal GL_TRIANGLES batch.
    for (int i = 0; i < g_BDFragmentCount; ++i)
    {
        blood_decal_fragment_t& fragment = g_BDFragments[i];
        if (!fragment.active || fragment.entityIndex != entityIndex ||
            fragment.ownerModel != m_pCurrentEntity->model ||
            fragment.bodyPartIndex < 0 || fragment.bodyPartIndex >= bodyPartCount ||
            selectedModels[fragment.bodyPartIndex] != fragment.subModelIndex)
            continue;
        float debugAlpha = 0.0f;
        if (!BD_UpdateFragmentLife(fragment, now, debugAlpha))
            continue;
        BD_DebugBeginOverlay();
        BD_DebugDrawFragment(fragment, m_pbonetransform);
        BD_DebugEndOverlay();
    }
#endif

    // Studio lighting is queried only when this entity actually has decals.
    const float decalLightScale = BD_GetCurrentStudioLightScale(m_pCurrentEntity);
    if (!BD_BeginBloodDecalBatch(decalLightScale))
        return;

    for (int i = 0; i < g_BDFragmentCount; ++i)
    {
        blood_decal_fragment_t& fragment = g_BDFragments[i];
        if (!fragment.active || fragment.entityIndex != entityIndex ||
            fragment.ownerModel != m_pCurrentEntity->model)
            continue;

        // Bodygroup changes do not destroy decals. They only hide fragments whose
        // source submodel is not currently selected by this entity's body value.
        if (fragment.bodyPartIndex < 0 || fragment.bodyPartIndex >= bodyPartCount ||
            selectedModels[fragment.bodyPartIndex] != fragment.subModelIndex)
            continue;

        float alpha = 0.0f;
        if (!BD_UpdateFragmentLife(fragment, now, alpha))
            continue;
        BD_DebugLogDrawSample(fragment, m_pbonetransform);
        // The GL state and primitive batch are shared by all fragments for this
        // entity. OpenGL calls inside the loop now only submit vertex data.
        BD_DrawBloodFragmentGL(fragment, m_pbonetransform, alpha, decalLightScale);
    }
    BD_EndBloodDecalBatch();
}
