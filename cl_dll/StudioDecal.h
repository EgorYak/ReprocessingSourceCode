#pragma once
#include <math.h>

#define BLOOD_DECAL_MAX_POLY_VERTS 8
#define BLOOD_DECAL_MAX_FRAGMENTS 1024
#define BLOOD_DECAL_MAX_PENDING 128
#define BLOOD_DECAL_TEXTURE_SIZE 16

// Platform boundary

#if defined(_WIN32)
    // The Windows SDK and GoldSrc headers both use HSPRITE.
    // Rename the Windows declaration while including windows.h.
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #define HSPRITE WINDOWS_HSPRITE
    #include <windows.h>
    #undef HSPRITE

    #include <GL/gl.h>

    static inline int BD_StrCaseCmp(const char* a, const char* b)
    {
        return _stricmp(a, b);
    }

#elif defined(__linux__)
    #include <strings.h>
    #include <GL/gl.h>

    static inline int BD_StrCaseCmp(const char* a, const char* b)
    {
        return strcasecmp(a, b);
    }

#else
    #error "BloodDecal: unsupported platform (expected Windows or Linux)"
#endif

// Geometry-only clipping and skinning helpers

struct blood_decal_vertex_t
{
    float bary[3];
    float u, v;
};

struct blood_decal_triangle_t
{
    unsigned short vertex[3];
    unsigned char bone[3];
    blood_decal_vertex_t polygon[BLOOD_DECAL_MAX_POLY_VERTS];
    unsigned char polygonCount;
};

struct blood_decal_clip_vertex_t
{
    float p[3];       // World-space point at decal creation time.
    float bary[3];    // Coordinates in the original Studio triangle.
};

