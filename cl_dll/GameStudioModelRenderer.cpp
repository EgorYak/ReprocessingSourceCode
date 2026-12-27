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
// STUDIO DECALS
// ============================================================

#define STUDIO_DECAL_LIFETIME    90.0f

// Geometry decal storage.
static studio_decal_impact_t g_BDImpacts[STUDIO_DECAL_MAX_PENDING];
static studio_decal_fragment_t g_BDFragments[STUDIO_DECAL_MAX_FRAGMENTS];
static int g_BDFragmentCount = 0;
// Once the fragment array is full, new fragments replace slots in FIFO order.
static int g_BDFragmentOverwriteIndex = 0;
static int g_BDImpactWrite = 0;

// In-place array rotation helpers. When the ring is full, overwriteIndex is
// the oldest slot. Rotate that slot to zero before stable expiration compaction.
static void BD_ReverseFragments(int first, int last)
{
    while (first < last)
    {
        studio_decal_fragment_t temp = g_BDFragments[first];
        g_BDFragments[first] = g_BDFragments[last];
        g_BDFragments[last] = temp;
        ++first;
        --last;
    }
}

static void BD_RotateOldestFragmentToFront()
{
    if (g_BDFragmentCount <= 0 || g_BDFragmentCount >= STUDIO_DECAL_MAX_FRAGMENTS ||
        g_BDFragmentOverwriteIndex <= 0 ||
        g_BDFragmentOverwriteIndex >= g_BDFragmentCount)
        return;

    const int split = g_BDFragmentOverwriteIndex;
    BD_ReverseFragments(0, split - 1);
    BD_ReverseFragments(split, g_BDFragmentCount - 1);
    BD_ReverseFragments(0, g_BDFragmentCount - 1);
    g_BDFragmentOverwriteIndex = 0;
}

