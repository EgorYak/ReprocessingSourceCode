#pragma once
#include <math.h>

#define STUDIO_DECAL_MAX_POLY_VERTS 8
#define STUDIO_DECAL_MAX_FRAGMENTS 4096
#define STUDIO_DECAL_MAX_PENDING 900
#define STUDIO_DECAL_TEXTURE_SIZE 16
#define STUDIO_DECAL_ALPHA       220

// Platform boundary

#if defined(_WIN32)
    // The Windows SDK and GoldSrc headers both use HSPRITE.
    // Rename the Windows declaration while including windows.h.
    #define HSPRITE WINDOWS_HSPRITE
    #include <windows.h>
    #undef HSPRITE

    #include <GL/gl.h>

    static inline int StrCaseCmp(const char* a, const char* b)
    {
        return _stricmp(a, b);
    }

#elif defined(__linux__)
    #include <strings.h>
    #include <GL/gl.h>

    static inline int StrCaseCmp(const char* a, const char* b)
    {
        return strcasecmp(a, b);
    }

#else
    #error "StudioDecal: unsupported platform (expected Windows or Linux)"
#endif

// Geometry-only clipping and skinning helpers

struct studio_decal_vertex_t
{
    float bary[3];
    float u, v;
};

struct studio_decal_triangle_t
{
    unsigned short vertex[3];
    unsigned char bone[3];
    studio_decal_vertex_t polygon[STUDIO_DECAL_MAX_POLY_VERTS];
    unsigned char polygonCount;
};

struct studio_decal_clip_vertex_t
{
    float p[3];       // World-space point at decal creation time.
    float bary[3];    // Coordinates in the original Studio triangle.
};