static inline void BD_Sub(const float* a,const float* b,float* o)
{ o[0]=a[0]-b[0]; o[1]=a[1]-b[1]; o[2]=a[2]-b[2]; }
static inline float BD_Dot(const float* a,const float* b)
{ return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
static inline void BD_Cross(const float* a,const float* b,float* o)
{ o[0]=a[1]*b[2]-a[2]*b[1]; o[1]=a[2]*b[0]-a[0]*b[2]; o[2]=a[0]*b[1]-a[1]*b[0]; }
static inline bool BD_Normalize(float* v)
{
    float l2=BD_Dot(v,v); if(l2<1.0e-12f) return false;
    float inv=1.0f/(float)sqrt(l2); v[0]*=inv; v[1]*=inv; v[2]*=inv; return true;
}

// Clip a position+barycentric polygon against dot(p,axis) <= limit.
// Output capacity is 12, sufficient for clipping a triangle by four planes.
static inline bool BD_ClipPlane(const blood_decal_clip_vertex_t* in,int inCount,
    blood_decal_clip_vertex_t* out,int& outCount,const float* axis,float limit)
{
    outCount=0; if(!in || !out || inCount<3) return false;
    for(int i=0;i<inCount;i++)
    {
        const blood_decal_clip_vertex_t& a=in[i];
        const blood_decal_clip_vertex_t& b=in[(i+1)%inCount];
        float da=BD_Dot(a.p,axis)-limit, db=BD_Dot(b.p,axis)-limit;
        bool ia=da<=1.0e-5f, ib=db<=1.0e-5f;
        if(ia) { if(outCount>=12) return false; out[outCount++]=a; }
        if(ia!=ib)
        {
            float den=da-db; if(fabs(den)<1.0e-12f) continue;
            float t=da/den; if(outCount>=12) return false;
            blood_decal_clip_vertex_t& q=out[outCount++];
            for(int k=0;k<3;k++) { q.p[k]=a.p[k]+(b.p[k]-a.p[k])*t; q.bary[k]=a.bary[k]+(b.bary[k]-a.bary[k])*t; }
        }
    }
    return outCount>=3;
}

// Build the decal fragment for one already-skinned source triangle.
// right/up are orthonormal world-space decal axes; size is the square footprint width.
// The result retains source-triangle barycentrics, not bone-local coordinates.
static inline bool BD_BuildTriangleFragment(const float tri[3][3],const float hit[3],
    const float rightIn[3],const float upIn[3],float size,
    blood_decal_vertex_t* result,int& resultCount)
{
    resultCount=0; if(!tri || !hit || !result || size<=0.0001f) return false;
    float right[3]={rightIn[0],rightIn[1],rightIn[2]};
    float up[3]={upIn[0],upIn[1],upIn[2]};
    if(!BD_Normalize(right) || !BD_Normalize(up)) return false;
    float normal[3]; BD_Cross(right,up,normal); if(!BD_Normalize(normal)) return false;
    // Do not reject by source-triangle winding. Studio meshes can expose either
    // winding, and the decal pass disables GL face culling.

    blood_decal_clip_vertex_t a[12],b[12];
    for(int i=0;i<3;i++) { for(int k=0;k<3;k++) a[i].p[k]=tri[i][k]; a[i].bary[0]=a[i].bary[1]=a[i].bary[2]=0.0f; a[i].bary[i]=1.0f; }
    int count=3,next=0; float half=size*0.5f;
    // right <= hit.right + half
    if(!BD_ClipPlane(a,count,b,next,right,BD_Dot(hit,right)+half)) return false;
    count=next; for(int i=0;i<count;i++) a[i]=b[i];
    // -right <= -hit.right + half
    float neg[3]={-right[0],-right[1],-right[2]};
    if(!BD_ClipPlane(a,count,b,next,neg,-BD_Dot(hit,right)+half)) return false;
    count=next; for(int i=0;i<count;i++) a[i]=b[i];
    if(!BD_ClipPlane(a,count,b,next,up,BD_Dot(hit,up)+half)) return false;
    count=next; for(int i=0;i<count;i++) a[i]=b[i];
    float negUp[3]={-up[0],-up[1],-up[2]};
    if(!BD_ClipPlane(a,count,b,next,negUp,-BD_Dot(hit,up)+half)) return false;
    count=next; if(count>BLOOD_DECAL_MAX_POLY_VERTS) return false;

    float hitR=BD_Dot(hit,right), hitU=BD_Dot(hit,up);
    for(int i=0;i<count;i++)
    {
        for(int k=0;k<3;k++) result[i].bary[k]=b[i].bary[k];
        result[i].u=(BD_Dot(b[i].p,right)-hitR)/size+0.5f;
        result[i].v=(BD_Dot(b[i].p,up)-hitU)/size+0.5f;
    }
    resultCount=count; return true;
}

static inline void BD_TransformPoint(const float m[3][4],const float p[3],float o[3])
{ for(int r=0;r<3;r++) o[r]=m[r][0]*p[0]+m[r][1]*p[1]+m[r][2]*p[2]+m[r][3]; }

// mtx = StudioGetBoneTransform() array: [MAXSTUDIOBONES][3][4].
static inline void BD_EvaluateBarycentric(const float source[3][3],const unsigned char bone[3],
    float (*mtx)[MAXSTUDIOBONES][3][4],const float bary[3],float out[3])
{
    float world[3][3];
    for(int i=0;i<3;i++) BD_TransformPoint((*mtx)[bone[i]],source[i],world[i]);
    for(int k=0;k<3;k++) out[k]=world[0][k]*bary[0]+world[1][k]*bary[1]+world[2][k]*bary[2];
}

struct blood_decal_fragment_t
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
    blood_decal_vertex_t polygon[BLOOD_DECAL_MAX_POLY_VERTS];
    unsigned char polygonCount;
};