void R_AddStudioDecal(
    int entityIndex,
    const float* position,
    const float* normal,
	int type,
    float size
)
{
    if (entityIndex <= 0 || !position || !normal || size <= 0.001f)
        return;

    studio_decal_impact_t* impact = &g_BDImpacts[g_BDImpactWrite];
    g_BDImpactWrite = (g_BDImpactWrite + 1) % STUDIO_DECAL_MAX_PENDING;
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
    VectorCopy(position, impact->position);
    VectorCopy(normal, impact->normal);
    VectorNormalize(impact->normal);
    impact->size = size;
    impact->spawnTime = gEngfuncs.GetClientTime();
    impact->lifeTime = STUDIO_DECAL_LIFETIME;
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
    if (!m_pStudioHeader || !name ||
        m_pStudioHeader->numbones <= 0 ||
        m_pStudioHeader->numbones > MAXSTUDIOBONES ||
        !SD_StudioRangeValid(m_pStudioHeader, m_pStudioHeader->boneindex,
            (unsigned int)m_pStudioHeader->numbones * sizeof(mstudiobone_t)))
        return -1;

    mstudiobone_t* bones = (mstudiobone_t*)((byte*)m_pStudioHeader +
        m_pStudioHeader->boneindex);
    for (int i = 0; i < m_pStudioHeader->numbones; ++i)
    {
        if (StrCaseCmp(bones[i].name, name) == 0)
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
	if (bone < 0 || bone >= m_pStudioHeader->numbones || bone >= MAXSTUDIOBONES)
		return;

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
	StudioDrawGeometricStudioDecals();
}

void CGameStudioModelRenderer::StudioDrawGeometricStudioDecals()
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
    // Client time can jump backwards on map changes, demos or time resets.
    // Old timestamps would otherwise keep fragments/impacts alive incorrectly.
    if (now < s_lastMaintenanceTime)
    {
        memset(g_BDImpacts, 0, sizeof(g_BDImpacts));
        for (int i = 0; i < g_BDFragmentCount; ++i)
            SD_ClearFragment(g_BDFragments[i]);
        g_BDFragmentCount = 0;
        g_BDFragmentOverwriteIndex = 0;
        g_BDImpactWrite = 0;
    }

    if (now != s_lastMaintenanceTime)
    {
        const int oldFragmentCount = g_BDFragmentCount;
        int liveCount = 0;
        for (int i = 0; i < oldFragmentCount; ++i)
        {
            const studio_decal_fragment_t& f = g_BDFragments[i];
            const float age = now - f.spawnTime;
            if (f.active && f.lifeTime > 0.0f && age >= 0.0f && age < f.lifeTime)
                ++liveCount;
        }

        // Rotate only when something will actually be removed. This restores
        // chronological FIFO order before compaction without an extra 4096-item
        // scratch array and avoids an O(n) rotation on ordinary frames.
        if (liveCount != oldFragmentCount &&
            oldFragmentCount == STUDIO_DECAL_MAX_FRAGMENTS)
            BD_RotateOldestFragmentToFront();

        int write = 0;
        for (int i = 0; i < g_BDFragmentCount; ++i)
        {
            studio_decal_fragment_t& f = g_BDFragments[i];
            const float age = now - f.spawnTime;
            if (f.active && f.lifeTime > 0.0f && age >= 0.0f && age < f.lifeTime)
            {
                if (write != i) g_BDFragments[write] = f;
                ++write;
            }
        }
        for (int i = write; i < g_BDFragmentCount; ++i)
            SD_ClearFragment(g_BDFragments[i]);
        g_BDFragmentCount = write;
        if (write != oldFragmentCount)
            g_BDFragmentOverwriteIndex = 0;
        s_lastMaintenanceTime = now;
    }

    // Capture each pending impact exactly once against the currently selected
    // bodygroup submodels. StudioSetupModel follows the same bodypart selection
    // path as the normal Studio renderer.
    for (int hit = 0; hit < STUDIO_DECAL_MAX_PENDING; ++hit)
    {
        studio_decal_impact_t* impact = &g_BDImpacts[hit];
        if (!impact->active || impact->entityIndex != entityIndex ||
            impact->ownerModel != m_pCurrentEntity->model)
            continue;
        if (now - impact->spawnTime >= impact->lifeTime)
        {
            impact->active = false;
            continue;
        }

        //int before = g_BDFragmentCount;
#if (STUDIO_DECAL_DEBUG_MASK & 1)
        SD_DebugBeginOverlay();
        SD_DebugDrawHit(*impact);
        SD_DebugEndOverlay();
#endif
        studio_decal_capture_stats_t stats;
        memset(&stats, 0, sizeof(stats));
        stats.minAbsPlaneDistance = 1.0e30f;
        stats.minClippedSignedDistance = 1.0e30f;
        stats.maxClippedSignedDistance = -1.0e30f;
        studio_decal_capture_context_t context;
        context.stats = &stats;
        context.currentBodyPartIndex = -1;
        context.currentSubModelIndex = -1;
        context.header = m_pStudioHeader;
        context.subModel = NULL;
        context.boneMatrices = m_pbonetransform;
        context.impact = impact;
        context.fragments = g_BDFragments;
        context.fragmentCapacity = STUDIO_DECAL_MAX_FRAGMENTS;
        context.fragmentCount = &g_BDFragmentCount;
        context.overwriteIndex = &g_BDFragmentOverwriteIndex;

        // First record what the engine helper returns. Then independently resolve
        // the selected bodygroup model from the Studio header, using the same
        // GoldSrc body/base formula. This separates API-state issues from bad offsets.
        unsigned int setupCalls = 0, nullBodyPart = 0, nullSubModel = 0;
        unsigned int directBodyParts = 0, directModels = 0, directInvalid = 0;
        const byte* headerBase = (const byte*)m_pStudioHeader;
        const int bodyValue = m_pCurrentEntity->curstate.body;
        const bool bodyPartsRangeOK = SD_StudioRangeValid(m_pStudioHeader,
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
                !SD_StudioRangeValid(m_pStudioHeader, bp->modelindex,
                    (unsigned int)bp->nummodels * sizeof(mstudiomodel_t)))
            { ++directInvalid; continue; }

            int selected = (bodyValue / bp->base) % bp->nummodels;
            if (selected < 0) selected = 0;
            mstudiomodel_t* directModel = (mstudiomodel_t*)(headerBase + bp->modelindex) + selected;
            ++directModels;

            // The API pointer is trusted only if it is exactly the independently
            // resolved model selected by this entity's body/base value. Merely
            // pointing somewhere inside the Studio blob is not sufficient.
            mstudiomodel_t* apiModel = (mstudiomodel_t*)apiSubModel;
            const bool apiPointerOK = (apiModel == directModel);
            mstudiomodel_t* chosen = apiPointerOK ? apiModel : directModel;
            const int chosenModelIndex = selected;
            context.currentBodyPartIndex = bodyPart;
            context.currentSubModelIndex = chosenModelIndex;
            SD_CaptureStudioSubModel(context, chosen);

#if (STUDIO_DECAL_DEBUG_MASK & 4)
            gEngfuncs.Con_Printf("[StudioDecal] BP%d apiBody=%p apiModel=%p direct=%p selected=%d nmodels=%d base=%d modelindex=%d\n",
                bodyPart, apiBodyPart, apiSubModel, directModel, selected,
                bp->nummodels, bp->base, bp->modelindex);
#endif
        }

        // Do not repeatedly recapture a hit if it missed the selected geometry.
#if (STUDIO_DECAL_DEBUG_MASK & 4)
        gEngfuncs.Con_Printf("[StudioDecal] ent=%d body=%d hdrLen=%d bpIndex=%d rangeOK=%d setup=%u nullBP=%u nullModel=%u directBP=%u directModels=%u directBad=%u submodels=%u meshes=%u tris=%u badSub=%u badBoneOfs=%u badVertOfs=%u badMeshOfs=%u badTriOfs=%u badCmd=%u badIdx=%u badBone=%u clipOut=%u planeTested=%u planeOut=%u planeRange=(%.2f,%.2f) degenerate=%u capacityOut=%u storeOut=%u stored=%u total=%d\n",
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
            gEngfuncs.Con_Printf("[StudioDecal] verts min=(%.1f %.1f %.1f) max=(%.1f %.1f %.1f) minPlaneDist=%.2f allowed=%.2f\n",
                stats.minVertex[0], stats.minVertex[1], stats.minVertex[2],
                stats.maxVertex[0], stats.maxVertex[1], stats.maxVertex[2],
                stats.minAbsPlaneDistance, impact->size * 0.75f + 2.0f);
        else
            gEngfuncs.Con_Printf("[StudioDecal] NO TRANSFORMED TRIANGLE VERTICES\n");
#endif
#if (STUDIO_DECAL_DEBUG_MASK & 4)
        gEngfuncs.Con_Printf(
            "[StudioDecal CAPTURE] ent=%d hit=(%.2f %.2f %.2f) size=%.2f added=%d\n",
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
    if (SD_StudioRangeValid(m_pStudioHeader, m_pStudioHeader->bodypartindex,
        (unsigned int)bodyPartCount * sizeof(mstudiobodyparts_t)))
    {
        mstudiobodyparts_t* bodyParts = (mstudiobodyparts_t*)(headerBaseForBody + m_pStudioHeader->bodypartindex);
        for (int bpIndex = 0; bpIndex < bodyPartCount; ++bpIndex)
        {
            const mstudiobodyparts_t& bp = bodyParts[bpIndex];
            if (bp.nummodels <= 0 || bp.nummodels > 4096 || bp.base <= 0 ||
                !SD_StudioRangeValid(m_pStudioHeader, bp.modelindex,
                    (unsigned int)bp.nummodels * sizeof(mstudiomodel_t)))
                continue;
            int selected = (m_pCurrentEntity->curstate.body / bp.base) % bp.nummodels;
            if (selected < 0) selected = 0;
            selectedModels[bpIndex] = selected;
        }
    }

    // Collect visible fragments and their current alpha in one pass. The same
    // compact index list is reused by optional diagnostics and the GL draw pass.
    int visibleFragmentIndices[STUDIO_DECAL_MAX_FRAGMENTS];
    float visibleFragmentAlphas[STUDIO_DECAL_MAX_FRAGMENTS];
    int visibleFragmentCount = 0;
    for (int i = 0; i < g_BDFragmentCount; ++i)
    {
        studio_decal_fragment_t& fragment = g_BDFragments[i];
        if (!fragment.active || fragment.entityIndex != entityIndex ||
            fragment.ownerModel != m_pCurrentEntity->model ||
            fragment.bodyPartIndex < 0 || fragment.bodyPartIndex >= bodyPartCount ||
            selectedModels[fragment.bodyPartIndex] != fragment.subModelIndex)
            continue;

        float alpha = 0.0f;
        if (!SD_UpdateFragmentLife(fragment, now, alpha))
            continue;
        visibleFragmentIndices[visibleFragmentCount] = i;
        visibleFragmentAlphas[visibleFragmentCount] = alpha;
        ++visibleFragmentCount;
    }
    if (visibleFragmentCount == 0)
        return;

#if (STUDIO_DECAL_DEBUG_MASK & 2)
    // Debug wireframes must be emitted outside the decal GL_TRIANGLES batch.
    for (int n = 0; n < visibleFragmentCount; ++n)
    {
        studio_decal_fragment_t& fragment = g_BDFragments[visibleFragmentIndices[n]];
        SD_DebugBeginOverlay();
        SD_DebugDrawFragment(fragment, m_pbonetransform);
        SD_DebugEndOverlay();
    }
#endif

    // Studio lighting is queried only when this entity actually has decals.
    const float decalLightScale = SD_GetCurrentStudioLightScale(m_pCurrentEntity, IEngineStudio);
    if (!SD_BeginStudioDecalBatch())
        return;

    for (int n = 0; n < visibleFragmentCount; ++n)
    {
        studio_decal_fragment_t& fragment = g_BDFragments[visibleFragmentIndices[n]];
        SD_DebugLogDrawSample(fragment, m_pbonetransform);
        // All fragments share one OpenGL batch and one visibility/lifetime pass.
        SD_DrawDecalFragmentGL(fragment, m_pbonetransform,
            visibleFragmentAlphas[n], decalLightScale);
    }
    SD_EndStudioDecalBatch();
}