static inline void SD_Sub(const float* a,const float* b,float* o)
{ o[0]=a[0]-b[0]; o[1]=a[1]-b[1]; o[2]=a[2]-b[2]; }
static inline float SD_Dot(const float* a,const float* b)
{ return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
static inline void SD_Cross(const float* a,const float* b,float* o)
{ o[0]=a[1]*b[2]-a[2]*b[1]; o[1]=a[2]*b[0]-a[0]*b[2]; o[2]=a[0]*b[1]-a[1]*b[0]; }
static inline bool SD_Normalize(float* v)
{
    float l2=SD_Dot(v,v); if(l2<1.0e-12f) return false;
    float inv=1.0f/(float)sqrt(l2); v[0]*=inv; v[1]*=inv; v[2]*=inv; return true;
}

// Clip a position+barycentric polygon against dot(p,axis) <= limit.
// Output capacity is 12, sufficient for clipping a triangle by four planes.
static inline bool SD_ClipPlane(const studio_decal_clip_vertex_t* in,int inCount,
    studio_decal_clip_vertex_t* out,int& outCount,const float* axis,float limit)
{
    outCount=0; if(!in || !out || inCount<3) return false;
    for(int i=0;i<inCount;i++)
    {
        const studio_decal_clip_vertex_t& a=in[i];
        const studio_decal_clip_vertex_t& b=in[(i+1)%inCount];
        float da=SD_Dot(a.p,axis)-limit, db=SD_Dot(b.p,axis)-limit;
        bool ia=da<=1.0e-5f, ib=db<=1.0e-5f;
        if(ia) { if(outCount>=12) return false; out[outCount++]=a; }
        if(ia!=ib)
        {
            float den=da-db; if(fabs(den)<1.0e-12f) continue;
            float t=da/den; if(outCount>=12) return false;
            studio_decal_clip_vertex_t& q=out[outCount++];
            for(int k=0;k<3;k++) { q.p[k]=a.p[k]+(b.p[k]-a.p[k])*t; q.bary[k]=a.bary[k]+(b.bary[k]-a.bary[k])*t; }
        }
    }
    return outCount>=3;
}

// Build the decal fragment for one already-skinned source triangle.
// right/up are orthonormal world-space decal axes; size is the square footprint width.
// The result retains source-triangle barycentrics, not bone-local coordinates.
static inline bool SD_BuildTriangleFragment(const float tri[3][3],const float hit[3],
    const float rightIn[3],const float upIn[3],float size,
    studio_decal_vertex_t* result,int& resultCount)
{
    resultCount=0; if(!tri || !hit || !result || size<=0.0001f) return false;
    float right[3]={rightIn[0],rightIn[1],rightIn[2]};
    float up[3]={upIn[0],upIn[1],upIn[2]};
    if(!SD_Normalize(right) || !SD_Normalize(up)) return false;
    float normal[3]; SD_Cross(right,up,normal); if(!SD_Normalize(normal)) return false;
    // Do not reject by source-triangle winding. Studio meshes can expose either
    // winding, and the decal pass disables GL face culling.

    studio_decal_clip_vertex_t a[12],b[12];
    for(int i=0;i<3;i++) { for(int k=0;k<3;k++) a[i].p[k]=tri[i][k]; a[i].bary[0]=a[i].bary[1]=a[i].bary[2]=0.0f; a[i].bary[i]=1.0f; }
    int count=3,next=0; float half=size*0.5f;
    // right <= hit.right + half
    if(!SD_ClipPlane(a,count,b,next,right,SD_Dot(hit,right)+half)) return false;
    count=next; for(int i=0;i<count;i++) a[i]=b[i];
    // -right <= -hit.right + half
    float neg[3]={-right[0],-right[1],-right[2]};
    if(!SD_ClipPlane(a,count,b,next,neg,-SD_Dot(hit,right)+half)) return false;
    count=next; for(int i=0;i<count;i++) a[i]=b[i];
    if(!SD_ClipPlane(a,count,b,next,up,SD_Dot(hit,up)+half)) return false;
    count=next; for(int i=0;i<count;i++) a[i]=b[i];
    float negUp[3]={-up[0],-up[1],-up[2]};
    if(!SD_ClipPlane(a,count,b,next,negUp,-SD_Dot(hit,up)+half)) return false;
    count=next; if(count>STUDIO_DECAL_MAX_POLY_VERTS) return false;

    float hitR=SD_Dot(hit,right), hitU=SD_Dot(hit,up);
    for(int i=0;i<count;i++)
    {
        for(int k=0;k<3;k++) result[i].bary[k]=b[i].bary[k];
        result[i].u=(SD_Dot(b[i].p,right)-hitR)/size+0.5f;
        result[i].v=(SD_Dot(b[i].p,up)-hitU)/size+0.5f;
    }
    resultCount=count; return true;
}

static inline void SD_TransformPoint(const float m[3][4],const float p[3],float o[3])
{ for(int r=0;r<3;r++) o[r]=m[r][0]*p[0]+m[r][1]*p[1]+m[r][2]*p[2]+m[r][3]; }

// mtx = StudioGetBoneTransform() array: [MAXSTUDIOBONES][3][4].
static inline void SD_EvaluateBarycentric(const float source[3][3],const unsigned char bone[3],
    float (*mtx)[MAXSTUDIOBONES][3][4],const float bary[3],float out[3])
{
    float world[3][3];
    for(int i=0;i<3;i++) SD_TransformPoint((*mtx)[bone[i]],source[i],world[i]);
    for(int k=0;k<3;k++) out[k]=world[0][k]*bary[0]+world[1][k]*bary[1]+world[2][k]*bary[2];
}

struct studio_decal_fragment_t
{
    bool active;
    int entityIndex;
    model_t* ownerModel; // Guards against entity-index reuse with a different model.
    int bodyPartIndex;  // Studio bodypart containing the source submodel.
    int subModelIndex;  // Selected model index within that bodypart.
    float spawnTime;
    float lifeTime;
    float alpha;
	int type;
    // World-space impact origin used to diagnose draw-time positional drift.
    float impactPosition[3];
    // Capture-time clipped polygon metrics in world coordinates.
    float captureCenter[3];
    float captureArea;
    unsigned short sourceVertex[3];
    unsigned char sourceBone[3];
    float sourcePosition[3][3];
    studio_decal_vertex_t polygon[STUDIO_DECAL_MAX_POLY_VERTS];
    unsigned char polygonCount;
};

static inline void SD_ClearFragment(studio_decal_fragment_t& f)
{
    f.active = false;
    f.entityIndex = 0;
	f.type = 0;
    f.ownerModel = NULL;
    f.bodyPartIndex = -1;
    f.subModelIndex = -1;
    f.spawnTime = 0.0f;
    f.lifeTime = 0.0f;
    f.alpha = 0.0f;
    f.impactPosition[0] = f.impactPosition[1] = f.impactPosition[2] = 0.0f;
    f.captureCenter[0] = f.captureCenter[1] = f.captureCenter[2] = 0.0f;
    f.captureArea = 0.0f;
    f.polygonCount = 0;
}

// Snapshot the model-space triangle and clipped polygon. Call this while the
// target entity's Studio header and source mesh are still valid.
static inline bool SD_StoreFragment(
    studio_decal_fragment_t& out,
    int entityIndex,
    model_t* ownerModel,
    int bodyPartIndex,
    int subModelIndex,
    const float impactPosition[3],
    const unsigned short sourceVertex[3],
    const unsigned char sourceBone[3],
    const float sourcePosition[3][3],
    const studio_decal_vertex_t* polygon,
    int polygonCount,
    float now,
    float lifeTime,
	int type)
{
if (entityIndex <= 0 || !ownerModel ||
    !impactPosition || !sourceVertex || !sourceBone || !sourcePosition ||
    !polygon || polygonCount < 3 ||
    polygonCount > STUDIO_DECAL_MAX_POLY_VERTS ||
    lifeTime <= 0.0f)
{
    return false;
}

    out.active = true;
	out.type = type;
    out.entityIndex = entityIndex;
    out.ownerModel = ownerModel;
    out.bodyPartIndex = bodyPartIndex;
    out.subModelIndex = subModelIndex;
    out.spawnTime = now;
    out.lifeTime = lifeTime;
    out.alpha = 1.0f;
    out.impactPosition[0] = impactPosition[0];
    out.impactPosition[1] = impactPosition[1];
    out.impactPosition[2] = impactPosition[2];
    out.polygonCount = (unsigned char)polygonCount;
    for (int v = 0; v < 3; ++v)
    {
        out.sourceVertex[v] = sourceVertex[v];
        out.sourceBone[v] = sourceBone[v];
        for (int k = 0; k < 3; ++k)
            out.sourcePosition[v][k] = sourcePosition[v][k];
    }
    for (int i = 0; i < polygonCount; ++i)
        out.polygon[i] = polygon[i];
    return true;
}

// Transform the source triangle only once per fragment. All clipped polygon
// vertices are barycentric combinations of these three positions.
static inline bool SD_EvaluateFragmentSourceTriangle(
    const studio_decal_fragment_t& fragment,
    float (*boneMatrices)[MAXSTUDIOBONES][3][4],
    float world[3][3])
{
    if (!fragment.active || !boneMatrices || !world)
        return false;

    for (int i = 0; i < 3; ++i)
    {
        if (fragment.sourceBone[i] >= MAXSTUDIOBONES)
            return false;
        SD_TransformPoint((*boneMatrices)[fragment.sourceBone[i]],
                          fragment.sourcePosition[i], world[i]);
    }
    return true;
}

static inline void SD_InterpolateFragmentVertex(
    const studio_decal_fragment_t& fragment,
    int polygonVertex,
    const float world[3][3],
    float out[3])
{
    const studio_decal_vertex_t& p = fragment.polygon[polygonVertex];
    for (int k = 0; k < 3; ++k)
        out[k] = world[0][k] * p.bary[0] +
                 world[1][k] * p.bary[1] +
                 world[2][k] * p.bary[2];
}

// Compatibility helper for debug/diagnostic code.
static inline bool SD_EvaluateFragmentVertex(
    const studio_decal_fragment_t& fragment,
    int polygonVertex,
    float (*boneMatrices)[MAXSTUDIOBONES][3][4],
    float out[3])
{
    if (!fragment.active || polygonVertex < 0 ||
        polygonVertex >= fragment.polygonCount || !boneMatrices || !out)
        return false;
    float world[3][3];
    if (!SD_EvaluateFragmentSourceTriangle(fragment, boneMatrices, world))
        return false;
    SD_InterpolateFragmentVertex(fragment, polygonVertex, world, out);
    return true;
}

// Linear fade in the final 20% of life. Returns false when expired.
static inline bool SD_UpdateFragmentLife(
    studio_decal_fragment_t& fragment,
    float now,
    float& alphaOut)
{
    if (!fragment.active || fragment.lifeTime <= 0.0f)
        return false;
    const float age = now - fragment.spawnTime;
    if (age < 0.0f || age >= fragment.lifeTime)
    {
        fragment.active = false;
        return false;
    }
    const float fadeStart = fragment.lifeTime * 0.8f;
    float fade = 1.0f;
    if (age > fadeStart)
        fade = (fragment.lifeTime - age) / (fragment.lifeTime - fadeStart);
    if (fade < 0.0f) fade = 0.0f;
    if (fade > 1.0f) fade = 1.0f;
    alphaOut = fragment.alpha * fade;
    return true;
}

// Studio-mesh capture for decals.

struct studio_decal_impact_t
{
	bool active;
	int entityIndex;
	model_t* ownerModel;

	float position[3];
	float normal[3];
	float size;
	float spawnTime;
	float lifeTime;
	int type;
};

struct studio_decal_capture_stats_t
{
    unsigned int triangles;
    unsigned int invalidIndices;
    unsigned int invalidBones;
    unsigned int clipRejected;
    unsigned int planeRejected;
    unsigned int stored;
    unsigned int degeneratePolygons;
    unsigned int capacityRejected;
    unsigned int storeRejected;
    unsigned int planeTested;
    float minClippedSignedDistance;
    float maxClippedSignedDistance;
    unsigned int submodels;
    unsigned int meshes;
    unsigned int invalidSubModelRange;
    unsigned int invalidVertexBoneRange;
    unsigned int invalidVertexDataRange;
    unsigned int invalidMeshRange;
    unsigned int invalidTriIndex;
    unsigned int badCommandStream;
    float minVertex[3];
    float maxVertex[3];
    float minAbsPlaneDistance;
    bool haveVertexBounds;
};

struct studio_decal_capture_context_t
{
    studiohdr_t* header;
    mstudiomodel_t* subModel;
    float (*boneMatrices)[MAXSTUDIOBONES][3][4];
    studio_decal_impact_t* impact;
    studio_decal_fragment_t* fragments;
    int fragmentCapacity;
    int* fragmentCount;
    int* overwriteIndex; // Ring-buffer cursor used only after storage is full.
    studio_decal_capture_stats_t* stats;
    int currentBodyPartIndex;
    int currentSubModelIndex;
};

static inline void SD_MakeImpactBasis(const float normalIn[3], float right[3], float up[3])
{
    float n[3] = { normalIn[0], normalIn[1], normalIn[2] };
    if (!SD_Normalize(n)) { n[0]=0.0f; n[1]=0.0f; n[2]=1.0f; }
    float axis[3] = { 0.0f, 0.0f, 1.0f };
    if (fabs(n[2]) > 0.92f) { axis[0]=0.0f; axis[1]=1.0f; axis[2]=0.0f; }
    SD_Cross(axis, n, right);
    if (!SD_Normalize(right)) { right[0]=1.0f; right[1]=0.0f; right[2]=0.0f; }
    SD_Cross(n, right, up);
    SD_Normalize(up);
}

// Compute clipped polygon centroid and 3D area from its barycentric coordinates.
// This measures the actual clipped polygon, not the source triangle centroid.
static inline bool SD_CapturePolygonMetrics(
    const float sourceWorld[3][3],
    const studio_decal_vertex_t* polygon,
    int polygonCount,
    float centerOut[3],
    float* areaOut)
{
    if (!polygon || polygonCount < 3 || !centerOut || !areaOut)
        return false;
    float points[STUDIO_DECAL_MAX_POLY_VERTS][3];
    centerOut[0] = centerOut[1] = centerOut[2] = 0.0f;
    for (int i = 0; i < polygonCount; ++i)
    {
        for (int k = 0; k < 3; ++k)
        {
            points[i][k] = sourceWorld[0][k] * polygon[i].bary[0] +
                           sourceWorld[1][k] * polygon[i].bary[1] +
                           sourceWorld[2][k] * polygon[i].bary[2];
            centerOut[k] += points[i][k];
        }
    }
    for (int k = 0; k < 3; ++k)
        centerOut[k] /= (float)polygonCount;

    float areaVector[3] = {0.0f, 0.0f, 0.0f};
    for (int i = 1; i + 1 < polygonCount; ++i)
    {
        float a[3], b[3], cross[3];
        SD_Sub(points[i], points[0], a);
        SD_Sub(points[i + 1], points[0], b);
        SD_Cross(a, b, cross);
        areaVector[0] += cross[0];
        areaVector[1] += cross[1];
        areaVector[2] += cross[2];
    }
    *areaOut = 0.5f * (float)sqrt(SD_Dot(areaVector, areaVector));
    return true;
}

static inline bool SD_CaptureOneStudioTriangle(
    studio_decal_capture_context_t& c,
    const unsigned short indices[3],
    const byte* vertexBones,
    const Vector* studioVertices)
{
    if (!c.header || !c.subModel || !c.boneMatrices || !c.impact ||
        !c.fragments || !c.fragmentCount || !vertexBones || !studioVertices)
        return false;
    if (c.stats) ++c.stats->triangles;
    if (c.fragmentCapacity <= 0 || *c.fragmentCount < 0 ||
        *c.fragmentCount > c.fragmentCapacity ||
        (*c.fragmentCount >= c.fragmentCapacity && !c.overwriteIndex))
    { if (c.stats) ++c.stats->capacityRejected; return false; }

    unsigned char bones[3];
    float source[3][3];
    float world[3][3];
    for (int v=0; v<3; ++v)
    {
        if (indices[v] >= c.subModel->numverts)
        { if (c.stats) ++c.stats->invalidIndices; return false; }
        bones[v] = vertexBones[indices[v]];
        if (bones[v] >= c.header->numbones || bones[v] >= MAXSTUDIOBONES)
        { if (c.stats) ++c.stats->invalidBones; return false; }
        source[v][0]=studioVertices[indices[v]][0];
        source[v][1]=studioVertices[indices[v]][1];
        source[v][2]=studioVertices[indices[v]][2];
        SD_TransformPoint((*c.boneMatrices)[bones[v]], source[v], world[v]);
        if (c.stats)
        {
            for (int k=0;k<3;k++)
            {
                if (!c.stats->haveVertexBounds || world[v][k] < c.stats->minVertex[k]) c.stats->minVertex[k]=world[v][k];
                if (!c.stats->haveVertexBounds || world[v][k] > c.stats->maxVertex[k]) c.stats->maxVertex[k]=world[v][k];
            }
            float d[3]={world[v][0]-c.impact->position[0],world[v][1]-c.impact->position[1],world[v][2]-c.impact->position[2]};
            float dn[3]={c.impact->normal[0],c.impact->normal[1],c.impact->normal[2]};
            float ad=(float)fabs(SD_Dot(d,dn));
            if (ad < c.stats->minAbsPlaneDistance) c.stats->minAbsPlaneDistance=ad;
            c.stats->haveVertexBounds=true;
        }
    }

    float right[3], up[3];
    SD_MakeImpactBasis(c.impact->normal, right, up);
    studio_decal_vertex_t polygon[STUDIO_DECAL_MAX_POLY_VERTS];
    int polygonCount=0;
    if (!SD_BuildTriangleFragment(world, c.impact->position, right, up,
                                  c.impact->size, polygon, polygonCount))
    { if (c.stats) ++c.stats->clipRejected; return false; }
    float captureCenter[3] = {0.0f, 0.0f, 0.0f};
    float captureArea = 0.0f;
    if (!SD_CapturePolygonMetrics(world, polygon, polygonCount, captureCenter, &captureArea))
        return false;
    if (captureArea < 1.0e-4f && c.stats)
        ++c.stats->degeneratePolygons;

    // Test the actual clipped polygon against a finite slab around the impact
    // plane. Signed distance is linear over the polygon, so its vertex min/max
    // fully determine whether any part of it intersects the slab.
    float planeNormal[3];
    SD_Cross(right, up, planeNormal);
    if (!SD_Normalize(planeNormal))
        return false;
    const float planeTolerance = c.impact->size * 0.75f + 2.0f;
    float minSignedDistance = 1.0e30f;
    float maxSignedDistance = -1.0e30f;
    for (int i = 0; i < polygonCount; ++i)
    {
        float clippedPoint[3];
        for (int k = 0; k < 3; ++k)
            clippedPoint[k] = world[0][k] * polygon[i].bary[0] +
                               world[1][k] * polygon[i].bary[1] +
                               world[2][k] * polygon[i].bary[2];
        float delta[3] = {
            clippedPoint[0] - c.impact->position[0],
            clippedPoint[1] - c.impact->position[1],
            clippedPoint[2] - c.impact->position[2] };
        const float signedDistance = SD_Dot(delta, planeNormal);
        if (signedDistance < minSignedDistance) minSignedDistance = signedDistance;
        if (signedDistance > maxSignedDistance) maxSignedDistance = signedDistance;
    }
    if (c.stats)
    {
        ++c.stats->planeTested;
        if (minSignedDistance < c.stats->minClippedSignedDistance)
            c.stats->minClippedSignedDistance = minSignedDistance;
        if (maxSignedDistance > c.stats->maxClippedSignedDistance)
            c.stats->maxClippedSignedDistance = maxSignedDistance;
    }
    if (minSignedDistance > planeTolerance || maxSignedDistance < -planeTolerance)
    { if (c.stats) ++c.stats->planeRejected; return false; }

    const bool replacingOldest = (*c.fragmentCount >= c.fragmentCapacity);
    const int destinationIndex = replacingOldest ? *c.overwriteIndex : *c.fragmentCount;
    studio_decal_fragment_t& out=c.fragments[destinationIndex];
	if (!SD_StoreFragment(
		out,
		c.impact->entityIndex,
		c.impact->ownerModel,
        c.currentBodyPartIndex,
        c.currentSubModelIndex,
		c.impact->position,
		indices,
		bones,
		source,
		polygon,
		polygonCount,
		c.impact->spawnTime,
		c.impact->lifeTime,
		c.impact->type))
	{
        if (c.stats) ++c.stats->storeRejected;
		return false;
	}
    for (int k = 0; k < 3; ++k)
        out.captureCenter[k] = captureCenter[k];
    out.captureArea = captureArea;
    if (replacingOldest)
    {
        ++(*c.overwriteIndex);
        if (*c.overwriteIndex >= c.fragmentCapacity)
            *c.overwriteIndex = 0;
    }
    else
    {
        ++(*c.fragmentCount);
    }
    if (c.stats) ++c.stats->stored;
    return true;
}

// Validate a byte range against the complete in-memory Studio model blob.
// All Studio offsets are relative to studiohdr_t, not to the mesh/submodel.
static inline bool SD_StudioRangeValid(const studiohdr_t* header, int offset, unsigned int bytes)
{
    if (!header || header->length < (int)sizeof(studiohdr_t) || offset < 0)
        return false;
    if (offset < (int)sizeof(studiohdr_t) ||
        (unsigned int)offset > (unsigned int)header->length)
        return false;
    return bytes <= (unsigned int)header->length - (unsigned int)offset;
}

// Parses strip/fan commands without ever reading beyond studiohdr_t::length.
// Each command has a signed vertex count followed by count records of 4 shorts.
static inline bool SD_CaptureStudioMesh(
    studio_decal_capture_context_t& c,
    mstudiomesh_t* mesh,
    const byte* vertexBones,
    const Vector* studioVertices)
{
    if (!mesh || !c.header || !c.subModel || !vertexBones || !studioVertices)
        return false;

    const byte* base = (const byte*)c.header;
    const byte* meshBytes = (const byte*)mesh;
    if (meshBytes < base ||
        (unsigned int)(meshBytes - base) > (unsigned int)c.header->length ||
        sizeof(mstudiomesh_t) > (unsigned int)c.header->length - (unsigned int)(meshBytes - base))
        return false;

    // triindex must point inside the model blob and leave room for a terminator.
    if (!SD_StudioRangeValid(c.header, mesh->triindex, sizeof(short)))
    { if (c.stats) ++c.stats->invalidTriIndex; return false; }

    const short* cmd = (const short*)(base + mesh->triindex);
    unsigned int remaining = ((unsigned int)c.header->length - (unsigned int)mesh->triindex) / sizeof(short);
    unsigned int consumed = 0;
    const unsigned int maxCommands = 65536; // Secondary sanity cap, not the memory bound.

    while (consumed < remaining && consumed < maxCommands)
    {
        const int signedCount = (int)cmd[consumed++];
        if (signedCount == 0)
            return true;

        // Promote before negation; reject pathological/invalid command sizes.
        const unsigned int count = (signedCount < 0)
            ? (unsigned int)(-signedCount)
            : (unsigned int)signedCount;
        if (count < 3 || count > 4096)
            return false;

        // Four shorts per vertex: vertex index, normal index, s, t.
        const unsigned int recordShorts = count * 4U;
        if (recordShorts > remaining - consumed)
            return false;

        unsigned short v0 = 0, v1 = 0, v2 = 0;
        for (unsigned int i = 0; i < count; ++i)
        {
            const unsigned short v = (unsigned short)cmd[consumed + i * 4U];
            if (i == 0)
                v0 = v;
            else if (i == 1)
                v1 = v;
            else
            {
                v2 = v;
                unsigned short tri[3];
                if (signedCount > 0)
                {
                    // Triangle strip alternates winding for each new vertex.
                    if (i & 1U) { tri[0] = v1; tri[1] = v0; tri[2] = v2; }
                    else        { tri[0] = v0; tri[1] = v1; tri[2] = v2; }
                }
                else
                {
                    // Triangle fan: v0 remains the fan centre.
                    tri[0] = v0; tri[1] = v1; tri[2] = v2;
                }
                SD_CaptureOneStudioTriangle(c, tri, vertexBones, studioVertices);
                if (signedCount < 0)
                    v1 = v2;
                else
                {
                    v0 = v1;
                    v1 = v2;
                }
            }
        }
        consumed += recordShorts;
    }

    // A valid GoldSrc command stream must terminate with a zero short.
    if (c.stats) ++c.stats->badCommandStream;
    return false;
}

static inline void SD_CaptureStudioSubModel(
    studio_decal_capture_context_t& c,
    mstudiomodel_t* subModel)
{
    if (!c.header || !subModel || c.header->length < (int)sizeof(studiohdr_t))
        return;

    const byte* base = (const byte*)c.header;
    const byte* subBytes = (const byte*)subModel;
    if (subBytes < base ||
        (unsigned int)(subBytes - base) > (unsigned int)c.header->length ||
        sizeof(mstudiomodel_t) > (unsigned int)c.header->length - (unsigned int)(subBytes - base))
    { if (c.stats) ++c.stats->invalidSubModelRange; return; }

    if (subModel->numverts <= 0 || subModel->numverts > MAXSTUDIOVERTS ||
        subModel->nummesh <= 0 || subModel->nummesh > 4096)
        return;

    const unsigned int vertexCount = (unsigned int)subModel->numverts;
    const unsigned int meshCount = (unsigned int)subModel->nummesh;
    if (!SD_StudioRangeValid(c.header, subModel->vertinfoindex, vertexCount * sizeof(byte)))
    { if (c.stats) ++c.stats->invalidVertexBoneRange; return; }
    if (!SD_StudioRangeValid(c.header, subModel->vertindex, vertexCount * sizeof(Vector)))
    { if (c.stats) ++c.stats->invalidVertexDataRange; return; }
    if (!SD_StudioRangeValid(c.header, subModel->meshindex, meshCount * sizeof(mstudiomesh_t)))
    { if (c.stats) ++c.stats->invalidMeshRange; return; }

    c.subModel = subModel;
    const byte* vertexBones = base + subModel->vertinfoindex;
    const Vector* studioVertices = (const Vector*)(base + subModel->vertindex);
    mstudiomesh_t* meshes = (mstudiomesh_t*)(base + subModel->meshindex);
    if (c.stats) ++c.stats->submodels;
    for (unsigned int i = 0; i < meshCount; ++i)
    {
        if (c.stats) ++c.stats->meshes;
        SD_CaptureStudioMesh(c, &meshes[i], vertexBones, studioVertices);
    }
}

// decal draw helper
static GLuint g_StudioDecalTexture = 0;

static unsigned int SD_TextureHash(unsigned int x, unsigned int y)
{
    unsigned int n = x * 374761393u + y * 668265263u + 0x9E3779B9u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return n ^ (n >> 16);
}

static void SD_GetDecalTypeColor(int type, float color[3])
{
	switch (type)
	{
	default:
	case 0: // Dark blood
		color[0] = 65.0f / 255.0f;
		color[1] = 2.0f / 255.0f;
		color[2] = 4.0f / 255.0f;
		break;

	case 1: // Yellow
		color[0] = 150.0f / 255.0f;
		color[1] = 110.0f / 255.0f;
		color[2] = 10.0f / 255.0f;
		break;
	}
}

static bool SD_CreateDecalTexture()
{
    if (g_StudioDecalTexture)
        return true;

    unsigned char pixels[STUDIO_DECAL_TEXTURE_SIZE * STUDIO_DECAL_TEXTURE_SIZE * 4];
    const float center = (STUDIO_DECAL_TEXTURE_SIZE - 1) * 0.5f;
    const float invRadius = 1.0f / (STUDIO_DECAL_TEXTURE_SIZE * 0.48f);

    for (int y = 0; y < STUDIO_DECAL_TEXTURE_SIZE; ++y)
    {
        for (int x = 0; x < STUDIO_DECAL_TEXTURE_SIZE; ++x)
        {
            const float dx = (x - center) * invRadius;
            const float dy = (y - center) * invRadius;
            const float r = (float)sqrt(dx * dx + dy * dy);
            const unsigned int h = SD_TextureHash((unsigned int)x, (unsigned int)y);
            const float noise = 0.78f + 0.22f * ((h & 255u) / 255.0f);
            float edge = 1.0f - r;
            if (edge < 0.0f) edge = 0.0f;
            if (edge > 1.0f) edge = 1.0f;
            // Dense center, irregular softened perimeter.
            float alpha = edge * edge * noise;
            if (r > 0.90f && ((h >> 8) & 3u) != 0u)
                alpha *= 0.25f;
            const int p = (y * STUDIO_DECAL_TEXTURE_SIZE + x) * 4;
			pixels[p + 0] = 255;
			pixels[p + 1] = 255;
			pixels[p + 2] = 255;
            pixels[p + 3] = (unsigned char)(alpha * STUDIO_DECAL_ALPHA);
        }
    }

    // Texture creation happens on first decal draw; preserve the engine's
    // current texture binding as well as parameters/enables.
    glPushAttrib(GL_TEXTURE_BIT);
    glGenTextures(1, &g_StudioDecalTexture);
    if (!g_StudioDecalTexture)
    {
        glPopAttrib();
        return false;
    }

    glBindTexture(GL_TEXTURE_2D, g_StudioDecalTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
        STUDIO_DECAL_TEXTURE_SIZE, STUDIO_DECAL_TEXTURE_SIZE,
        0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glPopAttrib();
    return true;
}

// Begin one batch for all decals belonging to the currently rendered entity.
static bool SD_BeginStudioDecalBatch(float lightScale)
{
    if (!SD_CreateDecalTexture())
        return false;

    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TEXTURE_BIT |
                 GL_CURRENT_BIT | GL_DEPTH_BUFFER_BIT | GL_POLYGON_BIT);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, g_StudioDecalTexture);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.0f, -1.0f);
    glDepthMask(0);
    glDisable(GL_CULL_FACE);
    if (lightScale < 0.0f) lightScale = 0.0f;
    if (lightScale > 1.0f) lightScale = 1.0f;

    // GL_TRIANGLES allows every clipped polygon to be emitted into this single
    // immediate-mode batch without ending/restarting GL for each fragment.
    glBegin(GL_TRIANGLES);
    return true;
}