static inline void BD_ClearFragment(blood_decal_fragment_t& f)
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
static inline bool BD_StoreFragment(
    blood_decal_fragment_t& out,
    int entityIndex,
    model_t* ownerModel,
    int bodyPartIndex,
    int subModelIndex,
    const float impactPosition[3],
    const unsigned short sourceVertex[3],
    const unsigned char sourceBone[3],
    const float sourcePosition[3][3],
    const blood_decal_vertex_t* polygon,
    int polygonCount,
    float now,
    float lifeTime,
	int type)
{
if (entityIndex <= 0 || !ownerModel ||
    !impactPosition || !sourceVertex || !sourceBone || !sourcePosition ||
    !polygon || polygonCount < 3 ||
    polygonCount > BLOOD_DECAL_MAX_POLY_VERTS ||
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
static inline bool BD_EvaluateFragmentSourceTriangle(
    const blood_decal_fragment_t& fragment,
    float (*boneMatrices)[MAXSTUDIOBONES][3][4],
    float world[3][3])
{
    if (!fragment.active || !boneMatrices || !world)
        return false;

    for (int i = 0; i < 3; ++i)
    {
        if (fragment.sourceBone[i] >= MAXSTUDIOBONES)
            return false;
        BD_TransformPoint((*boneMatrices)[fragment.sourceBone[i]],
                          fragment.sourcePosition[i], world[i]);
    }
    return true;
}

static inline void BD_InterpolateFragmentVertex(
    const blood_decal_fragment_t& fragment,
    int polygonVertex,
    const float world[3][3],
    float out[3])
{
    const blood_decal_vertex_t& p = fragment.polygon[polygonVertex];
    for (int k = 0; k < 3; ++k)
        out[k] = world[0][k] * p.bary[0] +
                 world[1][k] * p.bary[1] +
                 world[2][k] * p.bary[2];
}

// Compatibility helper for debug/diagnostic code.
static inline bool BD_EvaluateFragmentVertex(
    const blood_decal_fragment_t& fragment,
    int polygonVertex,
    float (*boneMatrices)[MAXSTUDIOBONES][3][4],
    float out[3])
{
    if (!fragment.active || polygonVertex < 0 ||
        polygonVertex >= fragment.polygonCount || !boneMatrices || !out)
        return false;
    float world[3][3];
    if (!BD_EvaluateFragmentSourceTriangle(fragment, boneMatrices, world))
        return false;
    BD_InterpolateFragmentVertex(fragment, polygonVertex, world, out);
    return true;
}

// Linear fade in the final 20% of life. Returns false when expired.
static inline bool BD_UpdateFragmentLife(
    blood_decal_fragment_t& fragment,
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

// Studio-mesh capture for GoldSrc blood decals.

struct blood_decal_impact_t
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

struct blood_decal_capture_stats_t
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

struct blood_decal_capture_context_t
{
    studiohdr_t* header;
    mstudiomodel_t* subModel;
    float (*boneMatrices)[MAXSTUDIOBONES][3][4];
    blood_decal_impact_t* impact;
    blood_decal_fragment_t* fragments;
    int fragmentCapacity;
    int* fragmentCount;
    int* overwriteIndex; // Ring-buffer cursor used only after storage is full.
    blood_decal_capture_stats_t* stats;
    int currentBodyPartIndex;
    int currentSubModelIndex;
};

static inline void BD_MakeImpactBasis(const float normalIn[3], float right[3], float up[3])
{
    float n[3] = { normalIn[0], normalIn[1], normalIn[2] };
    if (!BD_Normalize(n)) { n[0]=0.0f; n[1]=0.0f; n[2]=1.0f; }
    float axis[3] = { 0.0f, 0.0f, 1.0f };
    if (fabs(n[2]) > 0.92f) { axis[0]=0.0f; axis[1]=1.0f; axis[2]=0.0f; }
    BD_Cross(axis, n, right);
    if (!BD_Normalize(right)) { right[0]=1.0f; right[1]=0.0f; right[2]=0.0f; }
    BD_Cross(n, right, up);
    BD_Normalize(up);
}

// Compute clipped polygon centroid and 3D area from its barycentric coordinates.
// This measures the actual clipped polygon, not the source triangle centroid.
static inline bool BD_CapturePolygonMetrics(
    const float sourceWorld[3][3],
    const blood_decal_vertex_t* polygon,
    int polygonCount,
    float centerOut[3],
    float* areaOut)
{
    if (!polygon || polygonCount < 3 || !centerOut || !areaOut)
        return false;
    float points[BLOOD_DECAL_MAX_POLY_VERTS][3];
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
        BD_Sub(points[i], points[0], a);
        BD_Sub(points[i + 1], points[0], b);
        BD_Cross(a, b, cross);
        areaVector[0] += cross[0];
        areaVector[1] += cross[1];
        areaVector[2] += cross[2];
    }
    *areaOut = 0.5f * (float)sqrt(BD_Dot(areaVector, areaVector));
    return true;
}

static inline bool BD_CaptureOneStudioTriangle(
    blood_decal_capture_context_t& c,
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
        BD_TransformPoint((*c.boneMatrices)[bones[v]], source[v], world[v]);
        if (c.stats)
        {
            for (int k=0;k<3;k++)
            {
                if (!c.stats->haveVertexBounds || world[v][k] < c.stats->minVertex[k]) c.stats->minVertex[k]=world[v][k];
                if (!c.stats->haveVertexBounds || world[v][k] > c.stats->maxVertex[k]) c.stats->maxVertex[k]=world[v][k];
            }
            float d[3]={world[v][0]-c.impact->position[0],world[v][1]-c.impact->position[1],world[v][2]-c.impact->position[2]};
            float dn[3]={c.impact->normal[0],c.impact->normal[1],c.impact->normal[2]};
            float ad=(float)fabs(BD_Dot(d,dn));
            if (ad < c.stats->minAbsPlaneDistance) c.stats->minAbsPlaneDistance=ad;
            c.stats->haveVertexBounds=true;
        }
    }

    float right[3], up[3];
    BD_MakeImpactBasis(c.impact->normal, right, up);
    blood_decal_vertex_t polygon[BLOOD_DECAL_MAX_POLY_VERTS];
    int polygonCount=0;
    if (!BD_BuildTriangleFragment(world, c.impact->position, right, up,
                                  c.impact->size, polygon, polygonCount))
    { if (c.stats) ++c.stats->clipRejected; return false; }
    float captureCenter[3] = {0.0f, 0.0f, 0.0f};
    float captureArea = 0.0f;
    if (!BD_CapturePolygonMetrics(world, polygon, polygonCount, captureCenter, &captureArea))
        return false;
    if (captureArea < 1.0e-4f && c.stats)
        ++c.stats->degeneratePolygons;

    // Test the actual clipped polygon against a finite slab around the impact
    // plane. Signed distance is linear over the polygon, so its vertex min/max
    // fully determine whether any part of it intersects the slab.
    float planeNormal[3];
    BD_Cross(right, up, planeNormal);
    if (!BD_Normalize(planeNormal))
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
        const float signedDistance = BD_Dot(delta, planeNormal);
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
    blood_decal_fragment_t& out=c.fragments[destinationIndex];
	if (!BD_StoreFragment(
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
static inline bool BD_StudioRangeValid(const studiohdr_t* header, int offset, unsigned int bytes)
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
static inline bool BD_CaptureStudioMesh(
    blood_decal_capture_context_t& c,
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
    if (!BD_StudioRangeValid(c.header, mesh->triindex, sizeof(short)))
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
                BD_CaptureOneStudioTriangle(c, tri, vertexBones, studioVertices);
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

static inline void BD_CaptureStudioSubModel(
    blood_decal_capture_context_t& c,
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
    if (!BD_StudioRangeValid(c.header, subModel->vertinfoindex, vertexCount * sizeof(byte)))
    { if (c.stats) ++c.stats->invalidVertexBoneRange; return; }
    if (!BD_StudioRangeValid(c.header, subModel->vertindex, vertexCount * sizeof(Vector)))
    { if (c.stats) ++c.stats->invalidVertexDataRange; return; }
    if (!BD_StudioRangeValid(c.header, subModel->meshindex, meshCount * sizeof(mstudiomesh_t)))
    { if (c.stats) ++c.stats->invalidMeshRange; return; }

    c.subModel = subModel;
    const byte* vertexBones = base + subModel->vertinfoindex;
    const Vector* studioVertices = (const Vector*)(base + subModel->vertindex);
    mstudiomesh_t* meshes = (mstudiomesh_t*)(base + subModel->meshindex);
    if (c.stats) ++c.stats->submodels;
    for (unsigned int i = 0; i < meshCount; ++i)
    {
        if (c.stats) ++c.stats->meshes;
        BD_CaptureStudioMesh(c, &meshes[i], vertexBones, studioVertices);
    }
}

// decal draw helper
static GLuint g_BloodDecalTexture = 0;

static unsigned int BD_TextureHash(unsigned int x, unsigned int y)
{
    unsigned int n = x * 374761393u + y * 668265263u + 0x9E3779B9u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return n ^ (n >> 16);
}

static void BD_GetDecalTypeColor(int type, float color[3])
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

static bool BD_CreateBloodTexture()
{
    if (g_BloodDecalTexture)
        return true;

    unsigned char pixels[BLOOD_DECAL_TEXTURE_SIZE * BLOOD_DECAL_TEXTURE_SIZE * 4];
    const float center = (BLOOD_DECAL_TEXTURE_SIZE - 1) * 0.5f;
    const float invRadius = 1.0f / (BLOOD_DECAL_TEXTURE_SIZE * 0.48f);

    for (int y = 0; y < BLOOD_DECAL_TEXTURE_SIZE; ++y)
    {
        for (int x = 0; x < BLOOD_DECAL_TEXTURE_SIZE; ++x)
        {
            const float dx = (x - center) * invRadius;
            const float dy = (y - center) * invRadius;
            const float r = (float)sqrt(dx * dx + dy * dy);
            const unsigned int h = BD_TextureHash((unsigned int)x, (unsigned int)y);
            const float noise = 0.78f + 0.22f * ((h & 255u) / 255.0f);
            float edge = 1.0f - r;
            if (edge < 0.0f) edge = 0.0f;
            if (edge > 1.0f) edge = 1.0f;
            // Dense center, irregular softened perimeter.
            float alpha = edge * edge * noise;
            if (r > 0.90f && ((h >> 8) & 3u) != 0u)
                alpha *= 0.25f;
            const int p = (y * BLOOD_DECAL_TEXTURE_SIZE + x) * 4;
			pixels[p + 0] = 255;
			pixels[p + 1] = 255;
			pixels[p + 2] = 255;
            pixels[p + 3] = (unsigned char)(alpha * 238.0f);
        }
    }

    // Texture creation happens on first decal draw; preserve the engine's
    // current texture binding as well as parameters/enables.
    glPushAttrib(GL_TEXTURE_BIT);
    glGenTextures(1, &g_BloodDecalTexture);
    if (!g_BloodDecalTexture)
    {
        glPopAttrib();
        return false;
    }

    glBindTexture(GL_TEXTURE_2D, g_BloodDecalTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
        BLOOD_DECAL_TEXTURE_SIZE, BLOOD_DECAL_TEXTURE_SIZE,
        0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glPopAttrib();
    return true;
}

// Begin one batch for all decals belonging to the currently rendered entity.
static bool BD_BeginBloodDecalBatch(float lightScale)
{
    if (!BD_CreateBloodTexture())
        return false;

    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TEXTURE_BIT |
                 GL_CURRENT_BIT | GL_DEPTH_BUFFER_BIT | GL_POLYGON_BIT);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, g_BloodDecalTexture);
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

static void BD_DrawBloodFragmentGL(
    const blood_decal_fragment_t& fragment,
    float (*boneMatrices)[MAXSTUDIOBONES][3][4],
    float alpha,
    float lightScale)
{
    if (!fragment.active || fragment.polygonCount < 3 || !boneMatrices)
        return;

    float sourceWorld[3][3];
    if (!BD_EvaluateFragmentSourceTriangle(fragment, boneMatrices, sourceWorld))
        return;

    if (lightScale < 0.0f) lightScale = 0.0f;
    if (lightScale > 1.0f) lightScale = 1.0f;
    float decalColor[3];
    BD_GetDecalTypeColor(fragment.type, decalColor);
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
            BD_InterpolateFragmentVertex(fragment, index, sourceWorld, p);
            glTexCoord2f(fragment.polygon[index].u, fragment.polygon[index].v);
            glVertex3f(p[0], p[1], p[2]);
        }
    }
}

static void BD_EndBloodDecalBatch()
{
    glEnd();
    glPopAttrib();
}

static void BD_DeleteBloodTexture()
{
    if (g_BloodDecalTexture)
    {
        glDeleteTextures(1, &g_BloodDecalTexture);
        g_BloodDecalTexture = 0;
    }
}

// triangle-command decoder

struct blood_studio_triangle_t
{
    unsigned short vertex[3];
    unsigned short normal[3];
    short s[3];
    short t[3];
};

typedef void (*blood_studio_triangle_callback_t)(
    const blood_studio_triangle_t& triangle, void* userData);

// Decode mstudiomesh_t::triindex commands.
// Each command vertex is four shorts: vert index, normal index, s, t.
// Positive count = strip; negative count = fan; zero = terminator.
// Returns number of triangles emitted; malformed streams stop safely.
static inline int BloodStudioDecodeMeshTriangles(
    const short* commands,
    int maxShorts,
    blood_studio_triangle_callback_t callback,
    void* userData)
{
    if (!commands || maxShorts <= 0 || !callback)
        return 0;

    int cursor = 0;
    int emitted = 0;
    while (cursor < maxShorts)
    {
        const int signedCount = commands[cursor++];
        if (signedCount == 0)
            break;

        const int count = signedCount < 0 ? -signedCount : signedCount;
        if (count < 3 || count > 4096)
            break;
        if (cursor + count * 4 > maxShorts)
            break;

        // Read a command's vertices into a bounded temporary stream.
        // GoldSrc meshes are small; the hard cap also protects malformed MDLs.
        unsigned short v[4096], n[4096];
        short s[4096], t[4096];
        for (int i = 0; i < count; ++i)
        {
            v[i] = (unsigned short)commands[cursor + i * 4 + 0];
            n[i] = (unsigned short)commands[cursor + i * 4 + 1];
            s[i] = commands[cursor + i * 4 + 2];
            t[i] = commands[cursor + i * 4 + 3];
        }
        cursor += count * 4;

        for (int i = 2; i < count; ++i)
        {
            blood_studio_triangle_t tri;
            if (signedCount > 0)
            {
                // Triangle strip winding alternates for consistent facing.
                if (i & 1)
                {
                    tri.vertex[0] = v[i - 1]; tri.normal[0] = n[i - 1]; tri.s[0] = s[i - 1]; tri.t[0] = t[i - 1];
                    tri.vertex[1] = v[i - 2]; tri.normal[1] = n[i - 2]; tri.s[1] = s[i - 2]; tri.t[1] = t[i - 2];
                }
                else
                {
                    tri.vertex[0] = v[i - 2]; tri.normal[0] = n[i - 2]; tri.s[0] = s[i - 2]; tri.t[0] = t[i - 2];
                    tri.vertex[1] = v[i - 1]; tri.normal[1] = n[i - 1]; tri.s[1] = s[i - 1]; tri.t[1] = t[i - 1];
                }
                tri.vertex[2] = v[i]; tri.normal[2] = n[i]; tri.s[2] = s[i]; tri.t[2] = t[i];
            }
            else
            {
                tri.vertex[0] = v[0]; tri.normal[0] = n[0]; tri.s[0] = s[0]; tri.t[0] = t[0];
                tri.vertex[1] = v[i - 1]; tri.normal[1] = n[i - 1]; tri.s[1] = s[i - 1]; tri.t[1] = t[i - 1];
                tri.vertex[2] = v[i]; tri.normal[2] = n[i]; tri.s[2] = s[i]; tri.t[2] = t[i];
            }
            callback(tri, userData);
            ++emitted;
        }
    }
    return emitted;
}