static void SD_DrawDecalFragmentGL(
    const studio_decal_fragment_t& fragment,
    float (*boneMatrices)[MAXSTUDIOBONES][3][4],
    float alpha,
    float lightScale)
{
    if (!fragment.active || fragment.polygonCount < 3 || !boneMatrices)
        return;

    float sourceWorld[3][3];
    if (!SD_EvaluateFragmentSourceTriangle(fragment, boneMatrices, sourceWorld))
        return;

    if (lightScale < 0.0f) lightScale = 0.0f;
    if (lightScale > 1.0f) lightScale = 1.0f;
    float decalColor[3];
    SD_GetDecalTypeColor(fragment.type, decalColor);
    glColor4f(decalColor[0] * lightScale,
              decalColor[1] * lightScale,
              decalColor[2] * lightScale,
              alpha);

    // Triangle fan is expanded into triangles so many fragments can share
    // the same glBegin/glEnd pair. Source bone transforms are reused above.
    for (int i = 1; i + 1 < fragment.polygonCount; ++i)
    {
        const int indices[3] = { 0, i, i + 1 };
        for (int v = 0; v < 3; ++v)
        {
            const int index = indices[v];
            float p[3];
            SD_InterpolateFragmentVertex(fragment, index, sourceWorld, p);
            glTexCoord2f(fragment.polygon[index].u, fragment.polygon[index].v);
            glVertex3f(p[0], p[1], p[2]);
        }
    }
}

static void SD_EndStudioDecalBatch()
{
    glEnd();
    glPopAttrib();
}

// Read the same entity-level lighting terms used by the Studio renderer.
// This is evaluated during the entity's Studio pass, so dynamic/entity lighting
// is current. The decal texture is multiplied by this factor instead of being
// drawn at full unlit intensity.
static float SD_GetCurrentStudioLightScale(cl_entity_t* entity, engine_studio_api_t IEngineStudio)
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
	// an artificial minimum brightness (which would make decal glow).
	float scale = (float)(lighting.ambientlight + lighting.shadelight) / 255.0f;
	if (scale < 0.0f) scale = 0.0f;
	if (scale > 1.0f) scale = 1.0f;
	return scale;
}

// debug shit

// Debug overlay: 1 = hit marker/normal, 2 = captured polygon edges, 4 = log counts.
// Change the mask and rebuild this file to select diagnostics.
#define STUDIO_DECAL_DEBUG_MASK 0

static void SD_DebugLine(const float* a, const float* b,
	float r, float g, float blue)
{
	glColor4f(r, g, blue, 1.0f);
	glBegin(GL_LINES);
	glVertex3f(a[0], a[1], a[2]);
	glVertex3f(b[0], b[1], b[2]);
	glEnd();
}

static void SD_DebugDrawHit(const studio_decal_impact_t& hit)
{
#if (STUDIO_DECAL_DEBUG_MASK & 1)
	const float s = hit.size * 0.12f;
	float a[3], b[3];
	for (int axis = 0; axis < 3; ++axis)
	{
		VectorCopy(hit.position, a);
		VectorCopy(hit.position, b);
		a[axis] -= s; b[axis] += s;
		SD_DebugLine(a, b, 0.0f, 1.0f, 0.0f); // green hit cross
	}
	VectorCopy(hit.position, a);
	b[0] = a[0] + hit.normal[0] * hit.size;
	b[1] = a[1] + hit.normal[1] * hit.size;
	b[2] = a[2] + hit.normal[2] * hit.size;
	SD_DebugLine(a, b, 1.0f, 1.0f, 0.0f); // yellow impact normal
#endif
}

static void SD_DebugDrawFragment(const studio_decal_fragment_t& fragment,
	float(*boneMatrices)[MAXSTUDIOBONES][3][4])
{
#if (STUDIO_DECAL_DEBUG_MASK & 2)
	if (!fragment.active || fragment.polygonCount < 3 || !boneMatrices)
		return;
	float points[STUDIO_DECAL_MAX_POLY_VERTS][3];
	for (int i = 0; i < fragment.polygonCount; ++i)
		if (!SD_EvaluateFragmentVertex(fragment, i, boneMatrices, points[i]))
			return;
	glColor4f(0.0f, 1.0f, 1.0f, 1.0f); // cyan = final skinned decal polygon
	glBegin(GL_LINE_LOOP);
	for (int i = 0; i < fragment.polygonCount; ++i)
		glVertex3f(points[i][0], points[i][1], points[i][2]);
	glEnd();
#endif
}

static void SD_DebugBeginOverlay()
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

static void SD_DebugEndOverlay()
{
	glDepthMask(GL_TRUE);
	glPopAttrib();
}


// Log one representative rendered polygon per impact (not every triangle).
// Comparing its centroid with the saved hit point exposes draw-time drift.
static float SD_DebugPolygonArea3D(const float points[STUDIO_DECAL_MAX_POLY_VERTS][3], int count)
{
	if (count < 3) return 0.0f;
	float areaVector[3] = { 0.0f, 0.0f, 0.0f };
	for (int i = 1; i + 1 < count; ++i)
	{
		float a[3] = { points[i][0] - points[0][0], points[i][1] - points[0][1], points[i][2] - points[0][2] };
		float b[3] = { points[i + 1][0] - points[0][0], points[i + 1][1] - points[0][1], points[i + 1][2] - points[0][2] };
		float c[3];
		c[0] = a[1] * b[2] - a[2] * b[1];
		c[1] = a[2] * b[0] - a[0] * b[2];
		c[2] = a[0] * b[1] - a[1] * b[0];
		areaVector[0] += c[0]; areaVector[1] += c[1]; areaVector[2] += c[2];
	}
	return 0.5f * (float)sqrt(areaVector[0] * areaVector[0] + areaVector[1] * areaVector[1] + areaVector[2] * areaVector[2]);
}

// Log one representative polygon per impact. Capture-time and draw-time metrics
// reveal whether drift is introduced by bone evaluation/animation.
static void SD_DebugLogDrawSample(const studio_decal_fragment_t& fragment,
	float(*boneMatrices)[MAXSTUDIOBONES][3][4])
{
#if (STUDIO_DECAL_DEBUG_MASK & 4)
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
		(hitDelta[0] * hitDelta[0] + hitDelta[1] * hitDelta[1] + hitDelta[2] * hitDelta[2]) < 0.0001f;
	if (sameImpact)
		return;

	float points[STUDIO_DECAL_MAX_POLY_VERTS][3];
	float drawCenter[3] = { 0.0f, 0.0f, 0.0f };
	int evaluated = 0;
	for (int i = 0; i < fragment.polygonCount; ++i)
	{
		if (!SD_EvaluateFragmentVertex(fragment, i, boneMatrices, points[i]))
			return;
		for (int k = 0; k < 3; ++k) drawCenter[k] += points[i][k];
		++evaluated;
	}
	if (evaluated < 3)
		return;
	for (int k = 0; k < 3; ++k) drawCenter[k] /= (float)evaluated;
	const float drawArea = SD_DebugPolygonArea3D(points, evaluated);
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
		"[StudioDecal METRICS] ent=%d hit=(%.2f %.2f %.2f) "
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
	VectorCopy(fragment.impactPosition, lastHit);
#endif
}