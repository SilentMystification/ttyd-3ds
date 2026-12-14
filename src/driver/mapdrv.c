// Map driver: loads map.dat (joints, materials, animations), builds the display lists, and animates,
// culls and draws the map objects.
#ifdef TARGET_PORT
#ifdef TARGET_PORT
#include "port_formats.h"
#endif
#include "port_disc_data.h"
#include "port_addr.h"
#include "port3ds/gamepar.h"
#include "port3ds/widescreen.h"
#include "plat/job.h"
#include "plat/plat.h"
#include <stdlib.h>
#include "port3ds/gxmemo.h" // npcmemo: GX setter-run memos
#include "port3ds/mapcost.h" // Debug-mode map draw cost timers (gxthreadstats=N); MC_LAP is a no-op off the port
#define MC_LAP(b) mc_lap(b)
extern s32 entry_n;           // dispdrv.c: dispEntry calls so far this frame (gamecnt, mapdispjob)
extern struct DispEntry* pDispWork; // dispdrv.c: this frame's dispEntry records (mapdispjob=2 compares them)
static void portMapJobQuiesce(void); // mapjob: the job must not read objects that are freed or moved
static void nmapStale(s32 group); // nmap (before _mapDispMapObj)
static void nmapFreeAll(void);
#endif
#include "driver/mapdrv.h"
#include "driver/animdrv.h"
#include "driver/arcdrv.h"
#include "driver/dispdrv.h"
#include "manager/filemgr.h"
#include "manager/dvdmgr.h"
#include "manager/arammgr.h"
#include "mario/mariost.h"
#include "memory.h"
#include "system.h"
#include "texPalette.h"
#include "version.h"
#include "driver/offscreendrv.h"
#include "driver/camdrv.h"
#include "driver/lightdrv.h"
#include "driver/shadowdrv.h"
#include "driver/envdrv.h"
#include "libc_decls.h"
#include "gxsub.h"
#include <math.h>
#include "driver/hitdrv.h"
#ifdef TARGET_PORT
// nmap calls these too: kept inline in the map draw path as with one caller (the LTO inlining trap)
static inline __attribute__((always_inline)) void mapSetPolygonVtxDesc(MapObject* obj, MapFileMesh* mesh);
static inline __attribute__((always_inline)) s32 mapSetLight(MapObject* obj, LightEntry** lights);
#endif
/** Single-precision sine for this file, routed through the double sin() of math.h. */
#ifdef TARGET_PORT
#define sinf mapdrv_sinf // the C library declares its own sinf
#endif
static inline f32 sinf(f32 x) {
    return sin(x);
}
#include <string.h>
#ifdef TARGET_PORT
// The LZ77 header word of a compressed map archive (0x10, then a u24 little-endian size), as the GameCube's
// big-endian load reads it.
#define MAP_LZ77_HEADER(p) ((u32)((u8*)(p))[0] << 24 | (u32)((u8*)(p))[1] << 16 | (u32)((u8*)(p))[2] << 8 | ((u8*)(p))[3])
#else
#define MAP_LZ77_HEADER(p) (*(u32*)(p))
#endif

static void mapBuildTexture(MapObject* obj, TEXPalette* texture, void* table);
static void _mapDispMapGrp(CameraId cam, MapObject* obj);
static void _mapDispMapGrp_NoMaterial(CameraId cam, MapObject* obj);
static void _mapDispMapObj(CameraId cam, MapObject* obj);
static void _mapDispMapObj_NoMaterial(CameraId cam, MapObject* obj);
static MapObject* _mapEnt(MapFileJoint* joint, MapObject* parent, Mtx mtx, s32 index);
static void _mapLoad(MapWork* wp, BOOL group, const char* map);
static void _setOffScrnId(MapObject* obj, s32 id, BOOL doNext);
static void makeDisplayList(BOOL group);
static MapObject* mapEntry(MapFileJoint* joint, Mtx mtx, s32 index);
static MapObject* mapEntrySub(MapFileJoint* joint, MapObject* parent, Mtx mtx, BOOL isRoot, s32 index);
static void mapFlgOff(MapObject* obj, u32 flags, BOOL doNext);
static void mapFlgOn(MapObject* obj, u32 flags, BOOL doNext);
void mapGetBoundingBox(Vec* min, Vec* max);
static void mapGetJointsSub(MapFileJoint* joint, s32* numJoints);
static void mapObjGetPosSub(MapObject* obj, Vec* sum, s32* count, BOOL doNext);
static void mapReCalcMatrix(MapObject* obj, Mtx mtx, BOOL force);
#ifdef TARGET_PORT
static void portMapReCalc(MapObject* root, Mtx mtx); // mapmtxjob: mapReCalcMatrix(root, mtx, 0), subtrees in parallel
#define MAP_RECALC_ROOT(root, mtx) portMapReCalc(root, mtx)
#else
#define MAP_RECALC_ROOT(root, mtx) mapReCalcMatrix(root, mtx, 0)
#endif
MapFileJoint* mapSearchDmdJoint(MapFileJoint* joint, const char* name);
static MapFileJoint* mapSearchDmdJointSub(MapFileJoint* joint, const char* name);
static MapFileJoint* mapSearchDmdJointSub2(MapFileJoint* joint, const char* name, const char* prefix);
static s32 mapSetLight(MapObject* obj, LightEntry** lights);
static void mapSetMaterial(MapObject* obj, void* material);
static void mapSetPolygon(MapObject* obj, MapFileMesh* mesh);
static void mapSetPolygonVtxDesc(MapObject* obj, MapFileMesh* mesh);
static void setColor(MapObject* obj, GXColor color, BOOL doNext);
static void mapDispMapGrp(CameraId cam, MapObject* obj);
static void mapDispMapGrp_bbox(CameraId cam, MapObject* obj);
static void mapDispMapGrp_off(CameraId cam, MapObject* obj);
static void mapDispMapObj(CameraId cam, MapObject* obj);
static void mapDispMapObj_bbox(CameraId cam, MapObject* obj);
static void mapDispMapObj_off(CameraId cam, MapObject* obj);

#define TWO_PI 6.28318530717958647692528676655900576839433879875021f

/** Frames per second of the map animation clock: PAL and the EU demo keep 60 even when the display runs at 50 Hz. */
static inline s32 mapAnimFps(void) {
#if VERSION >= VERSION_DEMO_EU
    return 60;
#else
    return gp->framerate;
#endif
}

//.bss
MapError error_data[32];

//.sbss
GXColor paper_ambient;
GXColor paperCraft_ambient;
GXTexObj projTexObj;
void* projTexImgRef;
Mtx projMtx;
BOOL __mapdrv_make_dl;
#if VERSION >= VERSION_JP
BOOL disableMapDraw;
#endif
s32 error_count;
BOOL error_flag;
MapObject* current_mp;
BOOL mapClipOffFlag;
s32 activeGroup;
MapWork* mapWork; // allocates two entries

static void mapGetJointsSub(MapFileJoint* joint, s32* numJoints);

// local prototypes
static void mapGetJointsSub(MapFileJoint* joint, s32* numJoints);
void mapGetBoundingBox(Vec* min, Vec* max);
void mapGetBoundingBox(Vec* min, Vec* max);
static void mapBuildTexture(MapObject* obj, TEXPalette* texture, void* table);
static void mapBuildTexture(MapObject* obj, TEXPalette* texture, void* table);
static MapObject* _mapEnt(MapFileJoint* joint, MapObject* parent, Mtx mtx, s32 index);
static MapObject* _mapEnt(MapFileJoint* joint, MapObject* parent, Mtx mtx, s32 index);
static MapObject* mapEntrySub(MapFileJoint* joint, MapObject* parent, Mtx mtx, BOOL isRoot, s32 index);
static MapObject* mapEntrySub(MapFileJoint* joint, MapObject* parent, Mtx mtx, BOOL isRoot, s32 index);
static MapObject* mapEntry(MapFileJoint* joint, Mtx mtx, s32 index);
static MapObject* mapEntry(MapFileJoint* joint, Mtx mtx, s32 index);
static void _mapLoad(MapWork* wp, BOOL group, const char* map);
static void makeDisplayList(BOOL group);
static void makeDisplayList(BOOL group);
// anim functions?
static void _mapLoad(MapWork* wp, BOOL group, const char* map);

/**
 * Records a missing map object or hit object name (type 0 map object, 1 hit object) in the 32-entry error ring
 * buffer error_data and sets error_flag; called by hitdrv, evt_door,
 * evt_bero and evt_movefloor when a name lookup fails.
 */
void mapErrorEntry(s32 type, const char* name) { // 1:1
    MapError* error = error_data;

    error += error_count;
    error->type = type;
    strncpy(error->name, name, sizeof(error->name) - 1);
    error_flag = TRUE;
    error_count++;
    error_count %= 32;
}

/** Root directory of the map data on the disc, always "." (cam_road.c builds its file path from it). */
const char* getMapDataDvdRoot(void) {
    return ".";
}

#if VERSION >= VERSION_JP
/**
 * Stops mapDisp from drawing the map until the next map load or N_mapDispOn;
 * used by evt_map and win_root (the pause menu). Not in the demo.
 */
void N_mapDispOff(void) {
    disableMapDraw = TRUE;
}

/** Lets mapDisp draw the map again after N_mapDispOff. */
void N_mapDispOn(void) {
    disableMapDraw = FALSE;
}
#endif

/** The MapWork of the active group: index 0 is the field map, 1 the battle stage. */
MapWork* mapGetWork(void) {
    return &mapWork[activeGroup];
}

/** Which MapWork is active (0 field, 1 battle); lightdrv picks its light set from it. */
s32 mapGetActiveGroup(void) {
    return activeGroup;
}

/** Recursive helper of mapGetJoints: counts this joint, its children and its later siblings into *numJoints. */
static void mapGetJointsSub(MapFileJoint* joint, s32* numJoints) { // 1:1
    (*numJoints)++;
    if (joint->child) {
        mapGetJointsSub(joint->child, numJoints);
    }
    if (joint->next) {
        mapGetJointsSub(joint->next, numJoints);
    }
}

/**
 * Number of joints in the map.dat joint tree rooted at joint (the root plus all descendants, not its siblings);
 * sizes the MapObject and HitObject arrays.
 */
s32 mapGetJoints(MapFileJoint* joint) { // 1:1
    s32 numJoints;

    numJoints = 0;
    if (joint) {
        numJoints = 1;
        if (joint->child) {
            mapGetJointsSub(joint->child, &numJoints);
        }
    }
    return numJoints;
}

/**
 * World-space bounding box of the first map entry of the active group,
 * from the bbox corners of every joint that has geometry;
 * the box always includes the origin since min and max start at 0.
 */
void mapGetBoundingBox(Vec* min, Vec* max) {
    MapWork* wp = &mapWork[activeGroup];
    MapObject* obj;
    int i;
    Vec vec;

    *min = (Vec){0.0f, 0.0f, 0.0f};
    *max = (Vec){0.0f, 0.0f, 0.0f};
    obj = wp->entries[0].objects;
    for (i = 0; i < wp->entries[0].numJoints; i++, obj++) {
        if (obj->joints && obj->joints->partCount) {
            MTXMultVec(obj->modelWorldMtx, &obj->joints->bboxMin, &vec);
            if (min->x > vec.x)
                min->x = vec.x;
            if (min->y > vec.y)
                min->y = vec.y;
            if (min->z > vec.z)
                min->z = vec.z;
            if (max->x < vec.x)
                max->x = vec.x;
            if (max->y < vec.y)
                max->y = vec.y;
            if (max->z < vec.z)
                max->z = vec.z;
            MTXMultVec(obj->modelWorldMtx, &obj->joints->bboxMax, &vec);
            if (min->x > vec.x)
                min->x = vec.x;
            if (min->y > vec.y)
                min->y = vec.y;
            if (min->z > vec.z)
                min->z = vec.z;
            if (max->x < vec.x)
                max->x = vec.x;
            if (max->y < vec.y)
                max->y = vec.y;
            if (max->z < vec.z)
                max->z = vec.z;
        }
    }
}

/** Allocates and clears the two MapWork slots (field and battle) at boot; called once from mariost.c. */
void mapInit(void) {
    mapWork = __memAlloc(HEAP_DEFAULT, sizeof(MapWork) * 2);
    memset(mapWork, 0, sizeof(MapWork) * 2);
    activeGroup = 0;
    mapClipOffFlag = FALSE;
}

/** Index of the texture called name in the map's texture_table chunk, or -1. */
static inline s32 mapSearchTexName(MapTexTable* table, char* name) {
    s32 i;

    for (i = 0; i < table->count; i++) {
        if (strcmp(table->names[i], name) == 0) {
            return i;
        }
    }
    return -1;
}

/**
 * Points every material sampler of obj and its subtree at its image in the map's texture.tpl (matched by name,
 * falling back to image 0) and converts the TPL format code into the map's own texture format numbering.
 */
static void mapBuildTexture(MapObject* obj, TEXPalette* texture, void* table) {
    int i;
    int j;
    int k;
    int idx;
    MapMaterial* mat;
    MapMatSampler* sampler;
    TEXDescriptor* desc;

    for (i = 0; i < obj->joints->partCount; i++) {
        mat = obj->joints->parts[i].material;
        for (j = 0; j < mat->samplerCount; j++) {
            sampler = mat->samplers[j];
            k = mapSearchTexName(table, sampler->tex->name);
            idx = k;
            if (k == -1) {
                idx = 0;
            }
            desc = TEXGet(texture, idx);
            sampler->tex->data = desc->textureHeader->data;
            sampler->tex->width = desc->textureHeader->width;
            sampler->tex->height = desc->textureHeader->height;
            switch (desc->textureHeader->format) {
                case 4:
                    sampler->tex->format = 0;
                    break;
                    if (!k) {
                    }
                case 5:
                    sampler->tex->format = 1;
                    break;
                case 6:
                    sampler->tex->format = 2;
                    break;
                case 14:
                    sampler->tex->format = 3;
                    break;
                case 0:
                    sampler->tex->format = 4;
                    break;
                case 1:
                    sampler->tex->format = 5;
                    break;
                case 2:
                    sampler->tex->format = 6;
                    break;
                case 3:
                    sampler->tex->format = 7;
                    break;
                case 8:
                    sampler->tex->format = 8;
                    break;
                case 9:
                    sampler->tex->format = 9;
                    break;
                case 10:
                    sampler->tex->format = 10;
                    break;
            }
        }
    }
    if (obj->child) {
        mapBuildTexture(obj->child, texture, table);
    }
    if (obj->next) {
        mapBuildTexture(obj->next, texture, table);
    }
}

/**
 * Takes the next free MapObject of map entry index and fills it from joint:
 * local and world matrices (rotation in degrees), blend mode from the draw mode and the materials,
 * group and shadow flags, centre, and the bounding-box cull flag
 * when its centre-to-corner distance is under about 141 units. Panics on a joint without a draw mode.
 */
static MapObject* _mapEnt(MapFileJoint* joint, MapObject* parent, Mtx mtx, s32 index) {
    MapWork* wp = &mapWork[activeGroup];
    MapObject* obj;
    s32 i;
    Mtx trans, scale, rotX, rotY, rotZ;
    Vec a, b;

    obj = wp->entries[index].objects;
    for (i = 0; i < wp->entries[index].numJoints; i++, obj++) {
        if (!obj->joints)
            break;
    }
    obj->flags = 0;
    obj->joints = joint;
    obj->groupIndex = (s16)index;
    PSMTXTrans(trans, joint->translation.x, joint->translation.y, joint->translation.z);
    PSMTXScale(scale, joint->scale.x, joint->scale.y, joint->scale.z);
    PSMTXRotRad(rotX, 'x', 0.017453292f * joint->rotation.x);
    PSMTXRotRad(rotY, 'y', 0.017453292f * joint->rotation.y);
    PSMTXRotRad(rotZ, 'z', 0.017453292f * joint->rotation.z);
    PSMTXConcat(trans, rotZ, trans);
    PSMTXConcat(trans, rotY, trans);
    PSMTXConcat(trans, rotX, trans);
    PSMTXConcat(trans, scale, obj->localMtx);
    PSMTXConcat(mtx, obj->localMtx, obj->modelWorldMtx);
    PSMTXIdentity(obj->transformMtx);
    obj->flags |= MAPOBJ_FLAG_MTX_DIRTY;
    obj->cameraId = 4;
    obj->offscreenId = -1;
    obj->parent = parent;
    obj->next = NULL;
    obj->child = NULL;
    if (joint->drawMode) {
        if (joint->drawMode->modeFlags & MAP_DRAWMODE_NO_DEPTH) {
            obj->flags |= MAPOBJ_FLAG_NO_DEPTH;
        }
        switch (joint->drawMode->blendType) {
            case 0: {
                MapFileJoint* j = obj->joints;
                s32 k, n2 = 0, n1 = 0;
                for (i = 0; i < obj->joints->partCount; i++) {
                    u8 t = obj->joints->parts[i].material->blendMode;
                    if (t == 2) {
                        n2++;
                        if (!obj) {}
                    } else if (t == 1) {
                        if (1) {}
                        n1++;
                    }
                    for (k = 0; k < 8; k++) {
                        MapMatSampler* tex = obj->joints->parts[i].material->samplers[k];
                        if (!tex)
                            break;
                        t = tex->blendMode;
                        if (t == 2)
                            n2++;
                        else if (t == 1)
                            n1++;
                    }
                }
                if (n2)
                    obj->blendMode = 2;
                else if (n1)
                    obj->blendMode = 1;
                else
                    obj->blendMode = 0;
                break;
            }
            case 1: {
                u8 m = 0;
                if (obj->flags & MAPOBJ_FLAG_NO_DEPTH)
                    m = 3;
                obj->blendMode = m;
            } break;
            case 2:
                obj->blendMode = (obj->flags & MAPOBJ_FLAG_NO_DEPTH) ? 4 : 1;
                break;
            case 3:
                obj->blendMode = (obj->flags & MAPOBJ_FLAG_NO_DEPTH) ? 5 : 2;
                break;
        }
        if (joint->drawMode->modeFlags & MAP_DRAWMODE_GROUP) {
            obj->flags |= MAPOBJ_FLAG_GROUP;
            if (joint->drawMode->modeFlags & MAP_DRAWMODE_DEPTH_BIAS) {
                obj->flags |= MAPOBJ_FLAG_DEPTH_BIAS;
            }
            switch (joint->drawMode->blendType) {
                case 0:
                    obj->blendMode = 2;
                    break;
                case 1:
                    obj->blendMode = 0;
                    break;
                case 2:
                    obj->blendMode = 1;
                    break;
                case 3:
                default:
                    obj->blendMode = 2;
                    break;
            }
        }
        if (obj->flags & MAPOBJ_FLAG_GROUP) {
            if (parent && (parent->flags & MAPOBJ_FLAG_GROUP || parent->flags & MAPOBJ_FLAG_IN_GROUP)) {
                obj->flags &= ~MAPOBJ_FLAG_GROUP;
            }
        } else if (parent && (parent->flags & MAPOBJ_FLAG_GROUP || parent->flags & MAPOBJ_FLAG_IN_GROUP)) {
            obj->flags |= MAPOBJ_FLAG_IN_GROUP;
            if (parent->flags & MAPOBJ_FLAG_DEPTH_BIAS) {
                obj->flags |= MAPOBJ_FLAG_DEPTH_BIAS;
            }
        }
        if (joint->drawMode->modeFlags & MAP_DRAWMODE_CHAR_SHADOW) {
            obj->flags |= MAPOBJ_FLAG_CHAR_SHADOW;
        }
    } else {
#if VERSION <= VERSION_DEMO_JP
        OSPanic("mapdrv.c", 0x2c1, "\x83\x57\x83\x87\x83\x43\x83\x93\x83\x67\x82\xcc\x83\x66\x81\x5b\x83\x5e\x82\xcc\x8e\x77\x92\xe8\x82\xc9\x82\xa8\x82\xa9\x82\xb5\x82\xc8\x82\xe0\x82\xcc\x82\xaa\x82\xa0\x82\xe9\n");
#elif VERSION >= VERSION_DEMO_EU
        OSPanic("mapdrv.c", 0x2e8, "\x83\x57\x83\x87\x83\x43\x83\x93\x83\x67\x82\xcc\x83\x66\x81\x5b\x83\x5e\x82\xcc\x8e\x77\x92\xe8\x82\xc9\x82\xa8\x82\xa9\x82\xb5\x82\xc8\x82\xe0\x82\xcc\x82\xaa\x82\xa0\x82\xe9\n");
#else
        OSPanic("mapdrv.c", 0x2e5, "\x83\x57\x83\x87\x83\x43\x83\x93\x83\x67\x82\xcc\x83\x66\x81\x5b\x83\x5e\x82\xcc\x8e\x77\x92\xe8\x82\xc9\x82\xa8\x82\xa9\x82\xb5\x82\xc8\x82\xe0\x82\xcc\x82\xaa\x82\xa0\x82\xe9\n");
#endif
    }
    if (joint->partCount) {
        PSVECAdd(&joint->bboxMin, &joint->bboxMax, &obj->center);
        PSVECScale(&obj->center, &obj->center, 0.5f);
    } else {
        obj->center = joint->translation;
    }
    if (joint->partCount) {
        PSMTXMultVec(obj->modelWorldMtx, &obj->center, &a);
        PSMTXMultVec(obj->modelWorldMtx, &joint->bboxMax, &b);
        if (PSVECSquareDistance(&a, &b) < 20000.0f) {
            obj->flags |= MAPOBJ_FLAG_BBOX_CULL;
        }
    }
    return obj;
}

/**
 * Creates the MapObject for joint and, recursively, its children and (unless it is the root) its later siblings,
 * linking them into the child/next tree.
 */
static MapObject* mapEntrySub(MapFileJoint* joint, MapObject* parent, Mtx mtx, BOOL isRoot, s32 index) {
    MapObject* obj = _mapEnt(joint, parent, mtx, index);
    if (joint->child) {
        obj->child = mapEntrySub(joint->child, obj, obj->modelWorldMtx, FALSE, index);
    }
    if (!isRoot) {
        if (joint->next) {
            obj->next = mapEntrySub(joint->next, parent, mtx, FALSE, index);
        }
    }
    return obj;
}

/**
 * Allocates the MapObject array for map entry index, one per joint,
 * and builds the object tree from the root joint with world matrix mtx; returns the root object.
 */
static MapObject* mapEntry(MapFileJoint* joint, Mtx mtx, s32 index) {
    MapWork* wp = mapGetWork();
    u32 size;

    wp->entries[index].numJoints = mapGetJoints(joint);
    size = (((wp->entries[index].numJoints * sizeof(MapObject)) + 32) - 1) & ~(32 - 1);
    wp->entries[index].objects = _mapAlloc(size);
    memset(wp->entries[index].objects, 0, size);
    return mapEntrySub(joint, NULL, mtx, TRUE, index);
}

f32 (*shadowGetCharShadowProjTexMtx(void))[4];
f32 (*shadowGetDepthShadowDepthMtx(void))[4];
f32 (*shadowGetDepthShadowProjTexMtx(void))[4];
f32 (*shadowGetProjShadowProjTexMtx(void))[4];
static void mapSetMaterial(MapObject* obj, void* material);
static void mapSetMaterial(MapObject* obj, void* material);
static inline void mapResetPaperCraftAmbColor(void);

/**
 * Records the material setup and cull mode of each eligible part of map entry group into GX display lists,
 * in two passes (size, then copy into one buffer at the heap tail).
 * Only for ver1.02 map files, and skips light-masked parts and Mario's shadow receivers
 * while a character shadow projection is on.
 */
static void makeDisplayList(BOOL group) {
    static const GXCullMode culling[4] = {GX_CULL_FRONT, GX_CULL_BACK, GX_CULL_ALL, GX_CULL_NONE};
    MapEntry* e;
    MapWork* wp = mapGetWork();
    void* buf;
    int i;
    int j;
    int pass;
    u32 total;
    u8* dst;
    MapObject* obj;
    MapJointDrawMode* dm;
    s32 k;
    void* material;

    buf = _mapAlloc(0x10000);
    e = &wp->entries[group];
    __mapdrv_make_dl = TRUE;
    total = 0;
    for (pass = 0; pass < 2; pass++) {
        obj = e->objects;
#if VERSION >= VERSION_JP
        for (k = 0; k < 8; k++) {
            obj->displayList[k] = NULL;
            obj->displayListSize[k] = 0;
        }
#endif
        for (i = 0; i < wp->entries[group].numJoints; i++, obj++) {
            if (obj->joints->partCount < 1 || obj->joints->partCount > 8) {
                continue;
            }
            dm = obj->joints->drawMode;
            if (dm->modeFlags & MAP_DRAWMODE_NEAR_LIGHTS) {
                continue;
            }
            if (dm->lightMask) {
                continue;
            }
            if (shadowGetCharShadowProjection() && (obj->flags & MAPOBJ_FLAG_CHAR_SHADOW)) {
                continue;
            }
            if (!(e->flags & MAPENT_FLAG_VER_1_02)) {
                continue;
            }
            for (j = 0; j < obj->joints->partCount; j++) {
                material = obj->joints->parts[j].material;
                memset(buf, 0, 0x10000);
                DCInvalidateRange(buf, 0x10000);
                GXBeginDisplayList(buf, 0x10000);
                GXResetWriteGatherPipe();
                mapSetMaterial(obj, material);
                GXSetCullMode(culling[obj->joints->drawMode->cullMode]);
                obj->displayListSize[j] = GXEndDisplayList();
                if (pass == 0) {
                    total += obj->displayListSize[j];
                } else {
                    obj->displayList[j] = dst;
                    dst += obj->displayListSize[j];
                    memcpy(obj->displayList[j], buf, obj->displayListSize[j]);
                    DCFlushRange(obj->displayList[j], obj->displayListSize[j]);
                }
            }
        }
        if (pass == 0) {
            e->dispListSize = total;
            if (e->dispListSize) {
                e->dispListBuf = _mapAllocTail(e->dispListSize);
                dst = e->dispListBuf;
            } else {
                wp->entries[group].dispListBuf = NULL;
                break;
            }
        }
    }
    _mapFree(buf);
    __mapdrv_make_dl = FALSE;
#ifdef TARGET_PORT
    nmapStale(group); // nmap: the entry's retained parts are built again from these lists
#endif
}

/**
 * The playing map animation called animName in the active group's entries,
 * or NULL (inline twin of mapSearchAnmObj).
 */
static inline MapEntryAnimData* mapSearchAnmObj_inl(const char* animName) {
    MapEntry* entry;
    MapWork* wp = &mapWork[activeGroup];
    int j;
    int i;
    MapEntryAnimData* anim;

    entry = wp->entries;
    for (i = 0; i < wp->entries[0].count; entry++, i++) {
        anim = (MapEntryAnimData*)entry->animData;
        for (j = 0; j < entry->numAnims; j++, anim++) {
            if ((anim->flags & MAP_ANIM_FLAG_PLAYING) && !strcmp(anim->anim->name, animName)) {
                return anim;
            }
        }
    }
    return NULL;
}

/** The playing map animation called animName in the active group's entries, or NULL; no callers outside this file. */
MapEntryAnimData* mapSearchAnmObj(const char* animName) {
    MapWork* wp = &mapWork[activeGroup];
    MapEntry* entry;
    int j;
    int i;
    MapEntryAnimData* anim;

    entry = wp->entries;
    for (i = 0; i < wp->entries[0].count; entry++, i++) {
        anim = (MapEntryAnimData*)entry->animData;
        for (j = 0; j < entry->numAnims; j++, anim++) {
            if ((anim->flags & MAP_ANIM_FLAG_PLAYING) && !strcmp(anim->anim->name, animName)) {
                return (MapEntryAnimData*)anim;
            }
        }
    }
    return NULL;
}

/**
 * For the evt_map script helper: *valid is TRUE once the map animation animName has finished (or if it is not
 * playing), and *msLeft is the time left in milliseconds.
 */
void mapCheckAnimation(const char* animName, BOOL* valid, f32* msLeft) {
    MapEntryAnimData* anim = mapSearchAnmObj_inl(animName);

    *valid = FALSE;
    *msLeft = 0.0f;
    if (anim) {
        if (anim->flags & MAP_ANIM_FLAG_ENDED) {
            *valid = TRUE;
        }
        *msLeft = 1000.0f * (anim->anim->length - anim->time) / mapAnimFps();
    } else {
        *valid = TRUE;
    }
}

/**
 * Starts the map animation name from map.dat.
 * mode 0 plays once, 1 loops, 2 jumps to the end;
 * level 1-4 times it on the system level clock gp->systemLv0Time..Lv3Time,
 * 0 on the field or battle render clock. Called from evt_map and battle stage objects.
 */
void mapPlayAnimationLv(const char* name, s32 mode, s32 level) {
    MapEntryAnimData* anim = NULL;
    MapWork* wp;
    MapEntry* entry;
    int j;
    int i = 0;
    BOOL found = FALSE;
    OSTime t;

    wp = &mapWork[activeGroup];
    entry = wp->entries;
    for (i = 0; i < wp->entries[0].count; entry++, i++) {
        anim = (MapEntryAnimData*)entry->animData;
        for (j = 0; j < entry->numAnims; j++, anim++) {
            if (!strcmp(anim->anim->name, name)) {
                found = TRUE;
                break;
            }
        }
        if (found) {
            break;
        }
    }
    if (found) {
        anim->flags = 0;
        switch (level) {
            case 0:
                break;
            case 1:
                anim->flags |= MAP_ANIM_FLAG_LV0;
                break;
            case 2:
                anim->flags |= MAP_ANIM_FLAG_LV1;
                break;
            case 3:
                anim->flags |= MAP_ANIM_FLAG_LV2;
                break;
            case 4:
                anim->flags |= MAP_ANIM_FLAG_LV3;
                break;
        }
        if (anim->flags & MAP_ANIM_FLAG_LV0) {
            t = gp->systemLv0Time;
        } else if (anim->flags & MAP_ANIM_FLAG_LV1) {
            t = gp->systemLv1Time;
        } else if (anim->flags & MAP_ANIM_FLAG_LV2) {
            t = gp->systemLv2Time;
        } else if (anim->flags & MAP_ANIM_FLAG_LV3) {
            t = gp->systemLv3Time;
        } else if (gp->inBattle) {
            t = gp->renderTime;
        } else {
            t = gp->renderFieldTime;
        }
        anim->startTime = OSTicksToMilliseconds(t);
        anim->time = 0.0f;
        anim->rate = 1.0f;
        anim->flags |= MAP_ANIM_FLAG_PLAYING;
        if (mode == 1) {
            anim->flags |= MAP_ANIM_FLAG_LOOP;
        }
        if (mode == 2) {
            anim->startTime -= (u64)(1000.0f * anim->anim->length / mapAnimFps());
        }
    }
}

/** Pauses the playing map animation name; mapMain stops advancing it. */
void mapPauseAnimation(const char* name) {
    MapEntryAnimData* anim = mapSearchAnmObj_inl(name);
    if (anim) {
        anim->flags |= MAP_ANIM_FLAG_PAUSED;
    }
}

/** Resumes the map animation name paused by mapPauseAnimation, from the frame it stopped on. */
void mapReStartAnimation(const char* name) {
    MapEntryAnimData* anim = mapSearchAnmObj_inl(name);
    if (anim) {
        anim->flags |= MAP_ANIM_FLAG_RESUME;
    }
}

/** Pauses every map animation of the active group; the name argument is ignored. */
void mapPauseAnimationAll(const char* name) {
    MapWork* wp = &mapWork[activeGroup];
    MapEntry* entry = wp->entries;
    int j;
    int i;
    MapEntryAnimData* anim;

    for (i = 0; i < wp->entries[0].count; entry++, i++) {
        anim = (MapEntryAnimData*)entry->animData;
        for (j = 0; j < entry->numAnims; j++, anim++) {
            anim->flags |= MAP_ANIM_FLAG_PAUSED;
        }
    }
}

/** Resumes every paused map animation of the active group; the name argument is ignored. */
void mapReStartAnimationAll(const char* name) {
    MapWork* wp = &mapWork[activeGroup];
    MapEntry* entry = wp->entries;
    int j;
    int i;
    MapEntryAnimData* anim;

    for (i = 0; i < wp->entries[0].count; entry++, i++) {
        anim = (MapEntryAnimData*)entry->animData;
        for (j = 0; j < entry->numAnims; j++, anim++) {
            anim->flags |= MAP_ANIM_FLAG_RESUME;
        }
    }
}

/** Sets the speed multiplier of the playing map animation name (1.0 is normal speed). */
void mapSetPlayRate(const char* name, f32 rate) {
    MapEntryAnimData* anim = mapSearchAnmObj_inl(name);
    if (anim) {
        anim->rate = rate;
    }
}

MapFileJoint* mapSearchDmdJoint(MapFileJoint* joint, const char* name);
MapFileJoint* mapSearchDmdJoint(MapFileJoint* joint, const char* name);

/**
 * Pointer to the map.dat chunk with the given name (information, texture_table, light_table, ...) via the file's
 * chunk table, or NULL.
 */
static inline void* mapSearchChunk(MapHeader* header, const char* name) {
    u32 k;

    for (k = 0; k < header->file.chunkCount; k++) {
        if (!strcmp(&header->strings[header->chunks[k].string], name)) {
            return (u8*)header->data + header->chunks[k].offset;
        }
    }
    return NULL;
}

/**
 * Turns the file-relative pointers listed in the map.dat relocation table into real addresses by adding the data
 * base.
 */
static inline void mapLoadReloc_(MapEntry* entry) {
    u32 k;
    for (k = 0; k < (u32)entry->header.file.relCount; k++) {
        u32* rel = (u32*)((u8*)entry->header.data + entry->header.rel[k]);
#ifdef TARGET_PORT
        if (PORT_IS_UNRELOCATED(*rel, entry->header.data)) {
#else
        if (*rel <= 0x80000000) {
#endif
            *rel += (u32)entry->header.data;
        }
    }
}
/**
 * MWCC swaps == operands when the left side is a computed address (wp->entries[group]...);
 * through a pointer parameter the load stays on the left, as in the original (cmplw r0,r17).
 */
static inline BOOL mapHdrSizeOk_(MapHeader* h, u32 size) {
    return h->file.fileSize == size;
}

/**
 * Parses the map.dat header of entry group: locates the data, relocation, chunk,
 * extern and string sections after it and relocates the pointers.
 * Does nothing if the stored file size does not match the loaded size.
 */
static inline void mapLoadHeader_(MapWork* wp, BOOL group) {
    u32 datSize = wp->entries[group].datSize;
    u8* data = (u8*)wp->entries[group].dat;
    u32 sizeCheck;
    MapHeader* header = &wp->entries[group].header;
    if (header != NULL) {
        memset(header, 0, sizeof(MapHeader));
        wp->entries[group].header.loadFlags |= 1;
        memcpy(header, data, sizeof(MapFileHeader));
        if (mapHdrSizeOk_(&wp->entries[group].header, datSize)) {
            sizeCheck = sizeof(MapFileHeader);
            if ((u32)wp->entries[group].header.file.dataSize != 0u) {
                wp->entries[group].header.data = &data[sizeCheck];
                sizeCheck = wp->entries[group].header.file.dataSize;
                sizeCheck += sizeof(MapFileHeader);
            }
            if ((u32)wp->entries[group].header.file.relCount != 0u) {
                wp->entries[group].header.rel = (u32*)&data[sizeCheck];
                sizeCheck += 4 * wp->entries[group].header.file.relCount;
            }
            if ((u32)wp->entries[group].header.file.chunkCount != 0u) {
                wp->entries[group].header.chunks = (MapFileChunk*)&data[sizeCheck];
                sizeCheck += sizeof(MapFileChunk) * wp->entries[group].header.file.chunkCount;
            }
            if ((u32)wp->entries[group].header.file.externCount != 0u) {
                wp->entries[group].header.externs = (MapFileChunk*)&data[sizeCheck];
                sizeCheck += sizeof(MapFileChunk) * wp->entries[group].header.file.externCount;
            }
            if (sizeCheck < wp->entries[group].header.file.fileSize) {
                wp->entries[group].header.strings = (const char*)&data[sizeCheck];
            }
            wp->entries[group].header.rawFile = data;

            mapLoadReloc_(&wp->entries[group]);
        }
    }
}
// FAKE: chunk search written out here with k declared last, for the target k/w register order; same search
static inline void mapLoadAnim_(BOOL group) {
    MapWork* w;
    u32* animTbl;
    u32 n;
    u32 k;
    w = &mapWork[activeGroup];
    {
        MapEntry* e2 = &w->entries[group];
        for (k = 0; k < e2->header.file.chunkCount; k++) {
            if (!strcmp(&e2->header.strings[e2->header.chunks[k].string], "animation_table")) {
                animTbl = (u32*)((u8*)e2->header.data + e2->header.chunks[k].offset);
                goto found;
            }
        }
        animTbl = NULL;
    }
found:
    if (animTbl != NULL) {
        w->entries[group].numAnims = animTbl[0];
        if (w->entries[group].numAnims != 0) {
            n = OSRoundUp32B(w->entries[group].numAnims * 32);
            w->entries[group].animData = _mapAlloc(n);
            memset(w->entries[group].animData, 0, n);
            {
                MapEntryAnimData* a = w->entries[group].animData;
                int i;
                for (i = 0; i < w->entries[group].numAnims; i++) {
                    a->flags = 0;
                    a->anim = (MapAnimHeader*)*++animTbl;
                    a++;
                }
            }
        }
    }
}

// The demo keeps the full file names under ./map/<name>/.
#if VERSION <= VERSION_DEMO_JP
#define MAP_PATH_DAT "./map/%s/map.dat"
#define MAP_PATH_TPL "./map/%s/texture.tpl"
#define MAP_PATH_CAMROAD "./map/%s/camera_road.bin"
#else
#define MAP_PATH_DAT "./m/%s/d"
#define MAP_PATH_TPL "./m/%s/t"
#define MAP_PATH_CAMROAD "./m/%s/c"
#endif

/**
 * Loads map into entry group of wp: map.dat and texture.tpl from the archive or the disc,
 * the joint tree as map and hit objects (scaled x10), the map's lights and fog, the camera road (field only),
 * textures, bounding box corners, animation table and display lists.
 */
static void _mapLoad(MapWork* wp, BOOL group, const char* map) {
    MapFileInfo* info;
    u32 datSize, k;
    int i;
    u32 r4, r7, r0;
    u32 sizeCheck;
    char str1[128];
    char str2[128];
    char str3[128];
    DVDEntry* dvd;
    u8* data;
    MapHeader* header;

    error_flag = FALSE;
    error_count = 0;
    strncpy(wp->entries[group].name, map, sizeof(wp->entries[group].name));

    sprintf(str1, MAP_PATH_DAT, map);
    arcOpen(str1, &wp->entries[group].dat, &wp->entries[group].datSize);
    if (!wp->entries[group].dat) {
        sprintf(str2, "%s/%s", ".", str1);
        dvd = DVDMgrOpen(str2, 2, 0);
        wp->entries[group].datSize = DVDMgrGetLength(dvd);
        wp->entries[group].dat = _mapAllocTail(OSRoundUp32B(wp->entries[group].datSize));
        DVDMgrRead(dvd, wp->entries[group].dat, OSRoundUp32B(wp->entries[group].datSize), 0);
        DVDMgrClose(dvd);
    }
#ifdef TARGET_PORT
    portMapSwap(wp->entries[group].dat, wp->entries[group].datSize, map); // big-endian on the disc
#endif

    sprintf(str1, MAP_PATH_TPL, map);
    wp->entries[group].tpl = NULL;
    arcOpen(str1, &wp->entries[group].tpl, &wp->entries[group].tplSize);
    if (wp->entries[group].tpl) {
        UnpackTexPalette(wp->entries[group].tpl);
    } else {
        sprintf(str3, "%s/%s", ".", str1);
        dvd = DVDMgrOpen(str3, 2, 0);
        if (dvd) {
            wp->entries[group].tplSize = DVDMgrGetLength(dvd);
            wp->entries[group].tpl = _mapAllocTail(OSRoundUp32B(wp->entries[group].tplSize));
            DVDMgrRead(dvd, wp->entries[group].tpl, OSRoundUp32B(wp->entries[group].tplSize), 0);
            DVDMgrClose(dvd);
            UnpackTexPalette(wp->entries[group].tpl);
        }
    }

    GXInvalidateVtxCache();
    mapLoadHeader_(wp, group);
    header = &wp->entries[group].header;
    info = (MapFileInfo*)mapSearchChunk(header, "information");
    wp->entries[group].textureTable = mapSearchChunk(header, "texture_table");
    wp->entries[group].lightTable = mapSearchChunk(header, "light_table");
    wp->entries[group].fogTable = mapSearchChunk(header, "fog_table");
    wp->entries[group].materialNameTable = mapSearchChunk(header, "material_name_table");
    wp->entries[group].vcdTable = mapSearchChunk(header, "vcd_table");
    {
        MapFileJoint* mapJoint = mapSearchDmdJoint(info->joint, info->mapName);
        MapFileJoint* hitJoint = mapSearchDmdJoint(info->joint, info->hitName);
        Mtx scale;
        u32 n;
        u32* animTbl;
        MapEntry* e2;
        MapWork* w;
        if (strcmp(info->version, "ver1.02") == 0) {
            wp->entries[group].flags |= MAPENT_FLAG_VER_1_02;
        } else {
            wp->entries[group].flags &= 0x7FFF;
        }
        PSMTXScale(scale, 10.0f, 10.0f, 10.0f);
        wp->entries[group].rootMapObj = mapEntry(mapJoint, scale, group);
        wp->entries[group].rootHitObj = hitEntry(hitJoint, scale, group);
        {
            for (i = 0; i < wp->entries[group].lightTable->count; i++) {
                MapFileLight* light = wp->entries[group].lightTable->lights[i];
                Vec pos;
                s32 type = 1;
                s32 lflags = 0;
                PSVECScale(&light->position, &pos, 10.0f);
                if (!strcmp(light->type, "ambientLight")) {
                    type = 0;
                } else if (!strcmp(light->type, "pointLight")) {
                    type = 1;
                } else if (!strcmp(light->type, "directionalLight")) {
                    type = 2;
                } else if (!strcmp(light->type, "spotLight")) {
                    type = 3;
                }
                if (light->magic == 0x12D60D8) {
                    lflags = light->lflags;
                }
                lightEntry(light->name, type, &pos, &light->rotation, light->color, light->spotAngle, light->attenAngle, light->attenType, lflags);
            }
        }
        mapResetPaperAmbColor();
        mapResetPaperCraftAmbColor();
        if (wp->entries[group].fogTable != NULL) {
            wp->entries[group].fogEnable = wp->entries[group].fogTable->enable;
            wp->entries[group].fogType = wp->entries[group].fogTable->type;
            wp->entries[group].fogStart = wp->entries[group].fogTable->start;
            wp->entries[group].fogEnd = wp->entries[group].fogTable->end;
            wp->entries[group].fogColor = wp->entries[group].fogTable->color;
            if (wp->entries[group].fogEnable != 0) {
                wp->entries[group].flags |= MAPENT_FLAG_FOG;
            }
        } else {
            wp->entries[group].fogEnable = 0;
            wp->entries[group].fogType = 0;
            wp->entries[group].fogStart = 0.0f;
            wp->entries[group].fogEnd = 0.0f;
            wp->entries[group].fogColor = (GXColor){0, 0, 0, 0};
            wp->entries[group].flags &= ~MAPENT_FLAG_FOG;
        }
        if (activeGroup != 1) {
            sprintf(str1, MAP_PATH_CAMROAD, map);
            camLoadRoad(4, str1);
        }
        camSetTypePersp(4);
        mapBuildTexture(wp->entries[group].rootMapObj, wp->entries[group].tpl, wp->entries[group].textureTable);
        {
            Vec mn;
            Vec mx;
            mapGetBoundingBox(&mn, &mx);
#define BBOX(idx, X, Y, Z)                \
    {                                     \
        Vec v = {0.0f, 0.0f, 0.0f};       \
        v.x = X;                          \
        v.y = Y;                          \
        v.z = Z;                          \
        wp->entries[group].bbox[idx] = v; \
    }
            BBOX(0, mx.x, mx.y, mx.z)
            BBOX(1, mn.x, mx.y, mx.z)
            BBOX(2, mx.x, mn.y, mx.z)
            BBOX(3, mx.x, mx.y, mn.z)
            BBOX(4, mn.x, mn.y, mx.z)
            BBOX(5, mx.x, mn.y, mn.z)
            BBOX(6, mn.x, mx.y, mn.z)
            BBOX(7, mn.x, mn.y, mn.z)
#undef BBOX
        }
        mapLoadAnim_(group);
    }
    makeDisplayList(group);
    {
        MapWork* w3 = &mapWork[activeGroup];
        MapObject* o = w3->entries[group].objects;
        for (i = 0; i < w3->entries[group].numJoints; i++, o++) {
            MapJointDrawMode* dm;
            if (o->joints->partCount < 1 || o->joints->partCount > 8) {
                continue;
            }
            dm = o->joints->drawMode;
            if (dm->modeFlags & MAP_DRAWMODE_NEAR_LIGHTS) {
                continue;
            }
            if (dm->lightMask) {
                continue;
            }
            if (shadowGetCharShadowProjection() && (o->flags & MAPOBJ_FLAG_CHAR_SHADOW)) {
                continue;
            }
            if (!(w3->entries[group].flags & MAPENT_FLAG_VER_1_02)) {
                continue;
            }
            o->flags |= MAPOBJ_FLAG_DISPLAY_LIST;
        }
    }
#if VERSION >= VERSION_JP
    disableMapDraw = FALSE;
#endif
#ifdef TARGET_PORT
    portNameIdxChanged();
#endif
}

/**
 * Frees the field map and everything built from it:
 * map objects, animations, display lists, hit objects, lights, environment, the camera road and the map files.
 * Called by seq_mapchange when leaving a map.
 */
void mapUnLoad(void) {
    MapEntry* entry2;
    MapEntry* entry;
    int i;
    MapWork* wp;

#ifdef TARGET_PORT
    plat_job_pfor_quiesce(); // mapdispjob: no worker may still read the objects freed here
    portMapJobQuiesce();     // mapjob: nor the job
    nmapFreeAll(); // nmap: the retained parts of the objects freed here
#endif
#if VERSION >= VERSION_JP
    sysWaitDrawSync();
#endif
    entry = mapWork->entries;
    wp = mapWork;
    activeGroup = i = 0;
    for (; i < wp->entries[0].count; entry++, i++) {
        if (entry->objects) {
            _mapFree(entry->objects);
            entry->numJoints = 0;
            entry->objects = NULL;
        }
        if (entry->animData) {
            _mapFree(entry->animData);
            entry->numAnims = 0;
            entry->animData = NULL;
        }
        if (entry->dispListBuf) {
            _mapFree(entry->dispListBuf);
            entry->dispListBuf = NULL;
            entry->dispListSize = 0;
        }
    }
#if VERSION >= VERSION_JP
    disableMapDraw = FALSE;
#endif
    hitReInit();
    lightReInit();
    envReInit();
    camUnLoadRoad(4);
    camSetTypePersp(4);
    entry2 = wp->entries;
    for (i = 0; i < wp->entries[0].count; entry2++, i++) {
        if (entry2->dat) {
            if (!arcDataCheck(entry2->dat)) {
                _mapFree(entry2->dat);
            }
            entry2->dat = NULL;
        }
        if (entry2->tpl) {
            if (!arcDataCheck(entry2->tpl)) {
                _mapFree(entry2->tpl);
            }
            entry2->tpl = NULL;
        }
        if (entry2->arcData) {
            _mapFree(entry2->arcData);
            entry2->arcData = NULL;
        }
        strncpy(entry2->name, "", sizeof(entry2->name));
    }
    arcDelete(1);
    memset(wp, 0, sizeof(MapWork));
#ifdef TARGET_PORT
    portNameIdxChanged();
#endif
}

#if VERSION <= VERSION_DEMO_JP
/**
 * The demo reads each map's LZ77-compressed archive "<root>/b/<map>" itself:
 * mapPreLoad starts the read, mapLoad unpacks it into the arc slot before loading the map.
 */
BOOL mapPreLoad(const char* map) {
    FileEntry* file = fileAsyncf(0, NULL, "%s/b/%s", getMarioStDvdRoot(), map);

    if (file == NULL) {
        return FALSE;
    }
    if ((s32)file == -1) {
        return TRUE;
    }
    return TRUE;
}

/**
 * Loads the field map map into MapWork slot 0 as its only entry; called by seq_mapchange.
 * The demo first unpacks the map's compressed archive.
 */
void mapLoad(const char* map) {
    char path[256];
    MapWork* wp;
    FileEntry* file;
    u32 size;
    void* arc;
    u32 header;

    activeGroup = 0;
    memset(wp = mapWork, 0, sizeof(MapWork));
    sprintf(path, "%s/b/%s", getMarioStDvdRoot(), map);
    file = fileAlloc(path, 0);
    if (file != NULL) {
        header = MAP_LZ77_HEADER(*file->data);
        size = ((header & 0xFF) << 16) | (header & 0xFF00) | ((header >> 16) & 0xFF);
        arc = _mapAllocTail(size);
        LZ77Decode(*file->data, arc);
        arcEntry(1, arc, size);
        DCFlushRange(arc, size);
        GXInvalidateVtxCache();
        GXInvalidateTexAll();
        wp->entries[0].arcData = arc;
        wp->entries[0].arcSize = size;
        fileFree(file);
    }
    _mapLoad(wp, 0, map);
    wp->entries[0].count = 1;
}
#else
/** retail maps are loaded whole by mapLoad, so there is nothing to start early */
BOOL mapPreLoad(const char* map) {
    return TRUE;
}

/**
 * Loads the field map map into MapWork slot 0 as its only entry, after waiting for the GPU to finish drawing;
 * called by seq_mapchange.
 */
void mapLoad(const char* map) {
    MapWork* wp;

    MapWork* wp2;
    sysWaitDrawSync();
    wp2 = wp = mapWork;
    activeGroup = 0;

    memset(wp2, 0, sizeof(MapWork));
    _mapLoad(wp, 0, map);
    wp->entries[0].count = 1;
}
#endif

// Frees the battle map (group 1) and brings the field map (group 0) back from ARAM. The demo reloads the field map
// with its own locals and declaration order: either version's locals in the other version change the registers.
#if VERSION >= VERSION_JP
// FAKE: opt_common_subs off for this function only. With CSE on, `wp = mapWork` (last loop) becomes a CSE temp created
// before the lifetime-split temps, so wp's register lands above i's. With it off, the second web of the reused `wp` is a
// split temp; split temps are created in order of the variables' first reference (i before wp before entry), which gives
// the target's i r31 / wp r30 / entry r29. Code is otherwise identical (mwregdump, phase 5).
#pragma opt_common_subs off
#endif
/**
 * Frees the battle stage maps (MapWork slot 1) at the end of a battle,
 * then copies the field map's files back from ARAM and rebuilds its display lists so the field can resume.
 */
void bmapUnLoad(void) {
#if VERSION <= VERSION_DEMO_JP
    MapWork* wp2;
    MapEntry* entry3;
    int j;
    MapWork* wp;
    MapEntry* entry;
    MapEntry* entry2;
    int i;
#else
    MapEntry* entry2;
    MapEntry* entry;
    int i;
    MapWork* wp;
#endif

#ifdef TARGET_PORT
    plat_job_pfor_quiesce(); // mapdispjob: no worker may still read the objects freed here
    portMapJobQuiesce();     // mapjob: nor the job
    nmapFreeAll(); // nmap: the retained parts of the objects freed here
#endif
#if VERSION >= VERSION_JP
    sysWaitDrawSync();
#endif
    i = 0;
    wp = &mapWork[1];
    activeGroup = 1;
    for (entry = wp->entries; i < wp->entries[0].count; entry++, i++) {
        if (entry->objects) {
            _mapFree(entry->objects);
            entry->numJoints = 0;
            entry->objects = NULL;
        }
        if (entry->animData) {
            _mapFree(entry->animData);
            entry->numAnims = 0;
            entry->animData = NULL;
        }
        if (entry->dispListBuf) {
            _mapFree(entry->dispListBuf);
            entry->dispListBuf = NULL;
            entry->dispListSize = 0;
        }
    }
#if VERSION >= VERSION_JP
    disableMapDraw = FALSE;
#endif
    hitReInit();
    lightReInit();
    envReInit();
    entry2 = wp->entries;
    for (i = 0; i < wp->entries[0].count; entry2++, i++) {
        if (entry2->dat) {
            if (!arcDataCheck(entry2->dat)) {
                _mapFree(entry2->dat);
            }
            entry2->dat = NULL;
        }
        if (entry2->tpl) {
            if (!arcDataCheck(entry2->tpl)) {
                _mapFree(entry2->tpl);
            }
            entry2->tpl = NULL;
        }
        if (entry2->arcData) {
            _mapFree(entry2->arcData);
            entry2->arcData = NULL;
        }
        strncpy(entry2->name, "", sizeof(entry2->name));
    }
    arcDelete(1);
    arcDelete(2);
    memset(wp, 0, sizeof(MapWork));
#if VERSION <= VERSION_DEMO_JP
    j = 0;
    // FAKE: a dead guard between j = 0 and the mapWork load keeps the target's li-before-lwz order (docs/FAKES.md).
    {
        s32 gz = 0;
        if (gz != 0) {
            j = 0;
        }
    }
    wp2 = mapWork;
    activeGroup = j;
    for (entry3 = wp2->entries; j < wp2->entries[0].count; entry3++, j++) {

        // the tpl ARAM copy sits in the word after the entry (MAPENT_TPLARAM; a MapWork { count; entries@4 } layout was tried and changes codegen: the original addresses entries from wp itself)
        if (entry3->datAram) {
            entry3->dat = _mapAllocTail(entry3->datSize);
            entry3->tpl = _mapAllocTail(entry3->tplSize);
            aramMgrToMram(entry3->datAram, entry3->dat);
            aramMgrToMram(MAPENT_TPLARAM(entry3), entry3->tpl);
            entry3->datAram = NULL;
            MAPENT_TPLARAM(entry3) = NULL;
        } else {
            entry3->arcData = _mapAllocTail(entry3->arcSize);
            aramMgrToMram(entry3->arcAram, entry3->arcData);
            entry3->arcAram = NULL;
        }
        makeDisplayList(j);
    }
    if (wp2->entries->arcData) {
        arcEntry(1, wp2->entries->arcData, wp2->entries->arcSize);
    }
#else
    wp = mapWork;
    activeGroup = 0;
    for (i = 0, entry = wp->entries; i < wp->entries[0].count; entry++, i++) {

        // the tpl ARAM copy sits in the word after the entry (MAPENT_TPLARAM; a MapWork { count; entries@4 } layout was tried and changes codegen: the original addresses entries from wp itself)
        if (entry->datAram) {
            entry->dat = _mapAllocTail(entry->datSize);
            entry->tpl = _mapAllocTail(entry->tplSize);
            aramMgrToMram(entry->datAram, entry->dat);
            aramMgrToMram(MAPENT_TPLARAM(entry), entry->tpl);
            entry->datAram = NULL;
            MAPENT_TPLARAM(entry) = NULL;
        } else {
            entry->arcData = _mapAllocTail(entry->arcSize);
            aramMgrToMram(entry->arcAram, entry->arcData);
            entry->arcAram = NULL;
        }
        makeDisplayList(i);
    }
    if (wp->entries->arcData) {
        arcEntry(1, wp->entries->arcData, wp->entries->arcSize);
    }
#endif
#ifdef TARGET_PORT
    portNameIdxChanged();
#endif
}
#if VERSION >= VERSION_JP
#pragma opt_common_subs reset
#endif

#if VERSION <= VERSION_DEMO_JP
/**
 * Demo only: starts the async read of the battle map archives arc_d/<map>.arc;
 * TRUE once both requested files are available.
 */
BOOL bmapPreLoad(const char* map, const char* map2) {
    FileEntry* file = NULL;
    FileEntry* file2 = NULL;

    if (map != NULL) {
        file = fileAsyncf(0, NULL, "%s/arc_d/%s.arc", getMarioStDvdRoot(), map);
    }
    if (map2 != NULL) {
        file2 = fileAsyncf(0, NULL, "%s/arc_d/%s.arc", getMarioStDvdRoot(), map2);
    }
    if (file == NULL) {
        return FALSE;
    }
    return file2 != NULL;
}
#endif

/**
 * Called by seq_battle at battle start: parks the field map's files in ARAM,
 * then loads the battle stage map into MapWork slot 1 as entry 0 and, if given,
 * the stage-specific map map2 as entry 1. The demo reads and unpacks both archives itself.
 */
void bmapLoad(const char* map, const char* map2) {
#if VERSION <= VERSION_DEMO_JP
    char path[256];
#endif
    MapWork* wp;
    MapEntry* entry;
    MapEntry* e;
    int i;
#if VERSION <= VERSION_DEMO_JP
    FileEntry* file;
    u32 size;
    void* arc;
    u32 header;
    u32 size2;
    FileEntry* file2;
    void* arc2;
    u32 header2;
#else
    sysWaitDrawSync();
#endif
#ifdef TARGET_PORT
    plat_job_pfor_quiesce(); // mapdispjob: no worker may still read the field map moved to ARAM here
    portMapJobQuiesce();     // mapjob: nor the job
#endif
    activeGroup = 0;
    wp = mapGetWork();
    for (i = 0; i < wp->entries[0].count; i++) {
        e = &mapWork[activeGroup].entries[i];
        entry = &wp->entries[i];
        if (e->dispListBuf) {
            _mapFree(e->dispListBuf);
        }
        e->dispListSize = 0;
        e->dispListBuf = NULL;
        // the tpl ARAM copy sits in the word after the entry (MAPENT_TPLARAM; a MapWork { count; entries@4 } layout was tried and changes codegen: the original addresses entries from wp itself)
        entry->datAram = NULL;
        MAPENT_TPLARAM(entry) = NULL;
        entry->arcAram = NULL;
        if (entry->dat) {
            if (!arcDataCheck(entry->dat)) {
                entry->datAram = aramMgrToAram(entry->dat, entry->datSize);
                MAPENT_TPLARAM(entry) = aramMgrToAram(entry->tpl, entry->tplSize);
                _mapFree(entry->tpl);
                _mapFree(entry->dat);
                entry->tpl = NULL;
                entry->dat = NULL;
            } else {
                entry->arcAram = aramMgrToAram(entry->arcData, entry->arcSize);
                _mapFree(entry->arcData);
                entry->arcData = NULL;
            }
        }
    }

    activeGroup = 1;
    wp = mapGetWork();
    memset(wp, 0, sizeof(MapWork));
#if VERSION <= VERSION_DEMO_JP
    // the demo reads the battle map archives itself
    if (map != NULL) {
        sprintf(path, "%s/b/%s", getMarioStDvdRoot(), map);
        file = fileAlloc(path, 0);
        if (file != NULL) {
            header = MAP_LZ77_HEADER(*file->data);
            size = ((header & 0xFF) << 16) | (header & 0xFF00) | ((header >> 16) & 0xFF);
            arc = _mapAllocTail(size);
            LZ77Decode(*file->data, arc);
            arcEntry(1, arc, size);
            DCFlushRange(arc, size);
            GXInvalidateVtxCache();
            GXInvalidateTexAll();
            wp->entries[0].arcData = arc;
            wp->entries[0].arcSize = size;
            fileFree(file);
        }
    }
    if (map2 != NULL) {
        sprintf(path, "%s/b/%s", getMarioStDvdRoot(), map2);
        file2 = fileAlloc(path, 0);
        if (file2 != NULL) {
            header2 = *(u32*)*file2->data;
            size2 = ((header2 & 0xFF) << 16) | (header2 & 0xFF00) | ((header2 >> 16) & 0xFF);
            arc2 = _mapAllocTail(size2);
            LZ77Decode(*file2->data, arc2);
            arcEntry(2, arc2, size2);
            DCFlushRange(arc2, size2);
            GXInvalidateVtxCache();
            GXInvalidateTexAll();
            wp->entries[1].arcData = arc2;
            wp->entries[1].arcSize = size2;
            fileFree(file2);
        }
    }
#endif
    _mapLoad(wp, 0, map);
    wp->entries[0].count = 1;
    if (map2 != NULL) {
        _mapLoad(wp, 1, map2);
        wp->entries[0].count = 2;
    }
#ifdef TARGET_PORT
    portNameIdxChanged();
#endif
}

/**
 * Cubic Hermite interpolation at time cur between key (t0, p0, tangent m0) and key (t1, p1, tangent m1),
 * as used by the map animation keys.
 */
static inline f32 mapHermite(f32 cur, f32 t0, f32 t1, f32 p0, f32 m0, f32 p1, f32 m1) {
    f32 s = cur - t0;
    f32 dt = t1 - t0;
    f32 t = s / (!dt ? 1e-8f : dt);
    f32 t2 = t * t;
    f32 t3 = t2 * t;

    return p0 * (2.0f * t3 - 3.0f * t2 + 1.0f) + m0 * (dt * (t3 - 2.0f * t2 + t)) + p1 * (-2.0f * t3 + 3.0f * t2) + m1 * (dt * (t3 - t2));
}

/** mapHermite between two animation key channels: a's value and out tangent to b's value and in tangent. */
static inline f32 mapHermiteCh(f32 cur, f32 t0, f32 t1, MapAnimKeyCh* a, MapAnimKeyCh* b) {
    f32 s = cur - t0;
    f32 dt = t1 - t0;
    f32 m1 = b->tanIn;
    f32 p1 = b->value;
    f32 m0 = a->tanOut;
    f32 p0 = a->value;
    f32 t = s / (!dt ? 1e-8f : dt);
    f32 t2 = t * t;
    f32 t3 = t2 * t;

    return p0 * (2.0f * t3 - 3.0f * t2 + 1.0f) + m0 * (dt * (t3 - 2.0f * t2 + t)) + p1 * (-2.0f * t3 + 3.0f * t2) + m1 * (dt * (t3 - t2));
}

/**
 * Builds out = in times the animated offset of a joint at anim's current time:
 * translation, rotation (degrees) and scale channels are interpolated between keys
 * and taken relative to the joint's base pose. Also used by hitdrv for animated collision.
 */
void mapCalcAnimMatrix(Mtx out, Mtx in, MapEntryAnimData* anim, MapAnimJoint* joint) {
    f32 v[21];
    Mtx mT;
    Mtx mS;
    Mtx mX;
    Mtx mY;
    Mtx mZ;
    Mtx m;
    f32 dx, dy, dz, rx, ry, sx, sy, sz, rz;
    f32 cur, t, t2, t3, dt;
    int c;
    int i;
    MapAnimKey* k0;
    MapAnimKey* k1;

    for (i = 1; i < joint->keyCount; i++) {
        k1 = &joint->keys[i];
        k0 = &joint->keys[i - 1];
        if (anim->time <= k1->time) {
            cur = anim->time;
        } else if (i == joint->keyCount - 1) {
            cur = k1->time;
        } else {
            continue;
        }
        for (c = 0; c < 9; c++) {
            if (k0->ch[c].step) {
                v[c] = k0->ch[c].value;
            } else {
                v[c] = mapHermiteCh(cur, k0->time, k1->time, &k0->ch[c], &k1->ch[c]);
            }
        }
        dx = v[0] - joint->base[0];
        dy = v[1] - joint->base[1];
        dz = v[2] - joint->base[2];
        rx = v[3] - joint->base[3];
        ry = v[4] - joint->base[4];
        rz = v[5] - joint->base[5];
        sx = v[6] / joint->base[6];
        sy = v[7] / joint->base[7];
        sz = v[8] / joint->base[8];
        if (dx || dy || dz) {
            PSMTXTrans(mT, dx, dy, dz);
        }
        if (rx) {
            PSMTXRotRad(mX, 'x', 0.017453292f * rx);
        }
        if (ry) {
            PSMTXRotRad(mY, 'y', 0.017453292f * ry);
        }
        if (rz) {
            PSMTXRotRad(mZ, 'z', 0.017453292f * rz);
        }
        PSMTXScale(mS, sx, sy, sz);
        PSMTXIdentity(m);
        if (dx || dy || dz) {
            PSMTXConcat(m, mT, m);
        }
        if (rz) {
            PSMTXConcat(m, mZ, m);
        }
        if (ry) {
            PSMTXConcat(m, mY, m);
        }
        if (rx) {
            PSMTXConcat(m, mX, m);
        }
        if (sx || sy || sz) {
            PSMTXConcat(m, mS, m);
        }
        PSMTXConcat(in, m, out);
        return;
    }
}

/**
 * Recomputes the world matrix of obj (dirty flag 0x200 or force) from the parent matrix mtx and its local
 * or animated matrix plus the script transform,
 * and walks the children (forced when the parent changed) and siblings.
 */
static void mapReCalcMatrix(MapObject* obj, Mtx mtx, BOOL force) {
    BOOL dirty = FALSE;

    if (obj->flags & MAPOBJ_FLAG_MTX_DIRTY) {
        dirty = TRUE;
    }
    if (force) {
        dirty = TRUE;
    }
    if (dirty) {
        if (obj->flags & MAPOBJ_FLAG_ANIM_MTX) {
            PSMTXConcat(mtx, obj->animMtx, obj->modelWorldMtx);
        } else {
            PSMTXConcat(mtx, obj->localMtx, obj->modelWorldMtx);
        }
        if (obj->flags & MAPOBJ_FLAG_TRANSFORM_MTX) {
            PSMTXConcat(obj->modelWorldMtx, obj->transformMtx, obj->modelWorldMtx);
        }
        obj->flags &= ~MAPOBJ_FLAG_MTX_DIRTY;
        if (obj->child) {
            mapReCalcMatrix(obj->child, obj->modelWorldMtx, TRUE);
        }
        if (obj->next) {
            mapReCalcMatrix(obj->next, mtx, force);
        }
    } else {
        if (obj->child) {
            mapReCalcMatrix(obj->child, obj->modelWorldMtx, force);
        }
        if (obj->next) {
            mapReCalcMatrix(obj->next, mtx, force);
        }
    }
}

#ifdef TARGET_PORT
// mapmtxjob (port3ds/include/port3ds/gamepar.h): mapReCalcMatrix(root, mtx, 0) with the subtrees below the
// roots in parallel. Serial pre-pass: each root's own matrix (and its next siblings'), then its child chain is cut
// into segments of mapmtxseg siblings; a job computes a segment's nodes and everything below them. Operations on a
// node are the original's, in the original's order. A job clears a node's dirty flag after its whole subtree is
// done (not before, as the original does) so that a chunk the caller takes over from a worker is computed again
// correctly: every node already finished has its flag clear and its matrices final, every other node is computed
// again with the same inputs and writes the same values (same code, same FPSCR). A takeover is followed by a
// quiesce so no worker can clear a flag the game sets later.
typedef struct {
    MapObject* first;     // first sibling of the segment
    MapObject* mtxParent; // their parent
    u32 count;            // siblings in the segment
    BOOL force;
} PortMtxTask;

static int s_mmj = -1; // mapmtxjob: 0 off, 1 on, 2 on + compare with the serial result
static int s_mmj_seg;
static PortMtxTask* s_mmj_tasks;
static u32 s_mmj_cap, s_mmj_n;
static struct {
    u32 calls, pre, tasks, inl, takeovers, compared, mismatches;
} s_mmj_stats;

static void portMtxNode(MapObject* obj, Mtx mtx, BOOL force) {
    BOOL dirty = (obj->flags & MAPOBJ_FLAG_MTX_DIRTY) != 0 || force;
    MapObject* c;

    if (dirty) {
        if (obj->flags & MAPOBJ_FLAG_ANIM_MTX) {
            PSMTXConcat(mtx, obj->animMtx, obj->modelWorldMtx);
        } else {
            PSMTXConcat(mtx, obj->localMtx, obj->modelWorldMtx);
        }
        if (obj->flags & MAPOBJ_FLAG_TRANSFORM_MTX) {
            PSMTXConcat(obj->modelWorldMtx, obj->transformMtx, obj->modelWorldMtx);
        }
    }
    for (c = obj->child; c != NULL; c = c->next) {
        portMtxNode(c, obj->modelWorldMtx, dirty);
    }
    if (dirty) {
        obj->flags &= ~MAPOBJ_FLAG_MTX_DIRTY;
    }
}

static void portMtxTaskRun(const PortMtxTask* t) {
    MapObject* o = t->first;
    for (u32 k = 0; k < t->count && o != NULL; k++, o = o->next) {
        portMtxNode(o, t->mtxParent->modelWorldMtx, t->force);
    }
}

typedef struct {
    PortMtxTask* tasks;
} PortMtxArg;

static void portMtxRange(void* arg, u32 begin, u32 end, int alt) {
    const PortMtxArg* a = arg;
    (void)alt; // in place: a repeated task writes the same values
    for (u32 i = begin; i < end; i++) {
        portMtxTaskRun(&a->tasks[i]);
    }
}

// the child chain of parent in segments
static void portMtxCut(MapObject* parent, BOOL force) {
    MapObject* c = parent->child;
    while (c != NULL) {
        PortMtxTask t;
        MapObject* o = c;
        u32 n = 0;
        while (o != NULL && n < (u32)s_mmj_seg) {
            o = o->next;
            n++;
        }
        t.first = c;
        t.mtxParent = parent;
        t.count = n;
        t.force = force;
        c = o;
        if (s_mmj_n < s_mmj_cap) {
            s_mmj_tasks[s_mmj_n++] = t;
        } else {
            portMtxTaskRun(&t);
            s_mmj_stats.inl++;
        }
    }
}

static void portMapReCalcJob(MapObject* root, Mtx mtx) {
    static PortMtxArg arg;
    MapObject* s;

    if (s_mmj_cap == 0) {
        s_mmj_tasks = malloc(512 * sizeof(PortMtxTask));
        if (s_mmj_tasks == NULL) {
            mapReCalcMatrix(root, mtx, 0);
            return;
        }
        s_mmj_cap = 512;
    }
    plat_job_pfor_quiesce(); // no worker may still read the task table
    s_mmj_n = 0;
    s_mmj_stats.calls++;
    for (s = root; s != NULL; s = s->next) {
        BOOL dirty = (s->flags & MAPOBJ_FLAG_MTX_DIRTY) != 0;
        if (dirty) {
            if (s->flags & MAPOBJ_FLAG_ANIM_MTX) {
                PSMTXConcat(mtx, s->animMtx, s->modelWorldMtx);
            } else {
                PSMTXConcat(mtx, s->localMtx, s->modelWorldMtx);
            }
            if (s->flags & MAPOBJ_FLAG_TRANSFORM_MTX) {
                PSMTXConcat(s->modelWorldMtx, s->transformMtx, s->modelWorldMtx);
            }
            s->flags &= ~MAPOBJ_FLAG_MTX_DIRTY;
        }
        s_mmj_stats.pre++;
        portMtxCut(s, dirty);
    }
    s_mmj_stats.tasks += s_mmj_n;
    if (s_mmj_n == 1) {
        portMtxTaskRun(&s_mmj_tasks[0]);
    } else if (s_mmj_n > 1) {
        u32 shift = 0;
        arg.tasks = s_mmj_tasks;
        u64 alt = plat_job_pfor_dyn(portMtxRange, &arg, s_mmj_n, 1, &shift);
        if (alt != 0) {
            s_mmj_stats.takeovers++;
            plat_job_pfor_quiesce();
        }
    }
}

typedef struct {
    MapObject* o;
    u32 flags;
    u32 flags1;
    Mtx m0;
    Mtx m1;
} PortMtxSave;
static PortMtxSave* s_mmj_save;
static u32 s_mmj_save_n, s_mmj_save_cap;

static void portMtxCollect(MapObject* o) {
    for (; o != NULL; o = o->next) {
        if (s_mmj_save_n == s_mmj_save_cap) {
            u32 cap = s_mmj_save_cap ? s_mmj_save_cap * 2 : 1024;
            PortMtxSave* p = realloc(s_mmj_save, cap * sizeof(PortMtxSave));
            if (p == NULL) {
                return;
            }
            s_mmj_save = p;
            s_mmj_save_cap = cap;
        }
        PortMtxSave* e = &s_mmj_save[s_mmj_save_n++];
        e->o = o;
        e->flags = o->flags;
        memcpy(e->m0, o->modelWorldMtx, sizeof(Mtx));
        portMtxCollect(o->child);
    }
}


// The map matrix pass and the mapMain name lookups restructured for the New 3DS caches (flat preorder matrix pass, cached
// mapMain lookups; same results as the original walks).
// One root chain as an array in preorder (the order mapReCalcMatrix visits): node, parent index (-1: the caller's matrix).
// The nodes' addresses are known up front, so the flag lines are prefetched ahead instead of read through child and next
// pointers one after the other. A node is dirty when its flag is set or its parent was (the original's force).
typedef struct {
    MapObject* root;
    u32 epoch;
    u32 n, cap;
    BOOL bad;
    MapObject** o;
    s32* par;
    u8* dirty;
} DcFlat;
static DcFlat s_dcf[8];
static u32 s_dcf_next;

static void dcCollect(DcFlat* f, MapObject* o, s32 p) {
    for (; o != NULL; o = o->next) {
        if (f->n == f->cap) {
            u32 cap = f->cap ? f->cap * 2 : 256;
            MapObject** no = realloc(f->o, cap * sizeof(*no));
            if (no == NULL) { f->bad = TRUE; return; }
            f->o = no;
            s32* np = realloc(f->par, cap * sizeof(*np));
            if (np == NULL) { f->bad = TRUE; return; }
            f->par = np;
            u8* nd = realloc(f->dirty, cap);
            if (nd == NULL) { f->bad = TRUE; return; }
            f->dirty = nd;
            f->cap = cap;
        }
        s32 idx = (s32)f->n++;
        f->o[idx] = o;
        f->par[idx] = p;
        if (o->child != NULL) {
            dcCollect(f, o->child, idx);
            if (f->bad) { return; }
        }
    }
}

static DcFlat* dcFlatFor(MapObject* root) {
    DcFlat* f = NULL;
    for (u32 i = 0; i < 8; i++) {
        if (s_dcf[i].root == root) { f = &s_dcf[i]; break; }
    }
    if (f == NULL) {
        f = &s_dcf[s_dcf_next++ & 7];
        f->root = root;
        f->epoch = 0;
    }
    if (f->epoch != port_name_epoch) {
        f->n = 0;
        f->bad = FALSE;
        dcCollect(f, root, -1);
        f->epoch = port_name_epoch;
    }
    return f->bad ? NULL : f;
}

/** mapReCalcMatrix(root, mtx, 0) over the preorder array. FALSE: no array (out of memory), the caller walks the tree. */
static BOOL dcRecalc(MapObject* root, Mtx mtx) {
    DcFlat* f = dcFlatFor(root);
    if (f == NULL) {
        return FALSE;
    }
    u32 n = f->n;
    MapObject** o = f->o;
    s32* par = f->par;
    u8* dirty = f->dirty;
    for (u32 k = 0; k < 8 && k < n; k++) {
        __builtin_prefetch(o[k]);
    }
    for (u32 i = 0; i < n; i++) {
        MapObject* obj = o[i];
        s32 p = par[i];
        if (i + 8 < n) {
            __builtin_prefetch(o[i + 8]);
        }
        u32 d = (obj->flags & MAPOBJ_FLAG_MTX_DIRTY) != 0;
        if (p >= 0) {
            d |= dirty[p];
        }
        dirty[i] = (u8)d;
        if (d) {
            f32 (*pm)[4] = p >= 0 ? o[p]->modelWorldMtx : mtx;
            if (obj->flags & MAPOBJ_FLAG_ANIM_MTX) {
                PSMTXConcat(pm, obj->animMtx, obj->modelWorldMtx);
            } else {
                PSMTXConcat(pm, obj->localMtx, obj->modelWorldMtx);
            }
            if (obj->flags & MAPOBJ_FLAG_TRANSFORM_MTX) {
                PSMTXConcat(obj->modelWorldMtx, obj->transformMtx, obj->modelWorldMtx);
            }
            obj->flags &= ~MAPOBJ_FLAG_MTX_DIRTY;
        }
    }
    return TRUE;
}

static void portMapReCalc(MapObject* root, Mtx mtx) {
    if (s_mmj < 0) {
        s_mmj = plat_switch_int("mapmtxjob", 0);
        s_mmj_seg = plat_switch_int("mapmtxseg", 8);
        if (s_mmj_seg < 1) {
            s_mmj_seg = 1;
        }
        if (s_mmj != 0) {
            PLOG_I("mapmtxjob=%d: mapReCalcMatrix subtrees in parallel, segments of %d siblings%s", s_mmj, s_mmj_seg,
                   s_mmj == 2 ? ", compared with the serial result" : "");
        }
    }
    if (s_mmj <= 0) {
        if (dcRecalc(root, mtx)) {
            return;
        }
        mapReCalcMatrix(root, mtx, 0);
        return;
    }
    if (s_mmj == 2) {
        s_mmj_save_n = 0;
        portMtxCollect(root);
        portMapReCalcJob(root, mtx);
        for (u32 i = 0; i < s_mmj_save_n; i++) { // the job's result, then the original state back
            PortMtxSave* e = &s_mmj_save[i];
            e->flags1 = e->o->flags;
            memcpy(e->m1, e->o->modelWorldMtx, sizeof(Mtx));
            e->o->flags = e->flags;
            memcpy(e->o->modelWorldMtx, e->m0, sizeof(Mtx));
        }
        mapReCalcMatrix(root, mtx, 0);
        for (u32 i = 0; i < s_mmj_save_n; i++) {
            PortMtxSave* e = &s_mmj_save[i];
            s_mmj_stats.compared++;
            if (e->flags1 != e->o->flags || memcmp(e->m1, e->o->modelWorldMtx, sizeof(Mtx)) != 0) {
                if (s_mmj_stats.mismatches++ < 8) {
                    PLOG_W("mapmtxjob: object %p differs from the serial result (flags %08lx / %08lx)", (void*)e->o,
                           (unsigned long)e->flags1, (unsigned long)e->o->flags);
                }
            }
        }
        return;
    }
    portMapReCalcJob(root, mtx);
}

void portMapMtxJobFrame(u32 frame) {
    static u32 s_last;
    if (s_mmj <= 0 || frame % 120 != 0 || s_mmj_stats.calls == s_last) {
        return;
    }
    s_last = s_mmj_stats.calls;
    PLOG_I("[MAPMTXJOB] frame %lu: %lu calls, %lu roots serial, %lu tasks, %lu run inline (table full), %lu takeovers; "
           "compared %lu, mismatches %lu",
           (unsigned long)frame, (unsigned long)s_mmj_stats.calls, (unsigned long)s_mmj_stats.pre,
           (unsigned long)s_mmj_stats.tasks, (unsigned long)s_mmj_stats.inl, (unsigned long)s_mmj_stats.takeovers,
           (unsigned long)s_mmj_stats.compared, (unsigned long)s_mmj_stats.mismatches);
}
#endif

typedef struct MapAnimNm {
    const char** name; // 0x0
    u8* data;          // 0x4
} MapAnimNm;

typedef struct MapAnimList {
    s32 count;
    MapAnimNm* items[1];
} MapAnimList;

typedef struct MapAnimKey4 {
    f32 time;
    MapAnimKeyCh ch[4];
} MapAnimKey4;

typedef struct MapAnimKey5 {
    f32 time;
    MapAnimKeyCh ch[5];
} MapAnimKey5;

typedef struct MapAnimKey9 {
    f32 time;
    MapAnimKeyCh ch[9];
} MapAnimKey9;

typedef struct MapAnimMatData {
    const char* name;
    s32 idx;
    f32 u;
    f32 v;
    s32 keyCount;
    MapAnimKey5 keys[1];
} MapAnimMatData;

typedef struct MapAnimAlphaData {
    const char* name;
    s32 keyCount;
    MapAnimKey4 keys[1];
} MapAnimAlphaData;

typedef struct MapAnimLightData {
    const char* name;
    s32 keyCount;
    MapAnimKey9 keys[1];
} MapAnimLightData;

typedef struct MapAnimLightData2 {
    const char* name;
    s32 keyCount;
    MapAnimKey5 keys[1];
} MapAnimLightData2;

/**
 * Applies a material animation (texture scroll, scale, rotation) at the animation's current time to texture
 * transform d->idx of the material, with the transform centre from the data.
 */
static inline void mapMainMatKeys_(MapEntryAnimData* a_, MapAnimMatData* d, u8* obj) {
    int n, c;
    f32 cur;
    for (n = 1; n < d->keyCount; n++) {
        MapAnimKey5* k0 = &d->keys[n - 1];
        MapAnimKey5* k1 = &d->keys[n];
        if (a_->time <= k1->time) {
            cur = a_->time;
        } else if (n == d->keyCount - 1) {
            cur = k1->time;
        } else {
            continue;
        }

        for (c = 0; c < 5; c++) {
            if (k0->ch[c].step) {
                ((MapMaterial*)obj)->xforms[d->idx].ch[c] = k0->ch[c].value;
            } else {
                ((MapMaterial*)obj)->xforms[d->idx].ch[c] = mapHermiteCh(cur, k0->time, k1->time, &k0->ch[c], &k1->ch[c]);
            }
        }
        ((MapMaterial*)obj)->xforms[d->idx].cx = d->u;
        ((MapMaterial*)obj)->xforms[d->idx].cy = d->v;
        break;
    }
}
/**
 * Applies an alpha animation at the animation's current time to the material,
 * stored as 255 minus the animated value in blendColor.r.
 */
static inline void mapMainAlphaKeys_(MapEntryAnimData* a_, MapAnimAlphaData* d, u8* obj) {
    int n;
    f32 cur;
    for (n = 1; n < d->keyCount; n++) {
        MapAnimKey4* k0 = &d->keys[n - 1];
        MapAnimKey4* k1 = &d->keys[n];

        cur = a_->time;
        if (cur <= d->keys[n].time) {
            cur = a_->time;
        } else if (n == d->keyCount - 1) {
            cur = k1->time;
        } else {
            continue;
        }

        if (k0->ch[0].step) {
            ((MapMaterial*)obj)->blendColor.r = (u8)(255.0f - 255.0f * k0->ch[0].value);
        } else {
            ((MapMaterial*)obj)->blendColor.r = (u8)(255.0f - 255.0f * mapHermiteCh(cur, k0->time, k1->time, (MapAnimKeyCh*)&k0->ch[0], (MapAnimKeyCh*)&k1->ch[0]));
        }

        break;
    }
}
/**
 * Applies a light animation at the animation's current time to the light's position (x10 to world scale)
 * and rotation.
 */
static inline void mapMainLight_ll(MapEntryAnimData* anim, LightEntry* lp, MapAnimLightData* d, f32* v) {
    int n, c;
    f32 cur;

    for (n = 1; n < d->keyCount; n++) {
        MapAnimKey9* k0 = &d->keys[n - 1];
        MapAnimKey9* k1 = &d->keys[n];
        if (anim->time <= k1->time) {
            cur = anim->time;
        } else if (n == d->keyCount - 1) {
            cur = k1->time;
        } else {
            continue;
        }
        for (c = 0; c < 9; c++) {
            if (k0->ch[c].step) {
                v[c] = k0->ch[c].value;
            } else {
                v[c] = mapHermiteCh(cur, k0->time, k1->time, &k0->ch[c], &k1->ch[c]);
            }
        }
        lp->position.x = 10.0f * v[0];
        lp->position.y = 10.0f * v[1];
        lp->position.z = 10.0f * v[2];
        lp->rotation.x = v[3];
        lp->rotation.y = v[4];
        lp->rotation.z = v[5];
        break;
    }
}
/**
 * Applies a light colour animation at the animation's current time to the light's colour,
 * spot angle and attenuation angle.
 */
static inline void mapMainLight_lc(MapEntryAnimData* anim, LightEntry* lp, MapAnimLightData2* d, f32* cv) {
    int n, c;
    f32 cur;

    for (n = 1; n < d->keyCount; n++) {
        MapAnimKey5* k0 = &d->keys[n - 1];
        MapAnimKey5* k1 = &d->keys[n];
        if (anim->time <= k1->time) {
            cur = anim->time;
        } else if (n == d->keyCount - 1) {
            cur = k1->time;
        } else {
            continue;
        }
        for (c = 0; c < 5; c++) {
            if (k0->ch[c].step) {
                cv[c] = k0->ch[c].value;
            } else {
                cv[c] = mapHermiteCh(cur, k0->time, k1->time, &k0->ch[c], &k1->ch[c]);
            }
        }
        lp->color.r = (u8)(255.0f * cv[0]);
        lp->color.g = (u8)(255.0f * cv[1]);
        lp->color.b = (u8)(255.0f * cv[2]);
        lp->color.a = 0xff;
        lp->spotAngle = cv[4];
        lp->attenAngle = cv[3];
        break;
    }
}

/** The data of the material named nm_ in the loaded map entries' material tables, or NULL. */
static inline u8* mapMainFindTbl_(const char* nm_) {
    int j_;
    int i_;
    MapEntry* e_;
    MapWork* w_;
    MapMaterialName* pr_;
    w_ = mapGetWork();

    for (i_ = 0; i_ < w_->entries[0].count; i_++) {
        e_ = &w_->entries[i_];
        if (!e_->materialNameTable) {
            return NULL;
        }
        for (j_ = 0; j_ < e_->materialNameTable->count; j_++) {
            pr_ = &e_->materialNameTable->entries[j_];
            if (!strcmp(pr_->name, nm_)) {
                return (u8*)pr_->data;
            }
        }
    }
    return NULL;
}

#define mapMainMat(a_, i_, b_, x_)               \
    {                                            \
        u8* obj;                                 \
        strcpy(b_, (const char*)i_->name);       \
        if (x_) {                                \
            strcat(b_, x_);                      \
        }                                        \
        obj = mapMainFindTbl_(b_);               \
        if (obj) {                               \
            mapMainMatKeys_(a_, (void*)i_, obj); \
        }                                        \
    }

#define mapMainAlpha(a_, i_, b_, x_)               \
    {                                              \
        u8* obj;                                   \
        strcpy(b_, (const char*)i_->name);         \
        if (x_) {                                  \
            strcat(b_, x_);                        \
        }                                          \
        obj = mapMainFindTbl_(b_);                 \
        if (obj) {                                 \
            mapMainAlphaKeys_(a_, (void*)i_, obj); \
        }                                          \
    }


#ifdef TARGET_PORT
// What mapMain looks up by name each frame, resolved once per map load (port_name_epoch): the map object of every
// joint animation item, the material (blend colour / texture transform) data of every material and alpha animation item
// under the three suffixes. The lookups are pure (names against the loaded tables), so a result stays right until the
// epoch moves (loads, unloads, light and hit changes also bump it). Lights are looked up as before: their flags change
// without a rebuild.
typedef struct {
    MapAnimHeader* hdr;
    MapObject** jo;
    u8** mat;
    u8** alp;
} DcAnim;
typedef struct {
    u32 epoch;
    u32 key;
    u32 cap;
    DcAnim* an;
} DcPlan;
static DcPlan s_dcp[2][4];

static u8* dcFindMat(const char* base, const char* suffix) {
    char b[0x100];
    strcpy(b, base);
    if (suffix) {
        strcat(b, suffix);
    }
    return mapMainFindTbl_(b);
}

static void dcPlanFree(DcAnim* a) {
    free(a->jo);
    free(a->mat);
    free(a->alp);
    memset(a, 0, sizeof(*a));
}

static void dcBuildAnim(DcAnim* a, MapAnimHeader* h) {
    static const char* const sfx[3] = {NULL, "_v", "_v_x"};
    MapAnimList* jl = h->jointAnims;
    MapAnimList* ml = h->materialAnims;
    MapAnimList* al = h->alphaAnims;
    dcPlanFree(a);
    a->hdr = h;
    if (jl && jl->count > 0) {
        a->jo = calloc((u32)jl->count, sizeof(MapObject*));
        for (s32 k = 0; a->jo && k < jl->count; k++) {
            a->jo[k] = mapGetMapObj((const char*)jl->items[k]->name);
        }
    }
    if (ml && ml->count > 0) {
        a->mat = calloc((u32)ml->count * 3, sizeof(u8*));
        for (s32 k = 0; a->mat && k < ml->count; k++) {
            for (int x = 0; x < 3; x++) {
                a->mat[k * 3 + x] = dcFindMat((const char*)ml->items[k]->name, sfx[x]);
            }
        }
    }
    if (al && al->count > 0) {
        a->alp = calloc((u32)al->count * 3, sizeof(u8*));
        for (s32 k = 0; a->alp && k < al->count; k++) {
            for (int x = 0; x < 3; x++) {
                a->alp[k * 3 + x] = dcFindMat((const char*)al->items[k]->name, sfx[x]);
            }
        }
    }
}

/** The plan of animation j of entry i of the active group, built or rebuilt when stale; NULL when memory ran out. */
static DcAnim* dcPlanFor(MapEntry* entry, int group, int i, int j) {
    DcPlan* p;
    DcAnim* a;
    u32 key = (u32)(uintptr_t)entry->animData ^ ((u32)entry->numAnims << 24);
    if (i >= 4 || group >= 2 || j >= entry->numAnims) {
        return NULL;
    }
    p = &s_dcp[group][i];
    if (p->epoch != port_name_epoch || p->key != key || p->cap < (u32)entry->numAnims) {
        for (u32 k = 0; k < p->cap; k++) {
            dcPlanFree(&p->an[k]);
        }
        free(p->an);
        p->an = calloc((u32)entry->numAnims, sizeof(DcAnim));
        p->cap = p->an ? (u32)entry->numAnims : 0;
        p->epoch = port_name_epoch;
        p->key = key;
    }
    if (p->an == NULL) {
        return NULL;
    }
    a = &p->an[j];
    if (a->hdr != ((MapEntryAnimData*)entry->animData)[j].anim) {
        dcBuildAnim(a, ((MapEntryAnimData*)entry->animData)[j].anim);
    }
    return a;
}
#endif

/**
 * Per-frame map update from mariost: advances each playing map animation by its clock
 * and rate (looping or stopping at the end, handling pause and resume) and applies its joint, material, alpha,
 * light and light colour tracks, then recalculates the changed object matrices.
 */
void mapMain(void) {
    int i_, j_;
    MapEntry* e_;
    MapWork* w_;
    MapObject* o;
    MapObject* o_;
    s32 c, n;
    f32 cur;
    MapWork* wp = &mapWork[activeGroup];
    MapEntry* entry;
    char mbuf[0x100];
    s32 i, j;
    s32 k;
    MapEntryAnimData* anim;
    BOOL changed;
    OSTime ms, t;
    char abuf[0x100];
    Mtx scale;
    f32 v[9];
    f32 cv[5];

#if VERSION <= VERSION_DEMO_JP
    for (i = 0; i < wp->entries[0].count; i++) {
        entry = &wp->entries[i];
#else
    entry = wp->entries;
    for (i = 0; i < wp->entries[0].count; entry++, i++) {
#endif
        changed = FALSE;
        anim = (MapEntryAnimData*)entry->animData;
        for (j = 0; j < entry->numAnims; j++, anim++) {
            MapAnimList* jl = anim->anim->jointAnims;
            MapAnimList* ml = anim->anim->materialAnims;
            MapAnimList* al = anim->anim->alphaAnims;
            MapAnimList* ll = anim->anim->lightAnims;
            MapAnimList* lc = anim->anim->lightColorAnims;

            if (!(anim->flags & MAP_ANIM_FLAG_PLAYING) || (anim->flags & MAP_ANIM_FLAG_ENDED)) {
                continue;
            }
            if (anim->flags & MAP_ANIM_FLAG_LV0) {
                t = gp->systemLv0Time;
            } else if (anim->flags & MAP_ANIM_FLAG_LV1) {
                t = gp->systemLv1Time;
            } else if (anim->flags & MAP_ANIM_FLAG_LV2) {
                t = gp->systemLv2Time;
            } else if (anim->flags & MAP_ANIM_FLAG_LV3) {
                t = gp->systemLv3Time;
            } else if (gp->inBattle) {
                t = gp->renderTime;
            } else {
                t = gp->renderFieldTime;
            }
            if (!(anim->flags & MAP_ANIM_FLAG_PAUSED)) {
                ms = OSTicksToMilliseconds(t);
                // written out: mapAnimFps() here swaps the fmuls operands
#if VERSION >= VERSION_DEMO_EU
                cur = 60.0f * (f32)(u64)(ms - anim->startTime) / 1000.0f;
#else
                cur = gp->framerate * (f32)(u64)(ms - anim->startTime) / 1000.0f;
#endif
                if (cur < anim->time) {
                    anim->time = anim->time - (anim->time - cur);
                } else {
                    anim->time = anim->time + anim->rate * (cur - anim->time);
                }
                anim->startTime = OSTicksToMilliseconds(t);
                anim->startTime -= (u64)(1000.0f * anim->time / mapAnimFps());
            } else if (anim->flags & MAP_ANIM_FLAG_RESUME) {
                anim->startTime = OSTicksToMilliseconds(t);
                anim->startTime -= (u64)(1000.0f * anim->time / mapAnimFps());
                anim->flags &= ~MAP_ANIM_FLAG_RESUME;
                anim->flags &= ~MAP_ANIM_FLAG_PAUSED;
            }
            if (anim->time >= anim->anim->length) {
                if (anim->flags & MAP_ANIM_FLAG_LOOP) {
                    f32 t2 = anim->time;
                    while (t2 > anim->anim->length) {
                        t2 -= anim->anim->length;
                    }
                    anim->time = t2;
                    anim->startTime = OSTicksToMilliseconds(t);
                    anim->startTime -= (u64)(1000.0f * anim->time / mapAnimFps());
                } else {
                    anim->time = anim->anim->length;
                    anim->flags |= MAP_ANIM_FLAG_ENDED;
                }
            }
#ifdef TARGET_PORT
            DcAnim* dca = dcPlanFor(entry, activeGroup, i, j);
#endif
            if (jl) {
                for (k = 0; k < jl->count; k++) {
#ifdef TARGET_PORT
                    if (dca != NULL && dca->jo != NULL) {
                        o = dca->jo[k];
                    } else
#endif
                    o = mapGetMapObj((const char*)jl->items[k]->name);
                    if (o) {
                        mapCalcAnimMatrix(o->animMtx, o->localMtx, anim, (MapAnimJoint*)jl->items[k]);
                        changed = TRUE;
                        o->flags |= MAPOBJ_FLAG_ANIM_MTX;
                        o->flags |= MAPOBJ_FLAG_MTX_DIRTY;
                    }
                }
            }
            if (ml) {
                for (k = 0; k < ml->count; k++) {
#ifdef TARGET_PORT
                    if (dca != NULL && dca->mat != NULL) {
                        for (int x_ = 0; x_ < 3; x_++) {
                            u8* mo_ = dca->mat[k * 3 + x_];
                            if (mo_) {
                                mapMainMatKeys_(anim, (void*)ml->items[k], mo_);
                            }
                        }
                        continue;
                    }
#endif
                    mapMainMat(anim, ml->items[k], mbuf, NULL);
                    mapMainMat(anim, ml->items[k], mbuf, "_v");
                    mapMainMat(anim, ml->items[k], mbuf, "_v_x");
                }
            }
            if (al) {
                for (k = 0; k < al->count; k++) {
#ifdef TARGET_PORT
                    if (dca != NULL && dca->alp != NULL) {
                        for (int x_ = 0; x_ < 3; x_++) {
                            u8* mo_ = dca->alp[k * 3 + x_];
                            if (mo_) {
                                mapMainAlphaKeys_(anim, (void*)al->items[k], mo_);
                            }
                        }
                        continue;
                    }
#endif
                    mapMainAlpha(anim, al->items[k], abuf, NULL);
                    mapMainAlpha(anim, al->items[k], abuf, "_v");
                    mapMainAlpha(anim, al->items[k], abuf, "_v_x");
                }
            }
            if (ll) {
                for (k = 0; k < ll->count; k++) {
                    LightEntry* lp = lightNameToPtr((const char*)ll->items[k]->name);
                    if (lp) {
                        mapMainLight_ll(anim, lp, (MapAnimLightData*)ll->items[k], v);
                    }
                }
            }
            if (lc) {
                for (k = 0; k < lc->count; k++) {
                    LightEntry* lp = lightNameToPtr((const char*)lc->items[k]->name);
                    if (lp) {
                        mapMainLight_lc(anim, lp, (MapAnimLightData2*)lc->items[k], cv);
                    }
                }
            }
        }
        if (changed) {
            PSMTXScale(scale, 10.0f, 10.0f, 10.0f);
            MAP_RECALC_ROOT(entry->rootMapObj, scale);
        }
    }
}

static void mapSetTextureMatrix(MapMaterial* mat);

static void _mapDispMapObj(CameraId cam, MapObject* obj);
static void _mapDispMapObj(CameraId cam, MapObject* obj);
static inline void mapSetObjFog(MapObject* obj);
static void _mapDispMapGrp(CameraId cam, MapObject* obj);
static void _mapDispMapGrp(CameraId cam, MapObject* obj);
static void _mapDispMapGrp_NoMaterial(CameraId cam, MapObject* obj);
static void _mapDispMapGrp_NoMaterial(CameraId cam, MapObject* obj);
static void mapSetPolygon(MapObject* obj, MapFileMesh* mesh);
static void mapSetPolygon(MapObject* obj, MapFileMesh* mesh);
static void mapSetTextureMatrix(MapMaterial* mat);
static void mapSetTextureMatrix(struct MapMaterial* mat);
static void mapSetPolygonVtxDesc(MapObject* obj, MapFileMesh* mesh);
static void mapSetPolygonVtxDesc(MapObject* obj, MapFileMesh* mesh);

/**
 * TRUE when the object must go in the translucent pass:
 * its own colour (flag 0x40) or its material is not fully opaque,
 * or the map-wide blend colour (entry flag 2, unless object flag 0x800)
 * or second blend colour (entry flag 4, unless object flag 0x1000) is.
 */
static inline BOOL mapObjIsTranslucent(u32 flags, GXColor objColor, GXColor matColor) {
    if ((flags & MAPOBJ_FLAG_COLOR_ALPHA) && objColor.a != 0xFF) {
        return TRUE;
    }
    if (matColor.a != 0xFF) {
        return TRUE;
    }
    if (!(flags & MAPOBJ_FLAG_NO_BLEND) && (mapGetWork()->entries[0].flags & MAPENT_FLAG_BLEND) && mapGetWork()->entries[0].blend.a != 0xFF) {
        return TRUE;
    }
    if (!(flags & MAPOBJ_FLAG_NO_BLEND2) && (mapGetWork()->entries[0].flags & MAPENT_FLAG_BLEND2) && mapGetWork()->entries[0].blend2.a != 0xFF) {
        return TRUE;
    }
    return FALSE;
}

/** Draws every packed display list of the mesh straight from the map file. */
static inline void callPackedLists(MapFileMesh* mesh) {
    int j;
    for (j = 0; j < mesh->displayListCount; j++) {
        GXCallDisplayList((void*)mesh->displayLists.packedLists[j].offset, mesh->displayLists.packedLists[j].size);
    }
}

/**
 * Draws one map object on camera cam: for objects drawn inside a group, sets the GX blend,
 * alpha test and z mode for its blend mode and (flag 0x8000) biases the depth projection by its index among its
 * siblings; then loads its matrices, cull mode and fog and draws each part from the prebuilt display lists
 * or by setting up the material and mesh. Skips hidden or fully transparent group members.
 */
#ifdef TARGET_PORT
/*
 * nmap (docs/archive/PORT_3DS_NATIVE_RENDER.md): map parts drawn as retained items (port3ds/gx_ret.h). Per part, baked once:
 * the state its GX path writes (stage 1, display-list parts: the vertex description and the material display list
 * makeDisplayList recorded; stage 2, lit/non-display-list parts: mapSetMaterialL without the light objects, keyed by
 * its inputs, and the cull mode with the vertex description) and its packed lists' batch. Per frame: the texture
 * matrices and the last-stage colour (KCOLOR0) through the game's own functions, the light objects through the
 * game's own loop (stage 2), the deltas, the class records (stage 1b: the PICA class ids kept per part and context,
 * put in force without interning), the batch's chunk. Everything else in _mapDispMapObj stays as it is.
 * Built on an object's first draw after makeDisplayList; freed by makeDisplayList, mapUnLoad and bmapUnLoad.
 */
#include "port3ds/gx_ret.h"
#include "port3ds/plist.h"
#include "port3ds/gx_cull.h"
static void mapSetMaterialL(MapObject* obj, void* material, LightEntry** lightsIn, s32 countIn, BOOL lightsOnly);
static s32 mapSetLight(MapObject* obj, LightEntry** lights);

#define NM_KEYW 21 // count, 8 x (light, its flags), ambient colour and presence, material colour, object flags
typedef struct {
    GxRetState* st;  // stage 1: vertex description + material list; stage 2: cull mode + vertex description
    GxRetState* mat; // stage 2: mapSetMaterialL without the light objects, for key
    GxRetMesh mesh;
    GxRetCls cls; // stage 1b: class records by (context, konst colour 0)
    PlItem pl;    // plmap: the part as a retained item (display-list parts: st, mesh, cls)
    u32 key[NM_KEYW];
    u8 reason; // GX_RET_R_*: GX_RET_R_NONE when baked
    u8 rebakes;
    u8 nkey;
    u8 lit; // stage 2
    // nmapcov=2: a part of an object with a TEV callback (no other per-frame flag): its material is baked with the callback
    // and the callback runs again each frame on the baked state (what it reads per frame: the camera and the object matrix,
    // which only change the texture matrices it loads)
    u8 cbcand; // built as a callback part
    u8 cbok;   // the bake captured the callback's inputs
    MapTevCallback cbfn;
    s32 cbDrawMode, cbStage, cbCoord, cbMap, cbInd;
} NmPart;
typedef struct {
    NmPart* parts; // partCount, NULL: not built
    u32 reason;    // the object's reason when parts is NULL after a build
    u32 sig;       // nmapcov=2: the flags the build used (display list, callback slot): the parts are built again when they change
    u32 rebuilds;
} NmObj;
typedef struct {
    MapObject* objects;
    s32 n;
    void* dl;
    GxRetArena* arena;
    NmObj* obj;
} NmSlot;
static NmSlot nmSlot[4]; // (mapWork index, entry index)

static void nmapFreeSlot(NmSlot* s) {
    gx_ret_arena_free(s->arena);
    memset(s, 0, sizeof(*s));
}

/** makeDisplayList's hook: the entry's parts are built again on their next draw. */
static void nmapStale(s32 group) {
    u32 k = (u32)(mapGetWork() - mapWork) * 2 + (u32)group;
    if (k < 4) {
        nmapFreeSlot(&nmSlot[k]);
    }
}

static void nmapFreeAll(void) {
    int k;
    for (k = 0; k < 4; k++) {
        nmapFreeSlot(&nmSlot[k]);
    }
}

typedef struct {
    MapObject* obj;
    MapFileMesh* mesh;
    void* list;
    u32 size;
} NmBakeDL;
static void nmapBakeDLFn(void* a) {
    NmBakeDL* b = a;
    mapSetPolygonVtxDesc(b->obj, b->mesh);
    gx_ret_state_list(b->list, b->size);
}
static void nmapBakeMeshFn(void* a) {
    NmBakeDL* b = a;
    GXSetCullMode(culling[b->obj->joints->drawMode->cullMode]);
    mapSetPolygonVtxDesc(b->obj, b->mesh);
}
typedef struct {
    MapObject* obj;
    void* material;
    LightEntry** lights;
    s32 count;
} NmBakeMat;
// the inputs mapSetMaterialTev gave the TEV callback in the last bake (nmapcov=2)
static struct {
    int valid;
    MapTevCallback fn;
    s32 drawMode, stage, coord, map, ind;
} nmCbCap;
static void nmapBakeMatFn(void* a) {
    NmBakeMat* b = a;
    nmCbCap.valid = 0;
    mapSetMaterialL(b->obj, b->material, b->lights, b->count, FALSE);
}

/** The callback of slot (flags & MAPOBJ_FLAG_TEV_CALLBACK_MASK) in the active group, as mapSetMaterialTev reads it. */
static MapTevCallback nmapCurCallback(u32 flags) {
    return ((MapTevCallback*)((u8*)&mapWork[activeGroup] + offsetof(MapEntry, tevCallbacks)))[(u32)(flags & MAPOBJ_FLAG_TEV_CALLBACK_MASK) >> 24];
}

/** The TEV callback again with the inputs of the bake (mapSetMaterialTev's call), after the baked material state. */
static void nmapReplayCallback(MapObject* obj, const NmPart* p) {
    MapTevCallbackInfo info;
    *(MapObject**)info.mapObj = current_mp;
    info.mtx = obj->modelWorldMtx;
    *(s32*)info.drawMode = p->cbDrawMode;
    info.tevStage = p->cbStage;
    info.texCoord = p->cbMap;
    info.texMap = p->cbCoord;
    info.indStage = p->cbInd;
    p->cbfn(&info);
}

static int nmapBakeMesh(GxRetArena* arena, NmPart* p, MapFileMesh* mesh) {
    const void* lists[64];
    u32 sizes[64];
    const void** bl = lists;
    u32* bs = sizes;
    int j;
    int n = (int)mesh->displayListCount;
    if (n < 1 || n > (gx_ret_cov ? 1024 : 64)) { // 1024: gxbatch's member limit
        return 0;
    }
    if (n > 64) {
        bl = gx_ret_alloc(arena, (u32)n * (u32)sizeof(void*));
        bs = gx_ret_alloc(arena, (u32)n * 4u);
        if (bl == NULL || bs == NULL) {
            return 0;
        }
    }
    for (j = 0; j < n; j++) {
        bl[j] = (const void*)mesh->displayLists.packedLists[j].offset;
        bs[j] = mesh->displayLists.packedLists[j].size;
    }
    return gx_ret_bake_mesh(arena, &p->mesh, bl, bs, (u32)n);
}

// mapSetMaterialTev inputs that change per frame or come from other drivers: such parts stay on GX (stage 2)
#define NM_SIG_FLAGS (MAPOBJ_FLAG_DISPLAY_LIST | MAPOBJ_FLAG_TEV_CALLBACK_MASK)
#define NM_DYN_FLAGS                                                                                                  \
    (MAPOBJ_FLAG_CHAR_SHADOW | MAPOBJ_FLAG_PROJ_TEXTURE | MAPOBJ_FLAG_DEPTH_SHADOW | MAPOBJ_FLAG_DEPTH_SHADOW_ADD |   \
     MAPOBJ_FLAG_HIGHLIGHT | MAPOBJ_FLAG_HIGHLIGHT_OBJ_COLOR | MAPOBJ_FLAG_CHARGE_SHINE | MAPOBJ_FLAG_TEV_CALLBACK_MASK)

static __attribute__((noinline, cold)) void nmapBuildObj(NmSlot* s, NmObj* no, MapObject* obj) {
    MapWork* wp = mapGetWork();
    int i;
    s32 n = obj->joints->partCount;
    BOOL dl = (obj->flags & MAPOBJ_FLAG_DISPLAY_LIST) != 0;
    if (n < 1 || n > 8) {
        no->reason = GX_RET_R_KIND;
        return;
    }
    no->sig = obj->flags & NM_SIG_FLAGS;
    if (s->arena == NULL) {
        s->arena = gx_ret_arena_new();
    }
    no->parts = s->arena != NULL ? gx_ret_alloc(s->arena, (u32)n * sizeof(NmPart)) : NULL;
    if (no->parts == NULL) {
        no->reason = GX_RET_R_BAKE;
        return;
    }
    for (i = 0; i < n; i++) {
        NmPart* p = &no->parts[i];
        MapFileMesh* mesh = obj->joints->parts[i].mesh;
        MapMaterial* mat = obj->joints->parts[i].material;
        NmBakeDL b = {obj, mesh, dl ? obj->displayList[i] : NULL, dl ? obj->displayListSize[i] : 0};
        if (!(wp->entries[obj->groupIndex].flags & MAPENT_FLAG_VER_1_02)) {
            p->reason = GX_RET_R_FORMAT; // immediate GXBegin vertices
            continue;
        }
        if (!dl && gx_ret_cov >= 2 && (obj->flags & MAPOBJ_FLAG_TEV_CALLBACK_MASK) &&
            (obj->flags & NM_DYN_FLAGS) == (obj->flags & MAPOBJ_FLAG_TEV_CALLBACK_MASK) &&
            !(mat->tevMode && (*mat->tevMode == 8 || *mat->tevMode == 9)) && nmapCurCallback(obj->flags) != NULL) {
            p->cbcand = 1; // nmapcov=2: baked with the callback, which runs again each frame (nmapDrawParts)
            p->cbfn = nmapCurCallback(obj->flags);
        } else if (!dl && ((obj->flags & NM_DYN_FLAGS) || (mat->tevMode && (*mat->tevMode == 8 || *mat->tevMode == 9)))) {
            p->reason = GX_RET_R_DYN; // retrace-driven colour, the queen scroll, shadows and highlights
            continue;
        }
        if (!nmapBakeMesh(s->arena, p, mesh)) {
            p->reason = GX_RET_R_FORMAT;
            continue;
        }
        p->st = gx_ret_bake_state(s->arena, dl ? nmapBakeDLFn : nmapBakeMeshFn, &b, 0);
        p->reason = p->st != NULL ? GX_RET_R_NONE : GX_RET_R_BAKE;
        p->lit = !dl;
        pl_item_set(&p->pl, p->st, &p->mesh, &p->cls);
    }
}

/** The object's retained parts (built on first use), or NULL. */
static NmObj* nmapObj(MapObject* obj) {
    MapWork* wp = mapGetWork();
    u32 k = (u32)(wp - mapWork) * 2 + (u32)obj->groupIndex;
    MapEntry* e;
    NmSlot* s;
    NmObj* no;
    if (k >= 4) {
        return NULL;
    }
    e = &wp->entries[obj->groupIndex];
    s = &nmSlot[k];
    if (s->obj == NULL || s->objects != e->objects || s->n != e->numJoints || s->dl != e->dispListBuf) {
        nmapFreeSlot(s);
        if (e->objects == NULL || e->numJoints < 1) {
            return NULL;
        }
        s->arena = gx_ret_arena_new();
        s->obj = s->arena != NULL ? gx_ret_alloc(s->arena, (u32)e->numJoints * sizeof(NmObj)) : NULL;
        if (s->obj == NULL) {
            nmapFreeSlot(s);
            return NULL;
        }
        s->objects = e->objects;
        s->n = e->numJoints;
        s->dl = e->dispListBuf;
    }
    if ((u32)(obj - e->objects) >= (u32)e->numJoints) {
        return NULL;
    }
    no = &s->obj[obj - e->objects];
    if (gx_ret_cov >= 2 && no->parts != NULL && no->sig != (obj->flags & NM_SIG_FLAGS) && no->rebuilds < 3) {
        // a map script changed the object after the build (display list off, a TEV callback on): its parts are built again
        no->parts = NULL;
        no->reason = 0;
        no->rebuilds++;
    }
    if (no->parts == NULL && no->reason == 0) {
        MC_LAP(MC_LOOKUP);
        nmapBuildObj(s, no, obj);
        MC_LAP(MC_BUILD);
    }
    return no;
}

static u32 nmapC2U(GXColor c) {
    return (u32)c.r << 24 | (u32)c.g << 16 | (u32)c.b << 8 | c.a;
}

/** Stage 2's key: what mapSetMaterialL reads beside the material and the map file. */
static u32 nmapKey(u32* key, MapObject* obj, MapMaterial* mat, LightEntry** lights, s32 count) {
    LightEntry* amb = lightGetAmbient();
    s32 i;
    u32 n = 0;
    key[n++] = (u32)count;
    for (i = 0; i < count; i++) {
        key[n++] = (u32)(uintptr_t)lights[i];
        key[n++] = (u32)lights[i]->flags;
    }
    key[n++] = amb != NULL ? nmapC2U(amb->color) : 0x000000FFu;
    key[n++] = amb != NULL;
    key[n++] = nmapC2U(mat->color);
    key[n++] = obj->flags;
    return n;
}

/** plmap: a display-list part as one ring event (port3ds/plist.h). 0: not drawn, the caller makes the GX path's steps.
 * plmap=2: the GX path's state calls run after it on the state before, and the two states are compared (as nmap=2). */
static int nmapPlDraw(MapObject* obj, NmPart* p, int i, MapFileMesh* mesh) {
    int v = pl_on() == 2;
    if (v) {
        gx_ret_vbegin();
    }
    if (!pl_draw(&p->pl)) {
        return 0;
    }
    if (v) {
        NmBakeDL b = {obj, mesh, obj->displayList[i], obj->displayListSize[i]};
        gx_ret_vmid();
        nmapBakeDLFn(&b);
        gx_ret_vend((u32)(obj - mapGetWork()->entries[obj->groupIndex].objects) << 4 | (u32)i);
    }
    return 1;
}

/* Debug counter cullstat=N: per N frames, the native map draws whose object box lies fully outside the view volume
 * (what the game's own mapDisp bbox cull did not already remove: only the objects it let through are drawn here). */
static int nmCullStat = -1;
static struct {
    u32 objs, parts, bytes;                   // native parts drawn (what reaches the part loop)
    u32 cobjs, cparts, cbytes;                // would-be culled by any plane
    u32 sobjs, sparts, sbytes;                // would-be culled by a side plane (left, right, bottom, top) only
    u32 nocull;                               // objects whose box is empty or zero (not tested)
    u32 frames;
} nmCs;

static u32 nmGxCulledParts;

static u32 nmapMeshBytes(const GxRetMesh* m) {
    u32 i, b = 0;
    for (i = 0; i < m->n; i++) {
        b += m->sizes[i];
    }
    return b;
}

/** gx_cull test of the object's box with the draw's matrix and the game's projection (Debug counter and the side-plane cull). */
static unsigned nmapObjOutside(const MapObject* obj, Mtx mtx) {
    f32 proj[7];
    const MapFileJoint* j = obj->joints;
    float bmin[3] = {j->bboxMin.x, j->bboxMin.y, j->bboxMin.z};
    float bmax[3] = {j->bboxMax.x, j->bboxMax.y, j->bboxMax.z};
    GXGetProjectionv(proj);
    return gx_cull_box_outside((const float(*)[4])mtx, proj, bmin, bmax, port_wide_scale());
}

/* ---- mapjob (Debug switch, TEMPORARY A/B; docs/PORT_3DS_ICACHE_CORE0.md section 19) ------------------------------------
 * The pure compute steps of the per-object map draw run on a job worker while core 0 goes on: at the end of mapDisp (the
 * dispEntry list of the frame is complete) core 0 snapshots the camera views, projections and the object list and hands ONE
 * job to plat_job_submit. The job walks every object once (matrix = view x model, normal matrix, side-plane box test,
 * non-identity texture matrices) and publishes progress with one release store per object. A dispDraw callback uses an
 * entry only when (1) the job has passed that object (acquire load; else it computes inline and counts a wait), and
 * (2) its inputs equal the job's copies bit for bit (model matrix, camera view, projection, material transform; else the
 * game's own code runs). So the GX calls and their arguments are the same bits in the same order. The job reads live game
 * memory only into locals, then computes from the locals, so a torn read can only fail a guard, never give a wrong use.
 * No GX, heap, OS or log call in the job (core 0 sizes the tables from the previous frame's high-water marks).
 * The lookup (nmapObj) stays in the callback: it reads state that builds in earlier callbacks change.
 * mapjob=2: every used entry is also computed the old way in the callback and compared (mismatch log, totals). */
typedef struct {
    MapTexXform x; // the inputs of the matrix
    f32 m[12];
} MphTex;
typedef f32 MphM[12];
static struct {
    MapWork* wp;
    u32 n0, n, gen, cap;
    u32 pcap, tcap;
    u32* sgen;   // per slot: batch id
    u32* sidx;   // per slot: index in list (the job has passed it when sidx < done)
    u8* scam;    // camera id of the batch
    u8* sflag;   // MPH_F_*
    u8* sout;    // gx_cull bits
    f32 (*sworld)[12];
    f32 (*smtx)[12];
    f32 (*snrm)[12];
    u32* spart0; // first part record (valid with MPH_F_TEX)
    u16* spcnt;
    u32* pmask; // per part: samplers with a pooled matrix
    u32* pbase; // per part: first pool entry
    MphTex* pool;
    u32 npart, npool;  // job-owned while it runs
    u32 needpart;      // job: parts seen (sizes pmask/pbase next frame)
    u32 ovf;           // job: a texture pool overflowed
    volatile u32 done; // objects the job has finished (release store by the job)
    u32* list;         // slots of this batch
    MapObject** lobj;
    u32 nlist;
    f32 ws;
    u8 camok[CAMERA_MAX];
    f32 view[CAMERA_MAX][12];
    f32 proj[CAMERA_MAX][7];
} mph;
#define MPH_F_MTX 1  // smtx (and the world copy) valid
#define MPH_F_NRM 2  // snrm valid
#define MPH_F_CULL 8 // sout valid
#define MPH_F_TEX 16 // texture matrices of the parts valid
static void mapSetTextureMatrixP(MapMaterial* mat, u32 mask, const MphTex* pool);
static int s_mph_core = 1; // mapjobcore: 1 worker 1 (core 1, needs jobw1=1; else worker 0), 2 worker 0 (core 2)
static int s_mph = -1; // 0 off, 1 on, 2 on + compare with the inline code
static PlatJob s_mph_job;
static struct {
    u32 batches, objs, mtx, cull, tex, texinl, gfail, pfail, waits, mism;
} mphst;
static u32 mphLogged;

static inline int mphOn(void) {
    if (__builtin_expect(s_mph < 0, 0)) {
        s_mph = plat_debug() ? plat_switch_int("mapjob", 0) : 0;
        s_mph_core = plat_switch_int("mapjobcore", 1);
        if (s_mph != 0) {
            PLOG_I("mapjob=%d (mapjobcore=%d): map matrix, cull and texture matrices computed by a job worker per frame%s", s_mph, s_mph_core,
                   s_mph == 2 ? ", compared with the inline code" : "");
        }
    }
    return s_mph;
}

/** The job has finished (no worker reads the objects or the tables); the results stay valid for this frame. */
static void mphJoin(void) {
    if (s_mph_job != 0) {
        plat_job_join(s_mph_job);
        s_mph_job = 0;
    }
}

/** Before map objects are freed or moved: the job must not still read them, and the batch ends. */
static void portMapJobQuiesce(void) {
    mphJoin();
    mph.wp = NULL;
}

static inline int mphSame12(const f32* a, const f32* b) {
    const u32* x = (const u32*)a;
    const u32* y = (const u32*)b;
    return ((x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2]) | (x[3] ^ y[3]) | (x[4] ^ y[4]) | (x[5] ^ y[5]) | (x[6] ^ y[6]) |
            (x[7] ^ y[7]) | (x[8] ^ y[8]) | (x[9] ^ y[9]) | (x[10] ^ y[10]) | (x[11] ^ y[11])) == 0;
}

static __attribute__((noinline, cold)) void mphMismatch(const char* what, u32 slot) {
    mphst.mism++;
    if (mphLogged < 20) {
        mphLogged++;
        PLOG_W("mapjob verify: mismatch %s at slot %lu", what, (unsigned long)slot);
    }
}

static int mphGrow(u32 n) {
    u32 cap;
    if (n <= mph.cap) {
        return 1;
    }
    cap = mph.cap ? mph.cap : 1024;
    while (cap < n) {
        cap <<= 1;
    }
#define MPH_RE(p, T)                         \
    do {                                     \
        T* q_ = realloc(p, cap * sizeof(T)); \
        if (q_ == NULL)                      \
            return 0;                        \
        p = q_;                              \
    } while (0)
    MPH_RE(mph.sgen, u32);
    MPH_RE(mph.sidx, u32);
    MPH_RE(mph.scam, u8);
    MPH_RE(mph.sflag, u8);
    MPH_RE(mph.sout, u8);
    MPH_RE(mph.sworld, MphM);
    MPH_RE(mph.smtx, MphM);
    MPH_RE(mph.snrm, MphM);
    MPH_RE(mph.spart0, u32);
    MPH_RE(mph.spcnt, u16);
    MPH_RE(mph.list, u32);
    MPH_RE(mph.lobj, MapObject*);
#undef MPH_RE
    // a slot never filled has gen 0; batches count from 1
    memset(mph.sgen + mph.cap, 0, (cap - mph.cap) * sizeof(u32));
    mph.cap = cap;
    return 1;
}

/** The part and pool tables for this batch, from the previous batch's high-water marks (core 0, job not running). */
static void mphGrowTex(void) {
    if (mph.pcap == 0 || mph.needpart > mph.pcap) {
        u32 cap = mph.pcap ? mph.pcap : 4096;
        u32* a;
        u32* b;
        while (cap < mph.needpart) {
            cap <<= 1;
        }
        if (cap != mph.pcap) {
            a = realloc(mph.pmask, cap * sizeof(u32));
            b = a != NULL ? realloc(mph.pbase, cap * sizeof(u32)) : NULL;
            if (a != NULL) {
                mph.pmask = a;
            }
            if (b != NULL) {
                mph.pbase = b;
                mph.pcap = cap;
            } else if (a != NULL) {
                mph.pcap = 0; // pmask grew, pbase did not: the texture part is off until the next try
            }
        }
    }
    if (mph.tcap == 0 || mph.ovf) {
        u32 cap = mph.tcap ? mph.tcap * 2 : 1024;
        MphTex* p = realloc(mph.pool, cap * sizeof(MphTex));
        if (p != NULL) {
            mph.pool = p;
            mph.tcap = cap;
        }
        mph.ovf = 0;
    }
}

/** The object's slot, or ~0. */
static inline u32 mphSlot(const MapWork* wp, const MapObject* obj) {
    u32 g = (u32)obj->groupIndex;
    u32 idx, lim;
    if (wp != mph.wp || g > 1) {
        return ~0u;
    }
    idx = (u32)(obj - wp->entries[g].objects);
    lim = g ? mph.n - mph.n0 : mph.n0;
    return idx < lim ? (g ? mph.n0 : 0) + idx : ~0u;
}

static void mphProj(const CameraEntry* c, f32* p) { // what GXSetProjection stores
    p[0] = (f32)c->projType;
    p[1] = c->projection[0][0];
    p[3] = c->projection[1][1];
    p[5] = c->projection[2][2];
    p[6] = c->projection[2][3];
    if (c->projType == GX_PERSPECTIVE) {
        p[2] = c->projection[0][2];
        p[4] = c->projection[1][2];
    } else {
        p[2] = c->projection[0][3];
        p[4] = c->projection[1][3];
    }
}

static void mphAdd(CameraId cam, MapObject* obj, int recurse) {
    u32 s = mphSlot(mph.wp, obj);
    if (s != ~0u && mph.sgen[s] != mph.gen && (u32)cam < CAMERA_MAX) {
        mph.sgen[s] = mph.gen;
        mph.sflag[s] = 0;
        mph.scam[s] = (u8)cam;
        mph.sidx[s] = mph.nlist;
        mph.list[mph.nlist] = s;
        mph.lobj[mph.nlist] = obj;
        mph.nlist++;
    }
    if (recurse) {
        if (obj->child) {
            mphAdd(cam, obj->child, 1);
        }
        if ((obj->flags & MAPOBJ_FLAG_IN_GROUP) && obj->next) {
            mphAdd(cam, obj->next, 1);
        }
    }
}

/* The texture matrix of one transform, as mapSetTextureMatrix builds it (that function calls this). 0: the transform is not
 * the identity but builds no matrix (the game's code then keeps the matrix of the previous sampler): *mtx not written. */
static int mapTexXformMtx(const MapTexXform* xf, Mtx mtx) {
    Mtx tmpMtx, transMtx, rotMtx, scaleMtx;
    const f32 sx = xf->sx, rot = -xf->rot, sy = xf->sy, ty = -xf->ty, tx = xf->tx;
    if (rot) {
        const f32 cx = 0.5f * xf->cx * xf->sx;
        const f32 cy = (1.0f - 0.5f * xf->cy) * xf->sy;
        MTXTrans(mtx, cx, cy, 0.0f);
        MTXRotRad(rotMtx, 'z', MTXDegToRad(rot));
        MTXTrans(tmpMtx, -cx, -cy, 0.0f);
        MTXConcat(mtx, rotMtx, rotMtx);
        MTXConcat(rotMtx, tmpMtx, rotMtx);
    }
    if (sx || sy) {
        MTXScale(scaleMtx, sx, sy, 1.0f);
    }
    if (tx || ty) {
        MTXTrans(transMtx, tx, ty, 0.0f);
    }
    if (rot) {
        if (sx || sy) {
            MTXConcat(rotMtx, scaleMtx, mtx);
            if (tx || ty) {
                MTXConcat(mtx, transMtx, mtx);
            }
        } else if (tx || ty) {
            MTXConcat(rotMtx, transMtx, mtx);
        } else {
            MTXCopy(rotMtx, mtx);
        }
    } else if (sx || sy) {
        if (tx || ty) {
            MTXConcat(scaleMtx, transMtx, mtx);
        } else {
            MTXCopy(scaleMtx, mtx);
        }
    } else if (tx || ty) {
        MTXCopy(transMtx, mtx);
    } else {
        return 0;
    }
    return 1;
}

static inline int mphTexIdentity(const MapTexXform* x) {
    return 1.0f == x->sx && 1.0f == x->sy && 0.0f == x->tx && 0.0f == -x->ty && 0.0f == -x->rot;
}

/** The job (worker thread, or core 0 when it joins a job the worker has not started). Pure: reads game memory into locals,
 * writes only the mph tables; no GX, heap, OS or log call. */
static __attribute__((noinline)) void mphJob(void* arg) {
    const f32 ws = mph.ws;
    const u32 n = mph.nlist;
    u32 i, p;
    (void)arg;
    for (i = 0; i < n; i++) {
        const u32 s = mph.list[i];
        const MapObject* obj = mph.lobj[i];
        const u32 cam = mph.scam[s];
        const MapFileJoint* j = obj->joints;
        u32 fl = 0;
        if (mph.camok[cam]) {
            Mtx w;
            memcpy(w, obj->modelWorldMtx, 48);
            memcpy(mph.sworld[s], w, 48);
            PSMTXConcat((f32(*)[4])mph.view[cam], (f32(*)[4])w, (f32(*)[4])mph.smtx[s]);
            fl |= MPH_F_MTX;
            if (!(obj->flags & MAPOBJ_FLAG_DISPLAY_LIST)) {
                PSMTXInvXpose((f32(*)[4])mph.smtx[s], (f32(*)[4])mph.snrm[s]);
                fl |= MPH_F_NRM;
            }
            if (j != NULL) {
                float bmin[3], bmax[3];
                bmin[0] = j->bboxMin.x;
                bmin[1] = j->bboxMin.y;
                bmin[2] = j->bboxMin.z;
                bmax[0] = j->bboxMax.x;
                bmax[1] = j->bboxMax.y;
                bmax[2] = j->bboxMax.z;
                mph.sout[s] = (u8)gx_cull_box_outside((const float(*)[4])mph.smtx[s], mph.proj[cam], bmin, bmax, ws);
                fl |= MPH_F_CULL;
            }
        }
        if (j != NULL && mph.pcap != 0 && mph.tcap != 0) {
            const u32 pc = (u32)j->partCount;
            const u32 np0 = mph.npart;
            const u32 nq0 = mph.npool;
            int ok = 1;
            mph.needpart += pc;
            if (np0 + pc <= mph.pcap) {
                mph.spart0[s] = np0;
                mph.spcnt[s] = (u16)pc;
                for (p = 0; p < pc && ok; p++) {
                    const MapMaterial* mat = j->parts[p].material;
                    u32 mask = 0;
                    s32 k;
                    mph.pbase[np0 + p] = mph.npool;
                    for (k = mat->samplerCount - 1; k >= 0; k--) {
                        MapTexXform xf = mat->xforms[k]; // local copy: the matrix and its guard copy are one value
                        Mtx m;
                        if (mphTexIdentity(&xf)) {
                            continue;
                        }
                        if (mph.npool >= mph.tcap) {
                            mph.ovf = 1;
                            ok = 0;
                            break;
                        }
                        if (mapTexXformMtx(&xf, m)) {
                            mph.pool[mph.npool].x = xf;
                            memcpy(mph.pool[mph.npool].m, m, 48);
                            mph.npool++;
                            mask |= 1u << k;
                        }
                    }
                    mph.pmask[np0 + p] = mask;
                }
                if (ok) {
                    mph.npart = np0 + pc;
                    fl |= MPH_F_TEX;
                } else {
                    mph.npool = nq0; // no room: this object's texture matrices run inline
                }
            }
        }
        mph.sflag[s] = (u8)fl;
        __atomic_store_n(&mph.done, i + 1, __ATOMIC_RELEASE); // the results of object i are visible to a reader that sees this
    }
}

/** End of mapDisp: snapshot the objects of the entries queued since n0e and hand the job to a worker. */
static void portMapJobDispatch(MapWork* wp, s32 n0e) {
    s32 count, i;
    u32 n0, n, c;
    if (!mphOn()) {
        return;
    }
    mphJoin(); // the previous frame's job (normally long done)
    count = wp->entries[0].count;
    if (count < 0 || count > 2) {
        mph.wp = NULL;
        return;
    }
    n0 = count > 0 && wp->entries[0].numJoints > 0 ? (u32)wp->entries[0].numJoints : 0;
    n = n0 + (count > 1 && wp->entries[1].numJoints > 0 ? (u32)wp->entries[1].numJoints : 0);
    if (n == 0 || !mphGrow(n)) {
        mph.wp = NULL;
        return;
    }
    mphGrowTex();
    mph.wp = wp;
    mph.n0 = n0;
    mph.n = n;
    mph.gen++;
    mph.nlist = 0;
    mph.npart = 0;
    mph.npool = 0;
    mph.needpart = 0;
    mph.ws = port_wide_scale();
    __atomic_store_n(&mph.done, 0, __ATOMIC_RELAXED);
    for (c = 0; c < CAMERA_MAX; c++) {
        CameraEntry* ce = camGetPtr((CameraId)c);
        mph.camok[c] = ce != NULL;
        if (ce != NULL) {
            memcpy(mph.view[c], ce->view, 48);
            mphProj(ce, mph.proj[c]);
        }
    }
    for (i = n0e; i < entry_n; i++) {
        const DispEntry* d = &pDispWork[i];
        if (d->callback == (DispCallback)mapDispMapObj || d->callback == (DispCallback)mapDispMapObj_off) {
            mphAdd(d->cameraId, (MapObject*)d->param, 0);
        } else if (d->callback == (DispCallback)mapDispMapGrp || d->callback == (DispCallback)mapDispMapGrp_off) {
            mphAdd(d->cameraId, (MapObject*)d->param, 1);
        }
    }
    mphst.batches++;
    mphst.objs += mph.nlist;
    if (mph.nlist != 0) {
        s_mph_job = s_mph_core == 2 ? plat_job_submit(mphJob, NULL) : plat_job_submit_w1(mphJob, NULL); // one handoff per frame
    }
}

/** A callback's slot when the job has passed the object and its matrix inputs equal the job's (bit for bit), else ~0. */
static inline u32 mphFind(CameraId cam, const MapObject* obj, const CameraEntry* camera) {
    const MapWork* wp = mapGetWork();
    const u32 s = mphSlot(wp, obj);
    if (s == ~0u || mph.sgen[s] != mph.gen || mph.scam[s] != (u8)cam) {
        return ~0u;
    }
    if (mph.sidx[s] >= __atomic_load_n(&mph.done, __ATOMIC_ACQUIRE)) {
        mphst.waits++; // not ready: computed inline (core 0 never stalls on the worker)
        return ~0u;
    }
    if (!(mph.sflag[s] & MPH_F_MTX)) {
        return ~0u;
    }
    if (!mphSame12(mph.sworld[s], (const f32*)obj->modelWorldMtx) || !mphSame12(mph.view[cam], (const f32*)camera->view)) {
        mphst.gfail++;
        return ~0u;
    }
    return s;
}

static __attribute__((noinline)) void mphVerifyMtx(u32 s, const MapObject* obj, const CameraEntry* camera) {
    Mtx m, n;
    PSMTXConcat((f32(*)[4])camera->view, (f32(*)[4])obj->modelWorldMtx, m);
    if (memcmp(m, mph.smtx[s], 48) != 0) {
        mphMismatch("mtx", s);
    }
    if (!(obj->flags & MAPOBJ_FLAG_DISPLAY_LIST) && (mph.sflag[s] & MPH_F_NRM)) {
        PSMTXInvXpose(m, n);
        if (memcmp(n, mph.snrm[s], 48) != 0) {
            mphMismatch("nrm", s);
        }
    }
}

/** The side-plane outcome from the batch (cull bits and the projection guard), or -1: compute it. */
static inline int mphOutside(u32 s, Mtx mtx, MapObject* obj) {
    f32 pr[7];
    int r;
    if (s == ~0u || !(mph.sflag[s] & MPH_F_CULL)) {
        return -1;
    }
    GXGetProjectionv(pr);
    if (memcmp(pr, mph.proj[mph.scam[s]], sizeof(pr)) != 0) {
        mphst.pfail++;
        return -1;
    }
    mphst.cull++;
    r = (mph.sout[s] & 0x0Fu) != 0;
    if (s_mph == 2 && r != ((nmapObjOutside(obj, mtx) & 0x0Fu) != 0)) {
        mphMismatch("cull", s);
    }
    return r;
}

void portMapJobFrame(u32 frame) {
    static u32 s_last;
    if (s_mph <= 0 || frame % 120 != 0 || mphst.batches == s_last) {
        return;
    }
    s_last = mphst.batches;
    PLOG_I("[MAPJOB] frame %lu: %lu batches, %lu objects, used: mtx %lu cull %lu tex %lu (inline %lu), not ready %lu, guard fail "
           "matrix %lu proj %lu, mismatches %lu (verify %s)",
           (unsigned long)frame, (unsigned long)mphst.batches, (unsigned long)mphst.objs, (unsigned long)mphst.mtx,
           (unsigned long)mphst.cull, (unsigned long)mphst.tex, (unsigned long)mphst.texinl, (unsigned long)mphst.waits,
           (unsigned long)mphst.gfail, (unsigned long)mphst.pfail, (unsigned long)mphst.mism, s_mph == 2 ? "on" : "off");
}

static void nmapCullCount(MapObject* obj, Mtx mtx, NmObj* no) {
    unsigned m;
    u32 parts = 0, bytes = 0, i;
    for (i = 0; i < (u32)obj->joints->partCount; i++) {
        if (no->parts[i].reason == GX_RET_R_NONE) {
            parts++;
            bytes += nmapMeshBytes(&no->parts[i].mesh);
        }
    }
    if (parts == 0) {
        return;
    }
    nmCs.objs++;
    nmCs.parts += parts;
    nmCs.bytes += bytes;
    m = nmapObjOutside(obj, mtx);
    if (m != 0) {
        nmCs.cobjs++;
        nmCs.cparts += parts;
        nmCs.cbytes += bytes;
        if (m & 0x0Fu) {
            nmCs.sobjs++;
            nmCs.sparts += parts;
            nmCs.sbytes += bytes;
        }
    }
}

/** mapDisp's end: the per-N-frames line. */
static void nmapCullFrame(void) {
    if (nmCullStat < 0) {
        nmCullStat = plat_debug() ? plat_switch_int("cullstat", 0) : 0;
    }
    if (nmCullStat > 0 && ++nmCs.frames >= (u32)nmCullStat) {
        u32 f = nmCs.frames;
        PLOG_I("cullstat map: per frame native objs %lu parts %lu listKB %lu | outside any plane objs %lu parts %lu KB %lu | "
               "outside a side plane objs %lu parts %lu KB %lu (wide x %d/1000) culled %lu parts total",
               (unsigned long)(nmCs.objs / f), (unsigned long)(nmCs.parts / f), (unsigned long)(nmCs.bytes / f / 1024),
               (unsigned long)(nmCs.cobjs / f), (unsigned long)(nmCs.cparts / f), (unsigned long)(nmCs.cbytes / f / 1024),
               (unsigned long)(nmCs.sobjs / f), (unsigned long)(nmCs.sparts / f), (unsigned long)(nmCs.sbytes / f / 1024),
               (int)(port_wide_scale() * 1000.0f), (unsigned long)nmGxCulledParts);
        memset(&nmCs, 0, sizeof(nmCs));
    }
}

/* Cold arms of nmapDrawParts, outlined (docs/PORT_3DS_ICACHE_CORE0.md, option A): verify mode (nmapcov debug) and the
 * rebake of a lit part whose key changed. The same code as the inline arms they replace; the hot loop keeps its bytes. */
static __attribute__((noinline, cold)) void nmapPartVerify(MapObject* obj, NmPart* p, MapFileMesh* mesh, MapMaterial* mat,
                                                           LightEntry** lights, s32 count, int i, u32 ctx) {
    // verify: the native state, then the GX path's from the same state (kept), compared; the mesh by GX
    gx_ret_vbegin();
    if (p->lit) {
        mapSetMaterialL(obj, mat, lights, count, TRUE);
        gx_ret_apply(p->mat);
        if (p->cbcand) {
            nmapReplayCallback(obj, p);
        }
    }
    gx_ret_apply(p->st);
    gx_ret_vmid();
    if (p->lit) {
        mapSetMaterialL(obj, mat, lights, count, FALSE);
        GXSetCullMode(culling[obj->joints->drawMode->cullMode]);
        mapSetPolygonVtxDesc(obj, mesh);
    } else {
        mapSetPolygonVtxDesc(obj, mesh);
        GXCallDisplayList(obj->displayList[i], obj->displayListSize[i]);
    }
    gx_ret_vend((u32)(obj - mapGetWork()->entries[obj->groupIndex].objects) << 4 | (u32)i);
    gx_ret_classes(&p->cls, ctx); // the native class path from the same state
    gx_ret_vclasses((u32)(obj - mapGetWork()->entries[obj->groupIndex].objects) << 4 | (u32)i);
    gx_ret_vmesh(&p->mesh);
    gx_ret_ctx_after(p->st, p->lit ? p->mat : NULL);
    gx_ret_count(GX_RET_R_VERIFY);
    MC_LAP(MC_VERIFY);
}

static __attribute__((noinline, cold)) void nmapPartRebake(MapObject* obj, NmPart* p, MapMaterial* mat, LightEntry** lights,
                                                           s32 count, u32 nk, const u32* key) {
    NmSlot* s = &nmSlot[(u32)(mapGetWork() - mapWork) * 2 + (u32)obj->groupIndex];
    NmBakeMat b = {obj, mat, lights, count};
    p->rebakes++;
    p->mat = gx_ret_bake_state(s->arena, nmapBakeMatFn, &b, GX_RET_EX_LIGHTS);
    if (p->cbcand && p->mat != NULL) {
        if (nmCbCap.valid && nmCbCap.fn == p->cbfn) {
            p->cbDrawMode = nmCbCap.drawMode;
            p->cbStage = nmCbCap.stage;
            p->cbCoord = nmCbCap.coord;
            p->cbMap = nmCbCap.map;
            p->cbInd = nmCbCap.ind;
            p->cbok = 1;
        } else {
            p->mat = NULL; // the bake did not run the callback it was built for
        }
    }
    p->nkey = (u8)nk;
    memcpy(p->key, key, nk * 4);
    if (p->mat == NULL) {
        p->reason = GX_RET_R_BAKE;
    }
    MC_LAP(MC_REBAKE);
}

/**
 * _mapDispMapObj's part loop under nmap: each part native or by its GX path (the same calls as the loop).
 * FALSE: nmap has no record for the object (the caller's loop draws it).
 */
static __attribute__((noinline)) BOOL nmapDrawParts(MapObject* obj, Mtx mtx, u32 ph) {
    NmObj* no = nmapObj(obj);
    BOOL dl = (obj->flags & MAPOBJ_FLAG_DISPLAY_LIST) != 0;
    int why = gx_ret_why_not();
    int i;
    MC_LAP(MC_LOOKUP);
    if (no == NULL || no->parts == NULL) {
        gx_ret_count(no != NULL ? (int)no->reason : GX_RET_R_KIND);
        return FALSE;
    }
    if (nmCullStat > 0 && why == GX_RET_R_NONE) {
        nmapCullCount(obj, mtx, no);
    }
    int outb = why == GX_RET_R_NONE ? mphOutside(ph, mtx, obj) : 0;
    if (outb < 0) {
        outb = (nmapObjOutside(obj, mtx) & 0x0Fu) != 0;
    }
    const BOOL outside = outb != 0;
    GPL(GPS_M_CULL); // gameprof sub-scope: nmapCullCount + nmapObjOutside
    if (outside) {
        // fully outside the left/right/bottom/top planes of the (widened) view volume: no pixel; a part that would run
        // native is skipped whole (its state calls, class step and mesh), the others take their GX path as before
        for (i = 0; i < obj->joints->partCount; i++) {
            if (no->parts[i].reason != GX_RET_R_NONE) {
                break;
            }
        }
        if (i == obj->joints->partCount) {
            nmGxCulledParts += (u32)i;
            gx_ret_count(GX_RET_R_NONE);
            return TRUE;
        }
    }
    for (i = 0; i < obj->joints->partCount; i++) {
        NmPart* p = &no->parts[i];
        MapFileMesh* mesh = obj->joints->parts[i].mesh;
        MapMaterial* mat = obj->joints->parts[i].material;
        LightEntry* lights[8];
        s32 count = 0;
        u32 key[NM_KEYW];
        u32 nk = 0;
        u32 ctx = 0;
        BOOL haveLights = FALSE;
        int r = why != GX_RET_R_NONE ? why : p->reason;
        mc_x[MCX_PARTS] += mc_act;
        if (r == GX_RET_R_NONE) {
            ctx = gx_ret_ctx(); // the state around the part, before its own calls
            MC_LAP(MC_CTX);
        }
        if (ph != ~0u && (mph.sflag[ph] & MPH_F_TEX) && mph.spcnt[ph] == (u16)obj->joints->partCount) {
            mapSetTextureMatrixP(mat, mph.pmask[mph.spart0[ph] + (u32)i], &mph.pool[mph.pbase[mph.spart0[ph] + (u32)i]]);
        } else {
            mapSetTextureMatrix(mat);
        }
        GPL(GPS_M_TEXMTX);
        mapSetMaterialLastStageBlend(obj->flags, obj->color, mat->blendColor);
        MC_LAP(MC_PSETUP); // (gameprof: the blend setter only)
        if (r == GX_RET_R_NONE && (obj->flags & NM_DYN_FLAGS) &&
            !(p->cbcand && !dl && (obj->flags & NM_DYN_FLAGS) == (obj->flags & MAPOBJ_FLAG_TEV_CALLBACK_MASK) &&
              nmapCurCallback(obj->flags) == p->cbfn)) {
            r = GX_RET_R_DYN; // set after the build (a highlight, a shadow, a tev callback): per-frame inputs, lit or display-list part
        }
        if (p->lit && r == GX_RET_R_NONE) {
            count = mapSetLight(obj, lights);
            haveLights = TRUE;
            nk = nmapKey(key, obj, mat, lights, count);
            if (p->mat == NULL || nk != p->nkey || memcmp(key, p->key, nk * 4) != 0) {
                r = p->rebakes < 4 ? GX_RET_R_KEY : GX_RET_R_CHURN;
            }
            MC_LAP(MC_LIGHTSEL);
        }
        if (__builtin_expect(r == GX_RET_R_NONE && gx_ret_mode == 2, 0)) {
            nmapPartVerify(obj, p, mesh, mat, lights, count, i, ctx);
        } else if (r == GX_RET_R_NONE) {
            if (p->lit) {
                mapSetMaterialL(obj, mat, lights, count, TRUE); // the light objects: the game's loop
                MC_LAP(MC_N_LIGHT);
                gx_ret_apply(p->mat);
                if (p->cbcand) {
                    nmapReplayCallback(obj, p);
                }
            }
            if (!p->lit && pl_on() > 0 && nmapPlDraw(obj, p, i, mesh)) {
                MC_LAP(MC_N_MESH); // plmap: the event carried the apply, classes, batch and after step
            } else {
                gx_ret_apply(p->st);
                MC_LAP(MC_N_APPLY);
                gx_ret_classes(&p->cls, ctx);
                MC_LAP(MC_N_CLASS);
                gx_ret_draw_mesh(&p->mesh);
                MC_LAP(MC_N_MESH);
                gx_ret_ctx_after(p->st, p->lit ? p->mat : NULL);
            }
            gx_ret_count(GX_RET_R_NONE);
            MC_LAP(MC_N_AFTER);
        } else if (port_abl_nmapgx && ((r == GX_RET_R_FORMAT && (port_abl_nmapgx & 1)) || (r == GX_RET_R_DYN && (port_abl_nmapgx & 2)))) {
            gx_ret_count(r); // ablate=nmapfmt/nmapdyn (Debug mode, measurement): the part is not drawn
        } else {
            if (dl) {
                mapSetPolygonVtxDesc(obj, mesh);
                GXCallDisplayList(obj->displayList[i], obj->displayListSize[i]);
                callPackedLists(mesh);
                MC_LAP(MC_GX_DL);
            } else {
                if (haveLights) { // mapSetLight ran once this frame already
                    mapSetMaterialL(obj, mat, lights, count, FALSE);
                } else {
                    mapSetMaterial(obj, mat);
                }
                mapSetPolygon(obj, mesh);
                MC_LAP(MC_GX_LIT);
                if (r == GX_RET_R_KEY) { // baked again with this frame's inputs, used from the next draw
                    nmapPartRebake(obj, p, mat, lights, count, nk, key);
                } else if (r == GX_RET_R_CHURN) {
                    p->reason = GX_RET_R_CHURN;
                }
            }
            gx_ret_count(r);
        }
    }
    return TRUE;
}
#endif
static void _mapDispMapObj(CameraId cam, MapObject* obj) {
    CameraEntry* camera;
    CameraEntry* cur;
    MapFileJoint* joint;
    f32 scale;
    s32 n;
    s32 mode;
    GXCullMode cull;
    f32 d;
    Mtx mtx;
    Mtx nrm;
    f32 proj[7];
    MapFileMesh* mesh;
    int i;
    MapWork* wp;
    int j;
    void* material;
#ifdef TARGET_PORT
    const int gps_o = port_gp_on > 0 ? port_gp_sub_begin(2) : 0; // gameprof sub-scopes: the MC_LAP points end the segments
    u32 ph = ~0u; // mapjob: the object's slot in the batch tables
    MC_LAP(MC_GLUE);
    mc_x[MCX_OBJ] += mc_act;
#endif
    camera = camGetPtr(cam);
    current_mp = obj;
    if (obj->flags & MAPOBJ_FLAG_IN_GROUP) {
        if (obj->flags & MAPOBJ_FLAG_DEPTH_BIAS) {
            n = 0;
            for (joint = obj->joints; joint->prev; joint = joint->prev) {
            }

            for (; joint != obj->joints; joint = joint->next) {
                n++;
            }

            scale = 0.01f * n;
            GXGetProjectionv(proj);
            d = 1.0f;
            d = (d * (camera->far + camera->near)) * (d + scale);
#ifdef TARGET_PORT
            {
                /* Temporary A/B (switch zfixk, 1..40, default 1 = the game's own bias): the PICA depth path has far
                 * less resolution than the GC's 24-bit Z, so the game's bias (6e-7 of NDC depth per joint index at
                 * near 1 / far 32768) can fall below one quantum and the decal flickers against its floor. K
                 * multiplies the bias; the order of the layers is the game's. */
                static int s_zk;
                if (s_zk == 0) {
                    s_zk = plat_switch_int("zfixk", 1);
                    if (s_zk < 1) s_zk = 1;
                    if (s_zk > 40) s_zk = 40;
                }
                proj[5] *= 1.0f + (f32)s_zk * ((scale * (((-2.0f) * camera->far) * camera->near)) / d);
            }
#else
            proj[5] *= 1.0f + ((scale * (((-2.0f) * camera->far) * camera->near)) / d);
#endif
            GXSetProjectionv(proj);
        }
        mode = obj->blendMode;
        if (obj->joints->partCount > 0) {
            if (mapObjIsTranslucent(obj->flags, obj->color, obj->joints->parts[0].material->blendColor)) {
                mode = 2;
            }
        }
        switch (mode) {
            case 0:
                GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, 7);
                GXSetZCompLoc((GXBool)1);
                GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
                GXSetZMode((GXBool)1, GX_LEQUAL, (GXBool)1);
                break;

            case 3:
                GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, 0);
                GXSetZCompLoc((GXBool)1);
                GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
                GXSetZMode((GXBool)0, GX_LEQUAL, (GXBool)0);
                break;

            case 1:
                GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, 0);
                GXSetZCompLoc((GXBool)0);
                GXSetAlphaCompare(GX_GEQUAL, 0x80, GX_AOP_OR, GX_NEVER, 0);
                GXSetZMode((GXBool)1, GX_LEQUAL, (GXBool)1);
                break;

            case 4:
                GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, 0);
                GXSetZCompLoc((GXBool)0);
                GXSetAlphaCompare(GX_GEQUAL, 0x80, GX_AOP_OR, GX_NEVER, 0);
                GXSetZMode((GXBool)0, GX_LEQUAL, (GXBool)0);
                break;

            case 2:

            case 5:

            default:
                GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, 0);
                GXSetZCompLoc((GXBool)1);
                GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
                GXSetZMode((GXBool)1, GX_LEQUAL, (GXBool)0);
                break;
        }
    }

#ifdef TARGET_PORT
    MC_LAP(MC_GROUPSET);
#endif
    if (cam == 1) {
        GXSetZCompLoc((GXBool)0);
    }

#ifdef TARGET_PORT
    if (mphOn() && (ph = mphFind(cam, obj, camera)) != ~0u) { // mapjob: the job's matrices (inputs equal bit for bit)
        memcpy(mtx, mph.smtx[ph], sizeof(Mtx));
        mphst.mtx++;
        if (s_mph == 2) {
            mphVerifyMtx(ph, obj, camera);
        }
    } else
#endif
    {
        PSMTXConcat(camera->view, obj->modelWorldMtx, mtx);
    }
    GXLoadPosMtxImm(mtx, 0);
    if (!(obj->flags & MAPOBJ_FLAG_DISPLAY_LIST)) {
#ifdef TARGET_PORT
        if (ph != ~0u && (mph.sflag[ph] & MPH_F_NRM)) {
            memcpy(nrm, mph.snrm[ph], sizeof(Mtx));
        } else
#endif
        {
            PSMTXInvXpose(mtx, nrm);
        }
        GXLoadNrmMtxImm(nrm, 0);
    }
    GXSetCurrentMtx(0);
#ifdef TARGET_PORT
    MC_LAP(MC_MTX);
    mc_x[MCX_MTXLOAD] += mc_act * ((obj->flags & MAPOBJ_FLAG_DISPLAY_LIST) ? 1 : 2);
#endif
    GXGetCullMode(&cull);
    if (cull != culling[obj->joints->drawMode->cullMode]) {
        GXSetCullMode(culling[obj->joints->drawMode->cullMode]);
    }
    mapSetObjFog(obj);
#ifdef TARGET_PORT
    MC_LAP(MC_CULLFOG);
#endif
    // a translucent-pass object is not drawn when it is hidden, unlit-only or fully transparent
    if (!(obj->flags & MAPOBJ_FLAG_IN_GROUP) ||
        (!(obj->flags & MAPOBJ_FLAG_DISABLE) && !((obj->flags & MAPOBJ_FLAG_HIDE) && !(obj->flags & MAPOBJ_FLAG_OFFSCREEN)) && !((obj->flags & MAPOBJ_FLAG_COLOR_ALPHA) && obj->color.a == 0))) {
#ifdef TARGET_PORT
        if (gx_ret_on() && nmapDrawParts(obj, mtx, ph)) {
            // nmap: every part drawn, native or by its GX path
        } else
#endif
        if (obj->flags & MAPOBJ_FLAG_DISPLAY_LIST) {
            for (i = 0; i < obj->joints->partCount; i++) {
                mesh = obj->joints->parts[i].mesh;
                material = obj->joints->parts[i].material;
                mapSetTextureMatrix(material);
                mapSetMaterialLastStageBlend(obj->flags, obj->color, ((MapMaterial*)material)->blendColor);
                mapSetPolygonVtxDesc(obj, mesh);
                GXCallDisplayList(obj->displayList[i], obj->displayListSize[i]);
                callPackedLists(mesh);
            }
#ifdef TARGET_PORT
            MC_LAP(MC_OLD);
#endif

        } else {
            for (i = 0; i < obj->joints->partCount; i++) {
                material = obj->joints->parts[i].material;
                mesh = obj->joints->parts[i].mesh;
                mapSetTextureMatrix(material);
                mapSetMaterialLastStageBlend(obj->flags, obj->color, ((MapMaterial*)material)->blendColor);
                mapSetMaterial(obj, material);
                mapSetPolygon(obj, mesh);
            }
#ifdef TARGET_PORT
            MC_LAP(MC_OLD);
#endif
        }
    }
    if (obj->flags & MAPOBJ_FLAG_DEPTH_BIAS) {
        GXSetProjection(camera->projection, camera->projType);
    }

    if (obj->flags & MAPOBJ_FLAG_TEV_CALLBACK_MASK) {
        GXSetTevDirect(GX_TEVSTAGE0);
        GXSetTevDirect(GX_TEVSTAGE1);
        GXSetTevDirect(GX_TEVSTAGE2);
        GXSetTevDirect(GX_TEVSTAGE3);
        GXSetTevDirect(GX_TEVSTAGE4);
        GXSetNumIndStages(0);
    }
#ifdef TARGET_PORT
    MC_LAP(MC_TAIL);
    if (gps_o) {
        port_gp_sub_end();
    }
#endif
}

/** Draws a group: the object, its children, and for group members (flag 0x20) the later siblings. */
static void _mapDispMapGrp(CameraId cam, MapObject* obj) {
    _mapDispMapObj(cam, obj);
    if (obj->child) {
        _mapDispMapGrp(cam, obj->child);
    }
    if ((obj->flags & MAPOBJ_FLAG_IN_GROUP) && obj->next) {
        _mapDispMapGrp(cam, obj->next);
    }
}

/** dispdrv callback that draws a single map object (queued by mapDisp). */
static void mapDispMapObj(CameraId cam, MapObject* obj) {
#ifdef TARGET_PORT
    if (port_abl_cbm & ABLCB_MAP) {
        return; // ablate=cb_*: callback left out (Debug mode, measurement)
    }
#endif
#ifdef TARGET_PORT
    mc_begin();
#endif
    _mapDispMapObj(cam, obj);
#ifdef TARGET_PORT
    mc_end();
#endif
}

/** dispdrv callback that draws a group map object and its members (queued by mapDisp). */
static void mapDispMapGrp(CameraId cam, MapObject* obj) {
#ifdef TARGET_PORT
    if (port_abl_cbm & ABLCB_MAP) {
        return; // ablate=cb_*: callback left out (Debug mode, measurement)
    }
#endif
#ifdef TARGET_PORT
    mc_begin();
#endif
    _mapDispMapGrp(cam, obj);
#ifdef TARGET_PORT
    mc_end();
#endif
}

/**
 * dispdrv callback for an object drawn into its offscreen buffer:
 * draws it and adds the screen rectangle it covered to that offscreen entry.
 */
static void mapDispMapObj_off(CameraId cam, MapObject* obj) {
    u16 left, top, right, bottom;

#ifdef TARGET_PORT
    mc_begin();
#endif
    sysWaitDrawSync();
    GXClearBoundingBox();
#ifdef TARGET_PORT
    MC_LAP(MC_SYNC);
#endif
    _mapDispMapObj(cam, obj);
    sysWaitDrawSync();
    GXReadBoundingBox(&left, &top, &right, &bottom);
    offscreenAddBoundingBox(obj->offscreenId, left, top, right, bottom);
#ifdef TARGET_PORT
    MC_LAP(MC_SYNC);
    mc_end();
#endif
}

/** As mapDispMapObj_off for a whole group. */
static void mapDispMapGrp_off(CameraId cam, MapObject* obj) {
    u16 left, top, right, bottom;

#ifdef TARGET_PORT
    mc_begin();
#endif
    sysWaitDrawSync();
    GXClearBoundingBox();
#ifdef TARGET_PORT
    MC_LAP(MC_SYNC);
#endif
    _mapDispMapGrp(cam, obj);
    sysWaitDrawSync();
    GXReadBoundingBox(&left, &top, &right, &bottom);
    offscreenAddBoundingBox(obj->offscreenId, left, top, right, bottom);
#ifdef TARGET_PORT
    MC_LAP(MC_SYNC);
    mc_end();
#endif
}

/**
 * Draws every map object with flag 0x400000 straight away, without bounding-box culling.
 * Named after the flipping floor panels (evt_mobj_kururing_floor flags the map group under a panel),
 * whose kururing_capture renders that floor from above into the panel's texture;
 * the sac_deka action command uses it the same way to photograph the stage floor.
 */
void test_kururing_mapdisp(CameraId cam) {
    MapWork* wp = &mapWork[activeGroup];
    MapEntry* entry = wp->entries;
    u32 flags;
    int j;
    int i;
    MapObject* obj;

    for (i = 0; i < wp->entries[0].count; entry++, i++) {
        obj = entry->objects;
        for (j = 0; j < entry->numJoints; j++, obj++) {
            flags = obj->flags;
            if (flags & MAPOBJ_FLAG_KURURING_PASS) {
                obj->flags = flags & ~MAPOBJ_FLAG_BBOX_CULL;
                _mapDispMapObj(cam, obj);
                obj->flags = flags;
            }
        }
    }
}

/**
 * Draws the object's meshes in flat black with no material, lighting or texture,
 * for measuring its screen rectangle.
 */
static void _mapDispMapObj_NoMaterial(CameraId cam, MapObject* obj) {
    Mtx mtx;
    Mtx nrm;
    int i;

    PSMTXConcat(camGetPtr(cam)->view, obj->modelWorldMtx, mtx);
    GXLoadPosMtxImm(mtx, 0);
    PSMTXInvXpose(mtx, nrm);
    GXLoadNrmMtxImm(nrm, 0);
    GXSetCurrentMtx(0);
    GXSetCullMode(GX_CULL_ALL);
    GXSetNumChans(1);
    GXSetChanMatColor(GX_COLOR0A0, (GXColor){0, 0, 0, 0});
    GXSetChanCtrl(GX_COLOR0A0, GX_FALSE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
    GXSetNumTexGens(0);
    GXSetNumTevStages(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    for (i = 0; i < obj->joints->partCount; i++) {
        mapSetPolygon(obj, obj->joints->parts[i].mesh);
    }
}

/** _mapDispMapObj_NoMaterial over a group: the object, its children and, for group members, the later siblings. */
static void _mapDispMapGrp_NoMaterial(CameraId cam, MapObject* obj) {
    _mapDispMapObj_NoMaterial(cam, obj);
    if (obj->child) {
        _mapDispMapGrp_NoMaterial(cam, obj->child);
    }
    if ((obj->flags & MAPOBJ_FLAG_IN_GROUP) && obj->next) {
        _mapDispMapGrp_NoMaterial(cam, obj->next);
    }
}

/**
 * dispdrv callback for objects with flag 0x20000000:
 * draws the object untextured and stores the screen rectangle the GPU reports in obj->screenRect.
 */
static void mapDispMapObj_bbox(CameraId cam, MapObject* obj) {
    sysWaitDrawSync();
    GXClearBoundingBox();
    _mapDispMapObj_NoMaterial(cam, obj);
    sysWaitDrawSync();
    GXReadBoundingBox(&obj->screenRect[0], &obj->screenRect[1], &obj->screenRect[2], &obj->screenRect[3]);
}

/** As mapDispMapObj_bbox for a whole group. */
static void mapDispMapGrp_bbox(CameraId cam, MapObject* obj) {
    sysWaitDrawSync();
    GXClearBoundingBox();
    _mapDispMapGrp_NoMaterial(cam, obj);
    sysWaitDrawSync();
    GXReadBoundingBox(&obj->screenRect[0], &obj->screenRect[1], &obj->screenRect[2], &obj->screenRect[3]);
}

/**
 * Lookup tables of the map drawing: a map part's cull mode, texture matrix and light slots by index, its
 * texture wrap modes, and the GX texture and palette formats for the map file's codes (these two unused).
 */
const GXCullMode culling[4] = {GX_CULL_FRONT, GX_CULL_BACK, GX_CULL_ALL, GX_CULL_NONE};
const GXTexMtx texmtx_tbl[10] = {GX_TEXMTX0, GX_TEXMTX1, GX_TEXMTX2, GX_TEXMTX3, GX_TEXMTX4, GX_TEXMTX5, GX_TEXMTX6, GX_TEXMTX7, GX_TEXMTX8, GX_TEXMTX9};
const s32 texfmt_tbl[11] = {4, 5, 6, 14, 0, 1, 2, 3, 8, 9, 10};
const s32 texwrap_tbl[3] = {GX_CLAMP, GX_REPEAT, GX_MIRROR};
const s32 palfmt_tbl[2] = {1, 2};
const GXLightID lightid_tbl[8] = {GX_LIGHT0, GX_LIGHT1, GX_LIGHT2, GX_LIGHT3, GX_LIGHT4, GX_LIGHT5, GX_LIGHT6, GX_LIGHT7};
/** TRUE when the projected point v lies inside the view volume; unused, mapDisp uses the MAP_CLIP_IN macro. */
static inline BOOL mapClipTest(Vec* v) {
    if (v->z > -1.0f && v->z < 0.0f && v->x >= -1.0f && v->x <= 1.0f && v->y >= -1.0f && v->y <= 1.0f) {
        return TRUE;
    }
    return FALSE;
}

#ifdef TARGET_PORT
// Wide resolution modes (port3ds/widescreen.h): the bbox test only decides what is drawn, so it accepts the wider
// x range of the picture (mapWideClipX = 800 / 608 there, 1 in the 4:3 modes).
static f32 mapWideClipX = 1.0f;
#define MAP_CLIP_IN(v) \
    ((v).z > -1.0f && (v).z < 0.0f && (v).x >= -mapWideClipX && (v).x <= mapWideClipX && (v).y >= -1.0f && (v).y <= 1.0f)
#else
#define MAP_CLIP_IN(v) ((v).z > -1.0f && (v).z < 0.0f && (v).x >= -1.0f && (v).x <= 1.0f && (v).y >= -1.0f && (v).y <= 1.0f)
#endif

#ifdef TARGET_PORT
// mapdispjob (port3ds/include/port3ds/gamepar.h): mapDisp in three phases. A: the matrices of every entry
// (serial, mapReCalcMatrix as the loop calls it). P: each object's outcome, in parallel (plat_job_pfor_dyn):
// pure reads of the object, its joint, its entry and the camera, the loop body's tests and float maths in
// the same order. B: the outcomes in object order (serial): the screen rectangle clears and the dispEntry
// calls, so the dispEntry order (fsort's tie-breaks) is the loop's. A job calls no GX, heap, rand or OS.
// Hardware fit: an outcome is 8 bytes, written sequentially per chunk (a chunk is a run of objects).

#define MDO_CLEAR 0x1 // screenRect cleared (flag BBOX, past the first three tests)
#define MDO_BBOX 0x2  // dispEntry of the _bbox callback
#define MDO_OFF 0x4   // dispEntry of the _off callback
#define MDO_MAIN 0x8  // dispEntry on the object's camera

// One object with something to do (what != 0). Phase P writes only these, packed at the front of the
// object's chunk; phase B walks only these (a culled object costs P its tests and nothing in B).
typedef struct {
    u16 k;   // object index (entry 0, then entry 1)
    u8 what; // MDO_*
    u8 mode; // render mode of the OFF and MAIN entries
    f32 z;   // their order
} PortMapDispOut;

#define MDJ_MAX_CHUNKS 64 // plat_job_pfor_dyn's limit

typedef struct {
    MapWork* wp;
    CameraEntry* camera;
    u32 n0;    // objects of entry 0
    u32 shift; // chunk size 2^shift, as plat_job_pfor_dyn picks it
    PortMapDispOut* out[2]; // normal and alternate (a chunk the caller took over from a worker)
    u16* cnt[2];            // per chunk: entries written at out[c << shift]
} PortMapDispArg;

static int s_mdj = -1; // mapdispjob: 0 off, 1 on, 2 on + compare with the loop
static int s_mdj_grain;
static PortMapDispOut* s_mdj_out[2];
static u16 s_mdj_cnt[2][MDJ_MAX_CHUNKS];
static u16 (*s_mdj_rect)[2][4]; // mapdispjob=2: screen rectangles before and after phase B
static DispEntry* s_mdj_ents;   // mapdispjob=2: phase B's dispEntry records
static u32 s_mdj_cap, s_mdj_ent_cap, s_mdj_ents_n;
static struct {
    u32 calls, objects, listed, entries, takeovers, compared, mismatches, serial;
} s_mdj_stats;
static u32 s_mdj_logged;

// The loop body's tests and float maths in the same order. Returns what (0: nothing to do); *mode_out and
// *zo only when MDO_OFF or MDO_MAIN is set.
static u32 portMapDispObj(const MapEntry* entry, const MapObject* obj, const CameraEntry* camera, u32* mode_out, f32* zo) {
    Mtx mtx;
    Vec v;
    Vec center;
    f32 z;
    s32 mode;
    const MapFileJoint* joint;
    BOOL clipped;
    u32 what = 0;
    const u32 flags = obj->flags;

    if (flags & MAPOBJ_FLAG_DISABLE)
        return 0;
    if ((flags & MAPOBJ_FLAG_HIDE) && !(flags & MAPOBJ_FLAG_OFFSCREEN))
        return 0;
    if ((flags & MAPOBJ_FLAG_COLOR_ALPHA) && obj->color.a == 0)
        return 0;
    if (flags & MAPOBJ_FLAG_BBOX) {
        what = MDO_CLEAR;
    }
    if (flags & MAPOBJ_FLAG_IN_GROUP)
        return what;
    if (!(flags & MAPOBJ_FLAG_GROUP) && obj->joints->partCount < 1)
        return what;
    if (!(flags & MAPOBJ_FLAG_NO_BLEND) && (entry->flags & MAPENT_FLAG_BLEND) && entry->blend.a == 0)
        return what;
    if (!(flags & MAPOBJ_FLAG_NO_BLEND2) && (entry->flags & MAPENT_FLAG_BLEND2) && entry->blend2.a == 0)
        return what;
    PSMTXConcat(camera->view, obj->modelWorldMtx, mtx);
    if ((flags & MAPOBJ_FLAG_BBOX_CULL) && !mapClipOffFlag) {
        joint = obj->joints;
        clipped = FALSE;
        v.x = joint->bboxMax.x;
        v.y = joint->bboxMax.y;
        v.z = joint->bboxMax.z;
        PSMTXMultVec(mtx, &v, &v);
        PSMTX44MultVec(camera->projection, &v, &v);
        if (MAP_CLIP_IN(v))
            goto vis;
        v.x = joint->bboxMin.x;
        v.y = joint->bboxMin.y;
        v.z = joint->bboxMin.z;
        PSMTXMultVec(mtx, &v, &v);
        PSMTX44MultVec(camera->projection, &v, &v);
        if (MAP_CLIP_IN(v))
            goto vis;
        v.x = joint->bboxMin.x;
        v.y = joint->bboxMax.y;
        v.z = joint->bboxMax.z;
        PSMTXMultVec(mtx, &v, &v);
        PSMTX44MultVec(camera->projection, &v, &v);
        if (MAP_CLIP_IN(v))
            goto vis;
        v.x = joint->bboxMax.x;
        v.y = joint->bboxMin.y;
        v.z = joint->bboxMax.z;
        PSMTXMultVec(mtx, &v, &v);
        PSMTX44MultVec(camera->projection, &v, &v);
        if (MAP_CLIP_IN(v))
            goto vis;
        v.x = joint->bboxMax.x;
        v.y = joint->bboxMax.y;
        v.z = joint->bboxMin.z;
        // BUG (kept, as in mapDisp): this corner is transformed twice
        PSMTXMultVec(mtx, &v, &v);
        PSMTXMultVec(mtx, &v, &v);
        PSMTX44MultVec(camera->projection, &v, &v);
        if (MAP_CLIP_IN(v))
            goto vis;
        v.x = joint->bboxMin.x;
        v.y = joint->bboxMin.y;
        v.z = joint->bboxMax.z;
        PSMTXMultVec(mtx, &v, &v);
        PSMTX44MultVec(camera->projection, &v, &v);
        if (MAP_CLIP_IN(v))
            goto vis;
        v.x = joint->bboxMax.x;
        v.y = joint->bboxMin.y;
        v.z = joint->bboxMin.z;
        PSMTXMultVec(mtx, &v, &v);
        PSMTX44MultVec(camera->projection, &v, &v);
        if (MAP_CLIP_IN(v))
            goto vis;
        v.x = joint->bboxMin.x;
        v.y = joint->bboxMax.y;
        v.z = joint->bboxMin.z;
        PSMTXMultVec(mtx, &v, &v);
        PSMTX44MultVec(camera->projection, &v, &v);
        if (MAP_CLIP_IN(v))
            goto vis;
        clipped = TRUE;
    vis:
        if (clipped)
            return what;
    }
    PSMTXMultVec(mtx, &obj->center, &center);
    PSMTX44MultVec(camera->projection, &center, &center);
    z = 5000.0f * center.z + 5000.0f;
    if (z < 0.0f) {
        z = 0.0f;
    } else if (z > 10000.0f) {
        z = 10000.0f;
    }
    z *= -1.0f;
    mode = obj->blendMode;
    if (obj->joints->partCount > 0) {
        if (mapObjIsTranslucent(obj->flags, obj->color, obj->joints->parts[0].material->blendColor)) {
            mode = 2;
        }
    }
    if (flags & MAPOBJ_FLAG_BBOX) {
        what |= MDO_BBOX;
    }
    if (flags & MAPOBJ_FLAG_OFFSCREEN) {
        what |= MDO_OFF;
    }
    if (!(flags & MAPOBJ_FLAG_HIDE)) {
        what |= MDO_MAIN;
    }
    *mode_out = (u32)mode;
    *zo = z;
    return what;
}

// Objects [k, end) of one entry (base: the entry's first global index), listed from o on; returns the new end.
static PortMapDispOut* portMapDispRun(const MapEntry* e, u32 base, u32 k, u32 end, const CameraEntry* camera, PortMapDispOut* o) {
    const MapObject* obj = &e->objects[k - base];
    for (; k < end; k++, obj++) {
        u32 mode = 0;
        f32 z = 0.0f;
        u32 what = portMapDispObj(e, obj, camera, &mode, &z);
        if (what != 0) {
            o->k = (u16)k;
            o->what = (u8)what;
            o->mode = (u8)mode;
            o->z = z;
            o++;
        }
    }
    return o;
}

// Items [begin, end), chunk by chunk (one call can hold several chunks: jobs=0 and a one-chunk loop run the
// whole range in one call): each chunk's list is packed from its own first slot, its length in cnt[alt].
static void portMapDispRange(void* p, u32 begin, u32 end, int alt) {
    const PortMapDispArg* a = p;
    const MapEntry* e0 = &a->wp->entries[0];
    const MapEntry* e1 = &a->wp->entries[1];
    const u32 size = 1u << a->shift;
    while (begin < end) {
        u32 cend = (begin & ~(size - 1)) + size;
        if (cend > end) {
            cend = end;
        }
        PortMapDispOut* first = &a->out[alt][begin];
        PortMapDispOut* o = first;
        if (begin < a->n0) {
            o = portMapDispRun(e0, 0, begin, cend < a->n0 ? cend : a->n0, a->camera, o);
        }
        if (cend > a->n0) {
            o = portMapDispRun(e1, a->n0, begin > a->n0 ? begin : a->n0, cend, a->camera, o);
        }
        a->cnt[alt][begin >> a->shift] = (u16)(o - first);
        begin = cend;
    }
}

static int portMapDispGrow(u32 n) {
    if (n <= s_mdj_cap) {
        return 1;
    }
    plat_job_pfor_quiesce(); // no worker may still write the old buffers
    u32 cap = s_mdj_cap ? s_mdj_cap : 1024;
    while (cap < n) {
        cap <<= 1;
    }
    for (int i = 0; i < 2; i++) {
        PortMapDispOut* p = realloc(s_mdj_out[i], cap * sizeof(PortMapDispOut));
        if (p == NULL) {
            return 0;
        }
        s_mdj_out[i] = p;
    }
    if (s_mdj == 2) {
        void* r = realloc(s_mdj_rect, cap * sizeof(*s_mdj_rect));
        if (r == NULL) {
            return 0;
        }
        s_mdj_rect = r;
    }
    s_mdj_cap = cap;
    return 1;
}

static inline MapObject* portMapDispObjAt(MapWork* wp, u32 n0, u32 k) {
    return k < n0 ? &wp->entries[0].objects[k] : &wp->entries[1].objects[k - n0];
}

// Phases A, P and B. Returns 1 when mapDisp is done; 0 when the loop must run (off, too many objects, or
// mapdispjob=2: then the loop's output is compared with phase B's in portMapDispCompare).
static int portMapDispJob(MapWork* wp, CameraEntry* camera, s32* n_before, u32* n_objects) {
    if (s_mdj < 0) {
        s_mdj = plat_switch_int("mapdispjob", 0);
        s_mdj_grain = plat_switch_int("mapdispgrain", 32);
        if (s_mdj_grain < 1) {
            s_mdj_grain = 1;
        }
        if (s_mdj != 0) {
            PLOG_I("mapdispjob=%d: mapDisp outcomes in parallel, chunks of at least %d objects%s", s_mdj, s_mdj_grain,
                   s_mdj == 2 ? ", compared with the loop" : "");
        }
    }
    if (s_mdj <= 0) {
        return 0;
    }
    s32 count = wp->entries[0].count;
    if (count < 0 || count > 2) {
        return 0;
    }
    u32 n0 = count > 0 && wp->entries[0].numJoints > 0 ? (u32)wp->entries[0].numJoints : 0;
    u32 n = n0 + (count > 1 && wp->entries[1].numJoints > 0 ? (u32)wp->entries[1].numJoints : 0);
    if (n > 0xFFFFu || !portMapDispGrow(n)) { // the list holds 16-bit indexes
        s_mdj_stats.serial++;
        return 0;
    }
    // A: the matrices, as the loop computes them (each entry's tree is its own; nothing in P or B reads
    // another entry's matrices before the loop would have computed them)
    {
        MapEntry* entry = wp->entries;
        Mtx scale;
        for (s32 i = 0; i < count; entry++, i++) {
            if (entry->rootMapObj != NULL) {
                PSMTXScale(scale, 10.0f, 10.0f, 10.0f);
                MAP_RECALC_ROOT(entry->rootMapObj, scale);
            }
        }
    }
    // P: the listed objects. The chunk size is plat_job_pfor_dyn's (the smallest 2^k >= grain with at most
    // 64 chunks), computed here for the range function and checked against the shift it returns.
    u32 shift = 0;
    while ((1u << shift) < (u32)s_mdj_grain && shift < 31) {
        shift++;
    }
    while (shift < 31 && ((n + (1u << shift) - 1) >> shift) > MDJ_MAX_CHUNKS) {
        shift++;
    }
    // static, not on the stack: a worker that lost a chunk to the caller may still read it after we return
    // (until the next batch, which waits for it: quiesce first, then refill)
    static PortMapDispArg arg;
    plat_job_pfor_quiesce();
    arg.wp = wp;
    arg.camera = camera;
    arg.n0 = n0;
    arg.shift = shift;
    arg.out[0] = s_mdj_out[0];
    arg.out[1] = s_mdj_out[1];
    arg.cnt[0] = s_mdj_cnt[0];
    arg.cnt[1] = s_mdj_cnt[1];
    u32 shift_used = shift;
    u64 alt = plat_job_pfor_dyn(portMapDispRange, &arg, n, (u32)s_mdj_grain, &shift_used);
    if (shift_used != shift) {
        plat_fatal("mapdispjob: chunk shift %lu, expected %lu", (unsigned long)shift_used, (unsigned long)shift);
    }
    // B: the listed objects in object order
    s32 nb = entry_n;
    if (s_mdj == 2) {
        for (u32 k = 0; k < n; k++) {
            memcpy(s_mdj_rect[k][0], portMapDispObjAt(wp, n0, k)->screenRect, sizeof(s_mdj_rect[k][0]));
        }
    }
    u32 listed = 0;
    const u32 nchunks = n != 0 ? ((n - 1) >> shift) + 1 : 0;
    for (u32 c = 0; c < nchunks; c++) {
        const u32 b = (u32)(alt >> c) & 1;
        const PortMapDispOut* o = &s_mdj_out[b][c << shift];
        const PortMapDispOut* oe = o + s_mdj_cnt[b][c];
        listed += s_mdj_cnt[b][c];
        for (; o < oe; o++) {
            MapObject* obj = portMapDispObjAt(wp, n0, o->k);
            const u32 what = o->what;
            if (what & MDO_CLEAR) {
                obj->screenRect[2] = 0;
                obj->screenRect[3] = 0;
                obj->screenRect[0] = 0;
                obj->screenRect[1] = 0;
            }
            if (what & MDO_BBOX) {
                dispEntry((CameraId)1, 5000.0f, 3, (DispCallback)(!(obj->flags & MAPOBJ_FLAG_GROUP) ? mapDispMapObj_bbox : mapDispMapGrp_bbox), obj);
            }
            if (what & MDO_OFF) {
                dispEntry((CameraId)1, o->z, o->mode, (DispCallback)(!(obj->flags & MAPOBJ_FLAG_GROUP) ? mapDispMapObj_off : mapDispMapGrp_off), obj);
            }
            if (what & MDO_MAIN) {
                dispEntry(obj->cameraId, o->z, o->mode, (DispCallback)(!(obj->flags & MAPOBJ_FLAG_GROUP) ? mapDispMapObj : mapDispMapGrp), obj);
            }
        }
    }
    s_mdj_stats.calls++;
    s_mdj_stats.objects += n;
    s_mdj_stats.listed += listed;
    s_mdj_stats.entries += (u32)(entry_n - nb);
    for (u64 m = alt; m != 0; m &= m - 1) {
        s_mdj_stats.takeovers++;
    }
    if (s_mdj != 2) {
        return 1;
    }
    // mapdispjob=2: keep phase B's records and rectangles, undo them, let the loop run
    u32 ne = (u32)(entry_n - nb);
    if (ne > s_mdj_ent_cap) {
        DispEntry* p = realloc(s_mdj_ents, ne * sizeof(DispEntry));
        if (p == NULL) {
            return 1; // keep phase B's result, nothing compared
        }
        s_mdj_ents = p;
        s_mdj_ent_cap = ne;
    }
    memcpy(s_mdj_ents, &pDispWork[nb], ne * sizeof(DispEntry));
    s_mdj_ents_n = ne;
    for (u32 k = 0; k < n; k++) {
        MapObject* obj = portMapDispObjAt(wp, n0, k);
        memcpy(s_mdj_rect[k][1], obj->screenRect, sizeof(s_mdj_rect[k][1]));
        memcpy(obj->screenRect, s_mdj_rect[k][0], sizeof(obj->screenRect));
    }
    entry_n = nb;
    *n_before = nb;
    *n_objects = n;
    return 0;
}

static void portMapDispMismatch(const char* what, u32 k) {
    s_mdj_stats.mismatches++;
    if (s_mdj_logged < 20) {
        s_mdj_logged++;
        PLOG_W("[MAPDISPJOB] mismatch: %s at %lu", what, (unsigned long)k);
    }
}

// mapdispjob=2, after the loop: its records and rectangles against phase B's.
static void portMapDispCompare(MapWork* wp, s32 nb, u32 n) {
    u32 n0 = wp->entries[0].count > 0 && wp->entries[0].numJoints > 0 ? (u32)wp->entries[0].numJoints : 0;
    u32 ne = (u32)(entry_n - nb);
    const DispEntry* loop = &pDispWork[nb];
    s_mdj_stats.compared++;
    for (u32 k = 0; k < n; k++) {
        MapObject* obj = portMapDispObjAt(wp, n0, k);
        if (memcmp(s_mdj_rect[k][1], obj->screenRect, sizeof(obj->screenRect)) != 0) {
            portMapDispMismatch("screen rectangle of object", k);
        }
    }
    if (s_mdj_ents_n != ne) {
        portMapDispMismatch("dispEntry count, loop", ne);
    }
    for (u32 i = 0; i < ne && i < s_mdj_ents_n; i++) {
        const DispEntry* a = &s_mdj_ents[i];
        const DispEntry* b = &loop[i];
        if (a->cameraId != b->cameraId || a->renderMode != b->renderMode || a->callback != b->callback || a->param != b->param ||
            memcmp(&a->order, &b->order, sizeof(f32)) != 0) {
            portMapDispMismatch("dispEntry record", i);
            break;
        }
    }
}

void portMapDispJobFrame(u32 frame) {
    static u32 s_last;
    if (s_mdj <= 0 || frame % 120 != 0 || s_mdj_stats.calls == s_last) {
        return;
    }
    s_last = s_mdj_stats.calls;
    PLOG_I("[MAPDISPJOB] frame %lu: %lu calls, %lu objects, %lu listed, %lu dispEntry, %lu chunks taken over, %lu serial; "
           "compared %lu, mismatches %lu",
           (unsigned long)frame, (unsigned long)s_mdj_stats.calls, (unsigned long)s_mdj_stats.objects,
           (unsigned long)s_mdj_stats.listed, (unsigned long)s_mdj_stats.entries, (unsigned long)s_mdj_stats.takeovers, (unsigned long)s_mdj_stats.serial,
           (unsigned long)s_mdj_stats.compared, (unsigned long)s_mdj_stats.mismatches);
}
#endif

/**
 * Per-frame map draw from mariost: recalculates the object matrices, skips hidden, empty,
 * group-member and fully transparent objects and those whose bounding box is out of view,
 * and queues each remaining object with dispdrv on its camera, sorted by projected depth,
 * plus its offscreen and screen-rectangle passes. Does nothing after N_mapDispOff.
 */
void mapDisp(void) {
    MapWork* wp = &mapWork[activeGroup];
    CameraEntry* camera = camGetPtr(CAMERA_3D);
    MapEntry* entry;
    MapObject* obj;
    int j, i;
    Mtx scale;
    Mtx mtx;
    Vec v;
    Vec center;
    f32 z;
    s32 mode;
    MapFileJoint* joint;
    BOOL clipped;

#if VERSION >= VERSION_JP
    if (disableMapDraw) {
        return;
    }
#endif
#ifdef TARGET_PORT
    s32 port_n0 = entry_n;
    u64 port_t0 = port_gamecnt_on() ? plat_ticks() : 0;
    u64 port_mc0 = mc_on ? plat_ticks() : 0; // mapcost: the queue + cull pass
    s32 port_verify_n = -1; // mapdispjob=2: where phase B's records began
    u32 port_verify_objs = 0;
    mapWideClipX = port_wide_scale(); // fixed at boot; before the jobs read it
    if (portMapDispJob(wp, camera, &port_verify_n, &port_verify_objs)) {
        goto port_done; // mapdispjob: done in phases
    }
#endif
    entry = wp->entries;
    for (i = 0; i < wp->entries[0].count; entry++, i++) {
        if (entry->rootMapObj != NULL) {
            PSMTXScale(scale, 10.0f, 10.0f, 10.0f);
            MAP_RECALC_ROOT(entry->rootMapObj, scale);
        }
        obj = entry->objects;
        for (j = 0; j < entry->numJoints; j++, obj++) {
            if (obj->flags & MAPOBJ_FLAG_DISABLE)
                continue;
            if ((obj->flags & MAPOBJ_FLAG_HIDE) && !(obj->flags & MAPOBJ_FLAG_OFFSCREEN))
                continue;
            if ((obj->flags & MAPOBJ_FLAG_COLOR_ALPHA) && obj->color.a == 0)
                continue;
            if (obj->flags & MAPOBJ_FLAG_BBOX) {
                obj->screenRect[2] = 0;
                obj->screenRect[3] = 0;
                obj->screenRect[0] = 0;
                obj->screenRect[1] = 0;
            }
            if (obj->flags & MAPOBJ_FLAG_IN_GROUP)
                continue;
            if (!(obj->flags & MAPOBJ_FLAG_GROUP) && obj->joints->partCount < 1)
                continue;
            if (!(obj->flags & MAPOBJ_FLAG_NO_BLEND) && (entry->flags & MAPENT_FLAG_BLEND) && entry->blend.a == 0)
                continue;
            if (!(obj->flags & MAPOBJ_FLAG_NO_BLEND2) && (entry->flags & MAPENT_FLAG_BLEND2) && entry->blend2.a == 0)
                continue;
            PSMTXConcat(camera->view, obj->modelWorldMtx, mtx);
            if ((obj->flags & MAPOBJ_FLAG_BBOX_CULL) && !mapClipOffFlag) {
                joint = obj->joints;
                clipped = FALSE;
                // the eight bounding-box corners, unrolled: the first one inside the view skips to `vis`
                v.x = joint->bboxMax.x;
                v.y = joint->bboxMax.y;
                v.z = joint->bboxMax.z;
                PSMTXMultVec(mtx, &v, &v);
                PSMTX44MultVec(camera->projection, &v, &v);
                if (MAP_CLIP_IN(v))
                    goto vis;
                v.x = joint->bboxMin.x;
                v.y = joint->bboxMin.y;
                v.z = joint->bboxMin.z;
                PSMTXMultVec(mtx, &v, &v);
                PSMTX44MultVec(camera->projection, &v, &v);
                if (MAP_CLIP_IN(v))
                    goto vis;
                v.x = joint->bboxMin.x;
                v.y = joint->bboxMax.y;
                v.z = joint->bboxMax.z;
                PSMTXMultVec(mtx, &v, &v);
                PSMTX44MultVec(camera->projection, &v, &v);
                if (MAP_CLIP_IN(v))
                    goto vis;
                v.x = joint->bboxMax.x;
                v.y = joint->bboxMin.y;
                v.z = joint->bboxMax.z;
                PSMTXMultVec(mtx, &v, &v);
                PSMTX44MultVec(camera->projection, &v, &v);
                if (MAP_CLIP_IN(v))
                    goto vis;
                v.x = joint->bboxMax.x;
                v.y = joint->bboxMax.y;
                v.z = joint->bboxMin.z;
                // BUG: this corner is transformed twice, so its clip test uses a wrong point
                PSMTXMultVec(mtx, &v, &v);
                PSMTXMultVec(mtx, &v, &v);
                PSMTX44MultVec(camera->projection, &v, &v);
                if (MAP_CLIP_IN(v))
                    goto vis;
                v.x = joint->bboxMin.x;
                v.y = joint->bboxMin.y;
                v.z = joint->bboxMax.z;
                PSMTXMultVec(mtx, &v, &v);
                PSMTX44MultVec(camera->projection, &v, &v);
                if (MAP_CLIP_IN(v))
                    goto vis;
                v.x = joint->bboxMax.x;
                v.y = joint->bboxMin.y;
                v.z = joint->bboxMin.z;
                PSMTXMultVec(mtx, &v, &v);
                PSMTX44MultVec(camera->projection, &v, &v);
                if (MAP_CLIP_IN(v))
                    goto vis;
                v.x = joint->bboxMin.x;
                v.y = joint->bboxMax.y;
                v.z = joint->bboxMin.z;
                PSMTXMultVec(mtx, &v, &v);
                PSMTX44MultVec(camera->projection, &v, &v);
                if (MAP_CLIP_IN(v))
                    goto vis;
                clipped = TRUE;
            vis:
                if (clipped)
                    continue;
            }
            PSMTXMultVec(mtx, &obj->center, &center);
            PSMTX44MultVec(camera->projection, &center, &center);
            z = 5000.0f * center.z + 5000.0f;
            if (z < 0.0f) {
                z = 0.0f;
            } else if (z > 10000.0f) {
                z = 10000.0f;
            }
            z *= -1.0f;
            mode = obj->blendMode;
            if (obj->joints->partCount > 0) {
                if (mapObjIsTranslucent(obj->flags, obj->color,
                                        obj->joints->parts[0].material->blendColor)) {
                    mode = 2;
                }
            }
            if (obj->flags & MAPOBJ_FLAG_BBOX) {
                dispEntry((CameraId)1, 5000.0f, 3, (DispCallback)(!(obj->flags & MAPOBJ_FLAG_GROUP) ? mapDispMapObj_bbox : mapDispMapGrp_bbox), obj);
            }
            if (obj->flags & MAPOBJ_FLAG_OFFSCREEN) {
                dispEntry((CameraId)1, z, mode, (DispCallback)(!(obj->flags & MAPOBJ_FLAG_GROUP) ? mapDispMapObj_off : mapDispMapGrp_off), obj);
            }
            if (!(obj->flags & MAPOBJ_FLAG_HIDE)) {
                dispEntry(obj->cameraId, z, mode, (DispCallback)(!(obj->flags & MAPOBJ_FLAG_GROUP) ? mapDispMapObj : mapDispMapGrp), obj);
            }
        }
    }
#ifdef TARGET_PORT
    if (port_verify_n >= 0) {
        portMapDispCompare(wp, port_verify_n, port_verify_objs);
    }
port_done:
    portMapJobDispatch(wp, port_n0);
    nmapCullFrame();
    if (mc_on) {
        u32 walked = 0;
        for (i = 0; i < wp->entries[0].count; i++) {
            walked += wp->entries[i].numJoints;
        }
        mc_md_tk += plat_ticks() - port_mc0;
        mc_md_n++;
        mc_md_walk += walked;
        mc_md_q += (u32)(entry_n - port_n0);
    }
    if (port_gamecnt_on()) {
        u32 walked = 0;
        for (i = 0; i < wp->entries[0].count; i++) {
            walked += wp->entries[i].numJoints;
        }
        port_cnt_mapdisp(walked, (u32)(entry_n - port_n0), plat_ticks() - port_t0);
    }
#endif
}

/**
 * Fills lights (up to 8) with the lights for obj:
 * the map lights picked by its draw mode's light mask,
 * then (draw mode flag 8) the nearest other lights to its centre; returns how many.
 */
static s32 mapSetLight(MapObject* obj, LightEntry** lights) {
    Vec pos;
    s32 count;
    s32 i;
    LightEntry* light;
    MapJointDrawMode* dm;

    count = 0;
    PSMTXMultVec(obj->modelWorldMtx, &obj->center, &pos);
    dm = obj->joints->drawMode;
    if (dm->modeFlags & MAP_DRAWMODE_NEAR_LIGHTS) {
        if (!dm->lightMask) {
            count = lightGetNearObj(&pos, lights, 8, 0);
        } else {
            for (i = 0; i < 32; i++) {
                if ((obj->joints->drawMode)->lightMask & (1 << i)) {
                    light = lightNameToPtr(mapWork[activeGroup].entries[obj->groupIndex].lightTable->lights[i]->name);
                    if (!(light->flags & LIGHT_AMBIENT)) {
                        lights[count] = light;
                        count++;
                        if (count >= 8) {
                            break;
                        }
                    }
                }
            }
            if (count < 8) {
                count += lightGetNearObj(&pos, &lights[count], 8 - count, 0);
            }
        }
    } else if (dm->lightMask) {
        for (i = 0; i < 32; i++) {
            if ((obj->joints->drawMode)->lightMask & (1 << i)) {
                light = lightNameToPtr(mapWork[activeGroup].entries[obj->groupIndex].lightTable->lights[i]->name);
                if (!(light->flags & LIGHT_AMBIENT)) {
                    lights[count] = light;
                    count++;
                    if (count >= 8) {
                        break;
                    }
                }
            }
        }
    } else {
        count = 0;
    }
    return count;
}

#ifdef TARGET_PORT
static u32 texture_0[64] ATTRIBUTE_ALIGN(32); // filled from the disc (port_disc_data.h)
PORT_DISC_DATA(texture_0, mapdrv_texture_0)
#else
static u32 texture_0[64] ATTRIBUTE_ALIGN(32) = {
    0xEB88E228,
    0x55FFAA00,
    0x00000000,
    0x00000000,
    0xF528EC08,
    0x55FFAA00,
    0x00000000,
    0x00000000,
    0xFEE8F5A8,
    0x55FFAA00,
    0x00000000,
    0x00000000,
    0xFF47D6E8,
    0x00AAFF55,
    0x00000000,
    0x00000000,
    0xBEA8860A,
    0x00AAFF55,
    0x00000000,
    0x00000000,
    0x7DEA0D8B,
    0x00AAFF55,
    0x00000000,
    0x00000000,
    0x056B054A,
    0x00AAAA00,
    0x00000000,
    0x00000000,
    0x056B054E,
    0x0000AAFF,
    0x00000000,
    0x00000000,
    0x05BA0570,
    0x55FFAAAA,
    0x00000000,
    0x00000000,
    0x05DE05BA,
    0x55FFAAAA,
    0x00000000,
    0x00000000,
    0x05BD051B,
    0x0000AA55,
    0x00000000,
    0x00000000,
    0x1376049A,
    0x55FFAA00,
    0x00000000,
    0x00000000,
    0x33154253,
    0x00AA5555,
    0x00000000,
    0x00000000,
    0x6A333A53,
    0xFFFFAA00,
    0x00000000,
    0x00000000,
    0xB1F28212,
    0x55FFAA00,
    0x00000000,
    0x00000000,
    0xE9F2C212,
    0x55FFAA00,
    0x00000000,
    0x00000000,
};
#endif

#ifdef TARGET_PORT
// the mapSetMaterialTev flags whose stages read more than (texCount, drawMode, flags): the matrices of the shadows and the
// projected texture, the retrace count (highlight, charge shine), the object colour, the per-map TEV callback
#define PORT_TEV_SPECIAL_FLAGS                                                                                         \
    (MAPOBJ_FLAG_CHAR_SHADOW | MAPOBJ_FLAG_PROJ_TEXTURE | MAPOBJ_FLAG_DEPTH_SHADOW | MAPOBJ_FLAG_PROJ_SHADOW |         \
     MAPOBJ_FLAG_DEPTH_SHADOW_ADD | MAPOBJ_FLAG_HIGHLIGHT_OBJ_COLOR | MAPOBJ_FLAG_CHARGE_SHINE |                       \
     MAPOBJ_FLAG_TEV_CALLBACK_MASK | MAPOBJ_FLAG_HIGHLIGHT)
#endif

#pragma push
// FAKE: #pragma opt_lifetimes off: no lifetime splitting in mapSetMaterialTev, which gives the target register allocation; without it 328 of mapSetMaterialTev's 2,927 instructions use other registers (same length)
#pragma opt_lifetimes off
/**
 * Sets up the GX TEV stages for a map or model material:
 * the texture combine for tevMode drawMode, then the colour stage (kcolor 0 from mapSetMaterialLastStageBlend)
 * and optional extra stages selected by flags: Mario's projected shadow, the projected texture,
 * depth and projected shadows, the flash colour, a pulsing glow, a shimmer texture and a per-map TEV callback.
 * Also used by animdrv for models.
 */
void mapSetMaterialTev(s32 texCount, s32 drawMode, s32 flags, Mtx mtx) {
    static f32 scrl_uv[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    GXTexMapID map;
    GXTexCoordID coord;
    s32 tevStage;
    s32 indStages;
    s32 i;
    Mtx queen_mtx;

#ifdef TARGET_PORT
    // npcmemo: the stages depend on (texCount, drawMode, flags) alone unless a branch reads the modeling matrix, a
    // shadow, the retrace count or other changing state (the special flags, draw modes 8 and 9 with a texture, the
    // per-map callback): those are never memoized
    u32 port_memo_key[3] = {(u32)texCount, (u32)drawMode, (u32)flags};
    int port_memo = GXMEMO_OFF;
    if (!(flags & PORT_TEV_SPECIAL_FLAGS) && !((s32)texCount > 0 && (drawMode == 8 || drawMode == 9))) {
        port_memo = gx_memo_enter(GXMEMO_TEV, port_memo_key, 3);
        if (port_memo == GXMEMO_SKIP) {
            return;
        }
    }
#endif
    map = (GXTexMapID)texCount;
    coord = (GXTexCoordID)texCount;
    indStages = 0;

    if ((s32)texCount > 0) {
        switch (drawMode) {
            case 0:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
                GXSetTevOp(GX_TEVSTAGE0, GX_MODULATE);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE1;
                break;

            case 1:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_CPREV, GX_CC_TEXC, GX_CC_TEXA, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
                GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_APREV, GX_CA_RASA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE3;
                break;

            case 2:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_TEXA, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_APREV, GX_CA_TEXA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_APREV, GX_CA_RASA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE3;
                break;

            case 12:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_APREV, GX_CA_RASA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE3;
                break;

            case 3:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_CPREV, GX_CC_ZERO, GX_CC_TEXA, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_APREV, GX_CA_ZERO, GX_CA_TEXA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_APREV, GX_CA_RASA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE3;
                break;

            case 4:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_TEXC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_APREV, GX_CA_TEXA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_TEXC, GX_CC_CPREV, GX_CC_APREV, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE3;
                break;

            case 5:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG1);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG1);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD2, GX_TEXMAP2, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_C0, GX_CC_C1, GX_CC_TEXA, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE2, GX_CA_A0, GX_CA_A1, GX_CA_TEXA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE3, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE3, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE3, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE3, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE3, GX_CA_ZERO, GX_CA_APREV, GX_CA_RASA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE3, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE4;
                break;

            case 6:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_CPREV, GX_CC_TEXC, GX_CC_APREV, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_APREV, GX_CA_RASA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE3;
                break;

            case 7:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_CPREV, GX_CC_TEXC, GX_CC_TEXA, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_APREV, GX_CA_ZERO, GX_CA_TEXA, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_APREV, GX_CA_RASA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE3;
                break;

            case 8:
                GXSetTevColor(GX_TEVREG0, (GXColor){
                                              0, (u8)((127.0f * sinf((TWO_PI * (f32)(2 * gp->retraceCount)) / 360.0f)) + 127.0f),
                                              0, 0});
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_C0);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_A0);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE1;
                break;

            case 9:
                for (i = 0; i < 4; i++) {
                    scrl_uv[i] += queen_uv[i];
                    if (scrl_uv[i] > 100.0f) {
                        scrl_uv[i] -= 100.0f;
                    }
                    if (scrl_uv[i] < -100.0f) {
                        scrl_uv[i] += 100.0f;
                    }
                }

                MTXTrans(queen_mtx, scrl_uv[0], scrl_uv[1], 0.0f);
                GXLoadTexMtxImm(queen_mtx, 0x1E, GX_MTX2x4);
                GXSetTexCoordGen2(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX0, GX_FALSE, GX_PTIDENTITY);
                MTXTrans(queen_mtx, scrl_uv[2], scrl_uv[3], 0.0f);
                GXLoadTexMtxImm(queen_mtx, 0x21, GX_MTX2x4);
                GXSetTexCoordGen2(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX1, GX_TEXMTX1, GX_FALSE, GX_PTIDENTITY);
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR_NULL);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_CPREV, GX_CC_TEXC, GX_CC_TEXA, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_APREV, GX_CA_ZERO, GX_CA_TEXA, GX_CA_TEXA);
                GXSetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_APREV, GX_CA_RASA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE3;
                break;

            default:
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_ZERO);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO);
                GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage = GX_TEVSTAGE1;
                break;
        }
    } else {
        GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
        GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC);
        GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
        GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
        tevStage = GX_TEVSTAGE1;
    }

    if (!(flags & MAPOBJ_FLAG_NO_COLOR_STAGE)) {
        GXSetTevKColorSel(tevStage, GX_TEV_KCSEL_K0);
        GXSetTevKAlphaSel(tevStage, GX_TEV_KASEL_K0_A);
        GXSetTevOrder(tevStage, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
        GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_CPREV, GX_CC_KONST, GX_CC_ZERO);
        GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_APREV, GX_CA_KONST, GX_CA_ZERO);
        GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP0);
        tevStage++;
    }

    if ((flags & MAPOBJ_FLAG_CHAR_SHADOW) && shadowGetCharShadowProjection() && shadowGetCharShadowTexObj()) {
        GXColor shColor = shadowGetCharShadowColor();
        Mtx shMtx;
        PSMTXConcat(shadowGetCharShadowProjTexMtx(), mtx, shMtx);
        GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
        GXLoadTexMtxImm(shMtx, texmtx_tbl[map], GX_MTX3x4);
        GXLoadTexObj(shadowGetCharShadowTexObj(), (GXTexMapID)map);
        GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
        GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevColorIn(tevStage, GX_CC_CPREV, GX_CC_KONST, GX_CC_TEXC, GX_CC_ZERO);
        GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
        GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP0);
        GXSetTevKColor(GX_KCOLOR1, shColor);
        GXSetTevKColorSel(tevStage, GX_TEV_KCSEL_K1);
        tevStage++;
        map = (GXTexMapID)(map + 1);
        coord = (GXTexCoordID)(coord + 1);
    }

    if (flags & MAPOBJ_FLAG_PROJ_TEXTURE) {
        Mtx pjMtx;
        GXSetTevColorOp((GXTevStageID)(tevStage - 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
        GXSetTevAlphaOp((GXTevStageID)tevStage - 1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
        PSMTXConcat(projMtx, mtx, pjMtx);
        GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
        GXLoadTexMtxImm(pjMtx, texmtx_tbl[map], GX_MTX3x4);
        GXLoadTexObj(smartTexObj(&projTexObj, projTexImgRef), (GXTexMapID)map);
        GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
        GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_2, GX_TRUE, GX_TEVPREV);
        GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C1);
        GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
        GXSetTevSwapMode(tevStage, GX_TEV_SWAP3, GX_TEV_SWAP3);
        GXSetTevSwapModeTable(GX_TEV_SWAP3, GX_CH_RED, GX_CH_GREEN, GX_CH_BLUE, GX_CH_RED);
        GXSetTevColor(GX_TEVREG1, (GXColor){0, 0, 0, 0xFF});
        map = (GXTexMapID)(map + 1);
        coord = (GXTexCoordID)(coord + 1);
        GXSetTevOrder((GXTevStageID)(tevStage + 1), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
        GXSetTevColorOp((GXTevStageID)(tevStage + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaOp((GXTevStageID)(tevStage + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevColorIn((GXTevStageID)(tevStage + 1), GX_CC_C0, GX_CC_CPREV, GX_CC_APREV, GX_CC_ZERO);
        GXSetTevAlphaIn((GXTevStageID)(tevStage + 1), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_A0);
        GXSetTevSwapMode((GXTevStageID)(tevStage + 1), GX_TEV_SWAP0, GX_TEV_SWAP0);
        tevStage += 2;
    }

    if ((flags & MAPOBJ_FLAG_DEPTH_SHADOW) && shadowGetDepthShadowTexObj()) {
        GXTexObj* depthTex = shadowGetDepthShadowTexObj();
        MtxPtr depthMtx = shadowGetDepthShadowDepthMtx();
        MtxPtr projTexMtx = shadowGetDepthShadowProjTexMtx();
        GXColor depthColor = shadowGetDepthShadowColor();
        Mtx dsMtx;

        switch ((s32)shadowGetDepthShadowConfig()->format) {
            case 0:
                GXSetTevColorOp((GXTevStageID)(tevStage - 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevAlphaOp((GXTevStageID)tevStage - 1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
                GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(shadowGetRamp8TexObj(), (GXTexMapID)map);
                PSMTXConcat(depthMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                map = (GXTexMapID)(map + 1);
                GXSetTevOrder((GXTevStageID)(tevStage + 1), (GXTexCoordID)(coord + 1), (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn((GXTevStageID)(tevStage + 1), GX_CC_CPREV, GX_CC_TEXC, GX_CC_ONE, GX_CC_ZERO);
                GXSetTevColorOp((GXTevStageID)(tevStage + 1), GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
                GXSetTevAlphaIn((GXTevStageID)(tevStage + 1), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
                GXSetTevAlphaOp((GXTevStageID)(tevStage + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode((GXTevStageID)(tevStage + 1), GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTexCoordGen2((GXTexCoordID)(coord + 1), GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(depthTex, (GXTexMapID)map);
                PSMTXConcat(projTexMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                map = (GXTexMapID)(map + 1);
                coord = (GXTexCoordID)(coord + 2);
                GXSetTevOrder((GXTevStageID)(tevStage + 2), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
                GXSetTevColorIn((GXTevStageID)(tevStage + 2), GX_CC_ZERO, GX_CC_KONST, GX_CC_CPREV, GX_CC_C0);
                GXSetTevColorOp((GXTevStageID)(tevStage + 2), GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevKColor(GX_KCOLOR1, depthColor);
                GXSetTevKColorSel((GXTevStageID)(tevStage + 2), GX_TEV_KCSEL_K1);
                GXSetTevAlphaIn((GXTevStageID)(tevStage + 2), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_A0);
                GXSetTevAlphaOp((GXTevStageID)(tevStage + 2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode((GXTevStageID)(tevStage + 2), GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage += 3;
                break;

            case 1:
                GXSetTevColor(GX_TEVREG1, (GXColor){0xFF, 0x00, 0x00, 0x00});
                GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C1, GX_CC_ZERO);
                GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
                GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(shadowGetRamp8TexObj(), (GXTexMapID)map);
                PSMTXConcat(depthMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                tevStage++;
                map = (GXTexMapID)(map + 1);
                coord = (GXTexCoordID)(coord + 1);
                break;

            case 2:
                GXSetTevColor(GX_TEVREG1, (GXColor){0xFF, 0x00, 0x00, 0x00});
                GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C1, GX_CC_ZERO);
                GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
                GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(depthTex, (GXTexMapID)map);
                PSMTXConcat(projTexMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                tevStage++;
                map = (GXTexMapID)(map + 1);
                coord = (GXTexCoordID)(coord + 1);
                break;

            case 3:
                GXSetTevColorOp((GXTevStageID)(tevStage - 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevAlphaOp((GXTevStageID)tevStage - 1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_RED, GX_CH_ALPHA, GX_CH_BLUE, GX_CH_ALPHA);
                GXSetTevSwapModeTable(GX_TEV_SWAP2, GX_CH_ALPHA, GX_CH_GREEN, GX_CH_BLUE, GX_CH_ALPHA);
                GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
                GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP1);
                GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(shadowGetRamp16TexObj(), (GXTexMapID)map);
                PSMTXConcat(depthMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                map = (GXTexMapID)(map + 1);
                GXSetTevOrder((GXTevStageID)(tevStage + 1), (GXTexCoordID)(coord + 1), (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn((GXTevStageID)(tevStage + 1), GX_CC_CPREV, GX_CC_TEXC, GX_CC_ONE, GX_CC_ZERO);
                GXSetTevColorOp((GXTevStageID)(tevStage + 1), GX_TEV_COMP_GR16_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
                GXSetTevAlphaIn((GXTevStageID)(tevStage + 1), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
                GXSetTevAlphaOp((GXTevStageID)(tevStage + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode((GXTevStageID)(tevStage + 1), GX_TEV_SWAP0, GX_TEV_SWAP2);
                GXSetTexCoordGen2((GXTexCoordID)(coord + 1), GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(depthTex, (GXTexMapID)map);
                PSMTXConcat(projTexMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                map = (GXTexMapID)(map + 1);
                coord = (GXTexCoordID)(coord + 2);
                GXSetTevOrder((GXTevStageID)(tevStage + 2), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorIn((GXTevStageID)(tevStage + 2), GX_CC_ZERO, GX_CC_KONST, GX_CC_CPREV, GX_CC_C0);
                GXSetTevColorOp((GXTevStageID)(tevStage + 2), GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevKColor(GX_KCOLOR1, depthColor);
                GXSetTevKColorSel((GXTevStageID)(tevStage + 2), GX_TEV_KCSEL_K1);
                GXSetTevAlphaIn((GXTevStageID)(tevStage + 2), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_A0);
                GXSetTevAlphaOp((GXTevStageID)(tevStage + 2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode((GXTevStageID)(tevStage + 2), GX_TEV_SWAP0, GX_TEV_SWAP0);
                tevStage += 3;
                break;

            case 4:
                GXSetTevColor(GX_TEVREG1, (GXColor){0xFF, 0xFF, 0x00, 0x00});
                GXSetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_ALPHA, GX_CH_GREEN, GX_CH_BLUE, GX_CH_ALPHA);
                GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C1, GX_CC_ZERO);
                GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
                GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP1);
                GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(shadowGetRamp16TexObj(), (GXTexMapID)map);
                PSMTXConcat(depthMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                tevStage++;
                map = (GXTexMapID)(map + 1);
                coord = (GXTexCoordID)(coord + 1);
                break;

            case 5:
                GXSetTevColor(GX_TEVREG1, (GXColor){0xFF, 0xFF, 0x00, 0x00});
                GXSetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_RED, GX_CH_ALPHA, GX_CH_BLUE, GX_CH_ALPHA);
                GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_TEXC, GX_CC_C1, GX_CC_ZERO);
                GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
                GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP1);
                GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(depthTex, (GXTexMapID)map);
                PSMTXConcat(projTexMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                tevStage++;
                map = (GXTexMapID)(map + 1);
                coord = (GXTexCoordID)(coord + 1);
                break;
        }
    }

    if ((flags & MAPOBJ_FLAG_PROJ_SHADOW) && shadowGetProjShadowTexObj()) {
        GXTexObj* projTex = shadowGetProjShadowTexObj();
        MtxPtr projTexMtx = shadowGetProjShadowProjTexMtx();
        GXColor projColor = shadowGetProjShadowColor();
        Mtx psMtx;

        shadowGetProjShadowConfig();
        GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
        GXSetTevColorIn(tevStage, GX_CC_CPREV, GX_CC_KONST, GX_CC_TEXA, GX_CC_ZERO);
        GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_KONST, GX_CA_TEXA, GX_CA_APREV);
        GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP0);
        GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
        GXLoadTexObj(projTex, (GXTexMapID)map);
        PSMTXConcat(projTexMtx, mtx, psMtx);
        GXLoadTexMtxImm(psMtx, texmtx_tbl[map], GX_MTX3x4);
        GXSetTevKColor(GX_KCOLOR1, projColor);
        GXSetTevKColorSel(tevStage, GX_TEV_KCSEL_K1);
        GXSetTevKAlphaSel(tevStage, GX_TEV_KASEL_K1_A);
        tevStage++;
        map = (GXTexMapID)(map + 1);
        coord = (GXTexCoordID)(coord + 1);
    }

    if ((flags & MAPOBJ_FLAG_DEPTH_SHADOW_ADD) && shadowGetDepthShadowTexObj()) {
        GXTexObj* depthTex = shadowGetDepthShadowTexObj();
        MtxPtr depthMtx = shadowGetDepthShadowDepthMtx();
        MtxPtr projTexMtx = shadowGetDepthShadowProjTexMtx();
        GXColor depthColor = shadowGetDepthShadowColor();
        Mtx dsMtx;

        switch ((s32)shadowGetDepthShadowConfig()->format) {
            case 0:
                GXSetTevColorOp((GXTevStageID)(tevStage - 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevAlphaOp((GXTevStageID)tevStage - 1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
                GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(shadowGetRamp8TexObj(), (GXTexMapID)map);
                PSMTXConcat(depthMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                map = (GXTexMapID)(map + 1);
                GXSetTevOrder((GXTevStageID)(tevStage + 1), (GXTexCoordID)(coord + 1), (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn((GXTevStageID)(tevStage + 1), GX_CC_CPREV, GX_CC_TEXC, GX_CC_ONE, GX_CC_ZERO);
                GXSetTevColorOp((GXTevStageID)(tevStage + 1), GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
                GXSetTevAlphaIn((GXTevStageID)(tevStage + 1), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
                GXSetTevAlphaOp((GXTevStageID)(tevStage + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode((GXTevStageID)(tevStage + 1), GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTexCoordGen2((GXTexCoordID)(coord + 1), GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(depthTex, (GXTexMapID)map);
                PSMTXConcat(projTexMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                map = (GXTexMapID)(map + 1);
                coord = (GXTexCoordID)(coord + 2);
                GXSetTevOrder((GXTevStageID)(tevStage + 2), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorIn((GXTevStageID)(tevStage + 2), GX_CC_C0, GX_CC_KONST, GX_CC_CPREV, GX_CC_ZERO);
                GXSetTevColorOp((GXTevStageID)(tevStage + 2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn((GXTevStageID)(tevStage + 2), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_KONST);
                GXSetTevAlphaOp((GXTevStageID)(tevStage + 2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode((GXTevStageID)(tevStage + 2), GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevKColor(GX_KCOLOR1, depthColor);
                GXSetTevKColorSel((GXTevStageID)(tevStage + 2), GX_TEV_KCSEL_K1);
                GXSetTevKAlphaSel((GXTevStageID)(tevStage + 2), GX_TEV_KASEL_K1_A);
                tevStage += 3;
                break;

            case 3:
                GXSetTevColorOp((GXTevStageID)(tevStage - 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevAlphaOp((GXTevStageID)tevStage - 1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
                GXSetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_RED, GX_CH_ALPHA, GX_CH_BLUE, GX_CH_ALPHA);
                GXSetTevSwapModeTable(GX_TEV_SWAP2, GX_CH_ALPHA, GX_CH_GREEN, GX_CH_BLUE, GX_CH_ALPHA);
                GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn(tevStage, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
                GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
                GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP1);
                GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(shadowGetRamp16TexObj(), (GXTexMapID)map);
                PSMTXConcat(depthMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                map = (GXTexMapID)(map + 1);
                GXSetTevOrder((GXTevStageID)(tevStage + 1), (GXTexCoordID)(coord + 1), (GXTexMapID)map, GX_COLOR_NULL);
                GXSetTevColorIn((GXTevStageID)(tevStage + 1), GX_CC_CPREV, GX_CC_TEXC, GX_CC_ONE, GX_CC_ZERO);
                GXSetTevColorOp((GXTevStageID)(tevStage + 1), GX_TEV_COMP_GR16_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_FALSE, GX_TEVPREV);
                GXSetTevAlphaIn((GXTevStageID)(tevStage + 1), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
                GXSetTevAlphaOp((GXTevStageID)(tevStage + 1), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode((GXTevStageID)(tevStage + 1), GX_TEV_SWAP0, GX_TEV_SWAP2);
                GXSetTexCoordGen2((GXTexCoordID)(coord + 1), GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
                GXLoadTexObj(depthTex, (GXTexMapID)map);
                PSMTXConcat(projTexMtx, mtx, dsMtx);
                GXLoadTexMtxImm(dsMtx, texmtx_tbl[map], GX_MTX3x4);
                map = (GXTexMapID)(map + 1);
                coord = (GXTexCoordID)(coord + 2);
                GXSetTevOrder((GXTevStageID)(tevStage + 2), GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
                GXSetTevColorIn((GXTevStageID)(tevStage + 2), GX_CC_C0, GX_CC_KONST, GX_CC_CPREV, GX_CC_ZERO);
                GXSetTevColorOp((GXTevStageID)(tevStage + 2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn((GXTevStageID)(tevStage + 2), GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_KONST);
                GXSetTevAlphaOp((GXTevStageID)(tevStage + 2), GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevSwapMode((GXTevStageID)(tevStage + 2), GX_TEV_SWAP0, GX_TEV_SWAP0);
                GXSetTevKColor(GX_KCOLOR1, depthColor);
                GXSetTevKColorSel((GXTevStageID)(tevStage + 2), GX_TEV_KCSEL_K1);
                GXSetTevKAlphaSel((GXTevStageID)(tevStage + 2), GX_TEV_KASEL_K1_A);
                tevStage += 3;
                break;
        }
    }

    if (flags & (MAPOBJ_FLAG_HIGHLIGHT | MAPOBJ_FLAG_HIGHLIGHT_OBJ_COLOR)) {
        s32 r, g, b, a;
        f32 pulse;

        if (flags & MAPOBJ_FLAG_HIGHLIGHT_OBJ_COLOR) {
            r = current_mp->color.r;
            g = current_mp->color.g;
            b = current_mp->color.b;
            a = current_mp->color.a;
        } else {
            r = 0xF0;
            g = 0xF0;
            b = 0x64;
            pulse = cos((1.5707964f * gp->retraceCount) / 20.0f);
            a = (u8)(64.0f * (1.0f - pulse) / 2.0f + 64.0f);
        }
        GXSetTevOrder(tevStage, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
        GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevColorIn(tevStage, GX_CC_CPREV, GX_CC_ZERO, GX_CC_ZERO, GX_CC_KONST);
        GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
        GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP0);
        GXSetTevKColor(GX_KCOLOR1, (GXColor){r * a / 255, g * a / 255, b * a / 255, 0xFF});
        GXSetTevKColorSel(tevStage, GX_TEV_KCSEL_K1);
        tevStage++;
    }

    if (flags & MAPOBJ_FLAG_CHARGE_SHINE) {
        Vec camPos = {0.0f, 0.0f, 1.0f};
        Vec camUp = {0.0f, 1.0f, 0.0f};
        Vec target = {0.0f, 0.0f, 0.0f};
        GXTexObj waveTex;
        Mtx texMtx;
        Mtx lookMtx;
        s32 level;
        f32 pulse;

        pulse = cos((1.5707964f * gp->retraceCount) / 30.0f);
        level = (127.0f * (1.0f - pulse)) / 2.0f + 128.0f;
        GXInitTexObj(&waveTex, texture_0, 4, 64, GX_TF_CMPR, GX_CLAMP, GX_REPEAT, GX_FALSE);
        GXLoadTexObj(&waveTex, (GXTexMapID)map);
        C_MTXLightOrtho(texMtx, -2.0f, 2.0f, -2.0f, 2.0f, 0.5f, 0.5f, 0.5f, gp->retraceCount / 50.0f);
        C_MTXLookAt(lookMtx, &camPos, &camUp, &target);
        PSMTXConcat(texMtx, lookMtx, texMtx);
        GXLoadTexMtxImm(texMtx, texmtx_tbl[map], GX_MTX3x4);
        GXSetTexCoordGen2((GXTexCoordID)coord, GX_TG_MTX3x4, GX_TG_POS, texmtx_tbl[map], GX_FALSE, GX_PTIDENTITY);
        GXSetTevOrder(tevStage, (GXTexCoordID)coord, (GXTexMapID)map, GX_COLOR_NULL);
        GXSetTevColorOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaOp(tevStage, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevColorIn(tevStage, GX_CC_TEXC, GX_CC_CPREV, GX_CC_KONST, GX_CC_ZERO);
        GXSetTevAlphaIn(tevStage, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
        GXSetTevSwapMode(tevStage, GX_TEV_SWAP0, GX_TEV_SWAP0);
        GXSetTevKColor(GX_KCOLOR1, (GXColor){level, level, level, 0xFF});
        GXSetTevKColorSel(tevStage, GX_TEV_KCSEL_K1);
        tevStage++;
        map = (GXTexMapID)(map + 1);
        coord = (GXTexCoordID)(coord + 1);
    }

    if (flags & MAPOBJ_FLAG_TEV_CALLBACK_MASK) {
        MapTevCallbackInfo info;
        MapTevCallback callback;
        MapTevCallbackInfo* ip = &info;

        *(MapObject**)info.mapObj = current_mp;
        info.mtx = mtx;
        *(s32*)info.drawMode = drawMode;
        info.tevStage = tevStage;
        info.texCoord = map;
        info.texMap = coord;
        info.indStage = 0;
        callback = ((MapTevCallback*)((u8*)&mapWork[activeGroup] + offsetof(MapEntry, tevCallbacks)))[(u32)(flags & MAPOBJ_FLAG_TEV_CALLBACK_MASK) >> 24];
#ifdef TARGET_PORT
        nmCbCap.valid = 1; // nmap (nmapcov=2): the inputs the bake of a callback part must replay
        nmCbCap.fn = callback;
        nmCbCap.drawMode = drawMode;
        nmCbCap.stage = info.tevStage;
        nmCbCap.coord = info.texMap;
        nmCbCap.map = info.texCoord;
        nmCbCap.ind = info.indStage;
#endif
        if (callback) {
            callback(ip);
        }
        tevStage = info.tevStage;
        coord = info.texMap;
        indStages = info.indStage;
    }

    GXSetNumTexGens((u8)coord);
    GXSetNumTevStages((u8)tevStage);
    GXSetNumIndStages((u8)indStages);
#ifdef TARGET_PORT
    if (port_memo == GXMEMO_RUN) {
        gx_memo_leave(GXMEMO_TEV, port_memo_key, 3);
    }
#endif
}
#pragma pop

/**
 * Sets TEV kcolor 0, the colour the last stage multiplies by:
 * white scaled by the object colour (flag 0x40),
 * the material alpha (color2.r) and the map-wide blend colours and colour unless the object opts out.
 * Shared with animdrv.
 */
void mapSetMaterialLastStageBlend(s32 flags, GXColor color1, GXColor color2) {
    MapWork* wp = mapGetWork();
    GXColor color = {0xFF, 0xFF, 0xFF, 0xFF};

    if (flags & MAPOBJ_FLAG_COLOR_ALPHA) {
        color.r = color.r * color1.r / 255;
        color.g = color.g * color1.g / 255;
        color.b = color.b * color1.b / 255;
        color.a = color.a * color1.a / 255;
    }
    if (color2.r != 0xFF) {
        color.a = color.a * color2.r / 255;
    }
    if ((wp->entries[0].flags & MAPENT_FLAG_BLEND) && !(flags & MAPOBJ_FLAG_NO_BLEND)) {
        color.r = color.r * wp->entries[0].blend.r / 255;
        color.g = color.g * wp->entries[0].blend.g / 255;
        color.b = color.b * wp->entries[0].blend.b / 255;
        color.a = color.a * wp->entries[0].blend.a / 255;
    }
    if ((wp->entries[0].flags & MAPENT_FLAG_BLEND2) && !(flags & MAPOBJ_FLAG_NO_BLEND2)) {
        color.r = color.r * wp->entries[0].blend2.r / 255;
        color.g = color.g * wp->entries[0].blend2.g / 255;
        color.b = color.b * wp->entries[0].blend2.b / 255;
        color.a = color.a * wp->entries[0].blend2.a / 255;
    }
    if ((wp->entries[0].flags & MAPENT_FLAG_COLOR) && !(flags & MAPOBJ_FLAG_NO_BLEND)) {
        color.r = color.r * wp->entries[0].color.r / 255;
        color.g = color.g * wp->entries[0].color.g / 255;
        color.b = color.b * wp->entries[0].color.b / 255;
        color.a = color.a * wp->entries[0].color.a / 255;
    }
    GXSetTevKColor(GX_KCOLOR0, color);
}

// .sdata: defined here so it follows mapSetMaterialTev's scrl_uv$1622 in .sdata, as in the target
s32 fog_type[5] = {2, 4, 5, 6, 7};

/**
 * Sets the GX fog to the map's fog (fog_table or mapSetFog) when map fog is on, else turns fog off;
 * animdrv uses it for models.
 */
void mapSetMaterialFog(void) {
    CameraEntry* camera = camGetCurPtr();
    MapWork* wp = mapGetWork();

    if (wp->entries[0].flags & MAPENT_FLAG_FOG) {
        GXSetFog((GXFogType)fog_type[wp->entries[0].fogType], wp->entries[0].fogStart, wp->entries[0].fogEnd,
                 camera->near, camera->far, wp->entries[0].fogColor);
    } else {
        GXSetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, (GXColor){0xFF, 0xFF, 0xFF, 0xFF});
    }
}

#ifdef TARGET_PORT
static inline u32 nanimMatC2U(GXColor c) {
    return (u32)c.r << 24 | (u32)c.g << 16 | (u32)c.b << 8 | c.a;
}

/**
 * Switch nanimmat (animdrv.c, Debug mode, TEMPORARY; docs/PORT_3DS_ICACHE_CORE0.md "nanimmat"): the environment words of
 * a character draw's material setters, everything they read beside the pose's own fields and the draw's file data:
 *   mapSetMaterialLastStageBlend: the map's blend, blend 2 and colour flags and colours (entries[0]);
 *   mapSetMaterialFog (run only when the current camera is CAMERA_3D): that test, the map's fog flag, type, start, end
 *     and colour and the camera's near and far (zero when the fog function does not run or the fog is off);
 *   mapSetMaterialLight, unlit case: the character ambient light's colour (or none).
 * *charaLit: lightCheckCharaLight() (a lit character channel reads the light objects and the modeling matrix: not
 * keyed, the caller's fallback). Returns MAP_NANIMMAT_ENVW.
 */
u32 mapNanimMatEnv(u32* e, s32* charaLit) {
    MapWork* wp = mapGetWork();
    const MapEntry* m = &wp->entries[0];
    CameraEntry* cur = camGetCurPtr();
    LightEntry* amb = lightGetCharaAmbient();
    const u32 fl = (u32)m->flags & (MAPENT_FLAG_BLEND | MAPENT_FLAG_BLEND2 | MAPENT_FLAG_COLOR | MAPENT_FLAG_FOG);
    const u32 cam3d = cur == camGetPtr(CAMERA_3D);
    u32 n = 0;
    e[n++] = fl | cam3d << 16;
    e[n++] = nanimMatC2U(m->blend);
    e[n++] = nanimMatC2U(m->blend2);
    e[n++] = nanimMatC2U(m->color);
    if (cam3d && (fl & MAPENT_FLAG_FOG)) {
        e[n++] = (u32)m->fogType;
        memcpy(&e[n++], &m->fogStart, 4);
        memcpy(&e[n++], &m->fogEnd, 4);
        memcpy(&e[n++], &cur->near, 4);
        memcpy(&e[n++], &cur->far, 4);
        e[n++] = nanimMatC2U(m->fogColor);
    } else {
        for (u32 i = 0; i < 6; i++) {
            e[n++] = 0;
        }
    }
    e[n++] = amb != NULL ? nanimMatC2U(amb->color) : 0x000000FFu;
    e[n++] = amb != NULL;
    *charaLit = lightCheckCharaLight();
    return n;
}

/** nanimmat: mapSetMaterialTev's stages depend on (texCount, drawMode, flags) alone (npcmemo's test). */
BOOL mapNanimMatTevPure(s32 texCount, s32 drawMode, s32 flags) {
    return !(flags & PORT_TEV_SPECIAL_FLAGS) && !(texCount > 0 && (drawMode == 8 || drawMode == 9));
}
#endif

/** As mapSetMaterialFog for a map object, which can opt out of the fog with flag 0x80000. */
static inline void mapSetObjFog(MapObject* obj) {
    CameraEntry* camera = camGetCurPtr();
    MapWork* wp = mapGetWork();

    if ((wp->entries[0].flags & MAPENT_FLAG_FOG) && !(obj->flags & MAPOBJ_FLAG_NO_FOG)) {
        GXSetFog((GXFogType)fog_type[wp->entries[0].fogType], wp->entries[0].fogStart, wp->entries[0].fogEnd,
                 camera->near, camera->far, wp->entries[0].fogColor);
    } else {
        GXSetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, (GXColor){0xFF, 0xFF, 0xFF, 0xFF});
    }
}

/**
 * Loads the texture coordinate generation for each sampler of mat,
 * with a texture matrix for the animated scroll,
 * scale and rotation (about the transform centre) when it is not the identity.
 */
#ifdef TARGET_PORT
static void mapSetTextureMatrix(MapMaterial* mat) {
    mapSetTextureMatrixP(mat, 0, NULL);
}

/** mapSetTextureMatrix; mask/pool (mapjob): the samplers whose matrix the batch built from the same transform (a pooled
 * matrix is used only when the transform still equals its copy bit for bit). */
static void mapSetTextureMatrixP(MapMaterial* mat, u32 mask, const MphTex* pool) {
    s32 j;
    s32 k;
    s32 i;
    Mtx mtx;

    j = 0;
    k = 0;
    for (i = mat->samplerCount - 1; i >= 0; j++, k++, i--) {
        const MapTexXform* xf = &mat->xforms[i];
        if (1.0f != xf->sx || 1.0f != xf->sy || 0.0f != xf->tx || 0.0f != -xf->ty || 0.0f != -xf->rot) {
            if (mask & (1u << i)) {
                const MphTex* pe = &pool[__builtin_popcount(mask >> (i + 1))];
                if (memcmp(&pe->x, xf, sizeof(MapTexXform)) == 0) {
                    memcpy(mtx, pe->m, sizeof(Mtx));
                    mphst.tex++;
                    if (s_mph == 2) {
                        Mtx chk;
                        if (!mapTexXformMtx(xf, chk) || memcmp(chk, mtx, sizeof(Mtx)) != 0) {
                            mphMismatch("texmtx", (u32)i);
                        }
                    }
                } else {
                    mphst.gfail++;
                    mapTexXformMtx(xf, mtx);
                }
            } else {
                mphst.texinl++;
                mapTexXformMtx(xf, mtx);
            }
            GXLoadTexMtxImm(mtx, texmtx_tbl[i], GX_MTX2x4);
            GXSetTexCoordGen2((GXTexCoordID)j, GX_TG_MTX2x4, (GXTexGenSrc)(mat->samplerCount + 3 - k), texmtx_tbl[i], GX_FALSE, GX_PTIDENTITY);
        } else {
            GXSetTexCoordGen2((GXTexCoordID)j, GX_TG_MTX2x4, (GXTexGenSrc)(mat->samplerCount + 3 - k), GX_IDENTITY, GX_FALSE, GX_PTIDENTITY);
        }
    }
}
#else
static void mapSetTextureMatrix(MapMaterial* mat) {
    s32 j;
    s32 k;
    s32 i;
    f32 rot, sx, sy, tx, ty;
    f32 cx, cy;
    Mtx mtx, tmpMtx, transMtx, rotMtx, scaleMtx;

    j = 0;
    k = 0;
    for (i = mat->samplerCount - 1; i >= 0; j++, k++, i--) {
        sx = mat->xforms[i].sx;
        rot = -mat->xforms[i].rot;
        sy = mat->xforms[i].sy;
        ty = -mat->xforms[i].ty;
        tx = mat->xforms[i].tx;
        if (1.0f != mat->xforms[i].sx || 1.0f != mat->xforms[i].sy || 0.0f != tx || 0.0f != ty || 0.0f != rot) {
            if (rot) {
                cx = 0.5f * mat->xforms[i].cx * mat->xforms[i].sx;
                cy = (1.0f - 0.5f * mat->xforms[i].cy) * mat->xforms[i].sy;
                MTXTrans(mtx, cx, cy, 0.0f);
                MTXRotRad(rotMtx, 'z', MTXDegToRad(rot));
                MTXTrans(tmpMtx, -cx, -cy, 0.0f);
                MTXConcat(mtx, rotMtx, rotMtx);
                MTXConcat(rotMtx, tmpMtx, rotMtx);
            }
            if (sx || sy) {
                MTXScale(scaleMtx, sx, sy, 1.0f);
            }
            if (tx || ty) {
                MTXTrans(transMtx, tx, ty, 0.0f);
            }
            if (rot) {
                if (sx || sy) {
                    MTXConcat(rotMtx, scaleMtx, mtx);
                    if (tx || ty) {
                        MTXConcat(mtx, transMtx, mtx);
                    }
                } else if (tx || ty) {
                    MTXConcat(rotMtx, transMtx, mtx);
                } else {
                    MTXCopy(rotMtx, mtx);
                }
            } else if (sx || sy) {
                if (tx || ty) {
                    MTXConcat(scaleMtx, transMtx, mtx);
                } else {
                    MTXCopy(scaleMtx, mtx);
                }
            } else if (tx || ty) {
                MTXCopy(transMtx, mtx);
            }
            GXLoadTexMtxImm(mtx, texmtx_tbl[i], GX_MTX2x4);
            GXSetTexCoordGen2((GXTexCoordID)j, GX_TG_MTX2x4, (GXTexGenSrc)(mat->samplerCount + 3 - k), texmtx_tbl[i], GX_FALSE, GX_PTIDENTITY);
        } else {
            GXSetTexCoordGen2((GXTexCoordID)j, GX_TG_MTX2x4, (GXTexGenSrc)(mat->samplerCount + 3 - k), GX_IDENTITY, GX_FALSE, GX_PTIDENTITY);
        }
    }
}
#endif

/**
 * Sets up GX for drawing one part of a map object with material:
 * up to 8 lights (point, spot, directional) with the ambient light, the material colour and lighting mode,
 * the textures from the map's texture.tpl, then the TEV stages.
 */
#ifdef TARGET_PORT
/** mapSetMaterial with the lights mapSetLight chose given (nmap calls it once per part and frame); lightsOnly: only
 * the light objects (nmap's per-frame part; the rest is its baked delta). */
static void mapSetMaterial(MapObject* obj, void* material) {
    LightEntry* lights[8];
    s32 count = mapSetLight(obj, lights);
    mapSetMaterialL(obj, material, lights, count, FALSE);
}

static void mapSetMaterialL(MapObject* obj, void* material, LightEntry** lightsIn, s32 countIn, BOOL lightsOnly) {
#else
static void mapSetMaterial(MapObject* obj, void* material) {
#endif
    MapMaterial* mat = material;
    GXColor ambient;
    GXColor ambColor = {0x00, 0x00, 0x00, 0xFF};
    s32 count;
    s32 texIdx;
    u32 lightMask;
    s32 attnFn;
    s32 i;
    LightEntry* light;
    LightEntry** lp;
    MapWork* wp;
    MapMatSampler* sampler;
    MapTexTable* table;
    char* name;
    s32 k;
    TEXDescriptor* desc;
    GXBool mip;
    GXLightObj lightObj;
    Mtx rotX, rotY, rotZ;
    LightEntry* lights[8];
    GXTexObj texObj;
    Vec pos;

    texIdx = 0;
    attnFn = GX_AF_NONE;
#ifdef TARGET_PORT
    count = countIn;
    for (i = 0; i < count; i++) {
        lights[i] = lightsIn[i];
    }
#else
    count = mapSetLight(obj, lights);
#endif
    lightMask = 0;
    for (i = 0; i < count; i++) {
        Vec dir = {0.0f, 0.0f, -1.0f};

        light = lights[i];
        if (light->flags & LIGHT_POINT) {
            MTXMultVec(camGetCurPtr()->view, &light->position, &pos);
            GXInitLightPos(&lightObj, pos.x, pos.y, pos.z);
            GXInitLightColor(&lightObj, lights[i]->color);
            GXInitLightAttn(&lightObj, lights[i]->attenAngle, 0.0f, 0.0f, lights[i]->attenDistCoef.x, lights[i]->attenDistCoef.y, lights[i]->attenDistCoef.z);
            GXLoadLightObjImm(&lightObj, lightid_tbl[i]);
            attnFn = GX_AF_SPOT;
        } else if (light->flags & LIGHT_SPOT) {
            MTXRotRad(rotX, 'x', MTXDegToRad(light->rotation.x));
            MTXRotRad(rotY, 'y', MTXDegToRad(lights[i]->rotation.y));
            MTXRotRad(rotZ, 'z', MTXDegToRad(lights[i]->rotation.z));
            MTXConcat(rotZ, rotY, rotY);
            MTXConcat(rotY, rotX, rotX);
            MTXMultVec(rotX, &dir, &dir);
            VECScale(&dir, &dir, -1048576.0f);
            VECAdd(&lights[i]->position, &dir, &pos);
            MTXMultVec(camGetCurPtr()->view, &pos, &pos);
            GXInitLightPos(&lightObj, pos.x, pos.y, pos.z);
            GXInitLightColor(&lightObj, lights[i]->color);
            GXInitLightAttn(&lightObj, lights[i]->attenAngle, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
            GXLoadLightObjImm(&lightObj, lightid_tbl[i]);
        } else if (light->flags & LIGHT_DIRECTIONAL) {
            MTXMultVec(camGetCurPtr()->view, &light->position, &pos);
            MTXRotRad(rotX, 'x', MTXDegToRad(lights[i]->rotation.x));
            MTXRotRad(rotY, 'y', MTXDegToRad(lights[i]->rotation.y));
            MTXRotRad(rotZ, 'z', MTXDegToRad(lights[i]->rotation.z));
            MTXConcat(rotZ, rotY, rotY);
            MTXConcat(rotY, rotX, rotX);
            MTXMultVec(rotX, &dir, &dir);
            MTXMultVecSR(camGetCurPtr()->view, &dir, &dir);
            GXInitLightPos(&lightObj, pos.x, pos.y, pos.z);
            GXInitLightDir(&lightObj, dir.x, dir.y, dir.z);
            GXInitLightSpot(&lightObj, lights[i]->spotAngle / 2, GX_SP_SHARP);
            GXInitLightDistAttn(&lightObj, 1000.0f, 0.5f, GX_DA_OFF);
            GXInitLightColor(&lightObj, lights[i]->color);
            GXLoadLightObjImm(&lightObj, lightid_tbl[i]);
            attnFn = GX_AF_SPOT;
        }
        lightMask |= lightid_tbl[i];
    }

#ifdef TARGET_PORT
    if (lightsOnly) {
        return;
    }
#endif
    light = lightGetAmbient();
    if (light) {
        ambient = light->color;
    } else {
        ambient = ambColor;
    }
    GXSetNumChans(1);
    GXSetChanAmbColor(GX_COLOR0A0, ambient);
    GXSetChanMatColor(GX_COLOR0A0, mat->color);
    switch (mat->lightMode) {
        case 0:
            GXSetChanCtrl(GX_COLOR0, count > 0, GX_SRC_REG, GX_SRC_REG, lightMask, GX_DF_CLAMP, (GXAttnFn)attnFn);
            GXSetChanCtrl(GX_ALPHA0, GX_FALSE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
            break;
        case 1:
            GXSetChanCtrl(GX_COLOR0, count > 0, GX_SRC_REG, GX_SRC_VTX, lightMask, GX_DF_CLAMP, (GXAttnFn)attnFn);
            GXSetChanCtrl(GX_ALPHA0, GX_FALSE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
            break;
    }

    for (i = mat->samplerCount - 1; i >= 0; i--) {
        sampler = mat->samplers[i];
        wp = mapGetWork();
        k = mapSearchTexName(wp->entries[obj->groupIndex].textureTable, sampler->tex->name);
        desc = TEXGet(wp->entries[obj->groupIndex].tpl, k);
        if (desc->textureHeader->minLOD == desc->textureHeader->maxLOD) {
            mip = GX_FALSE;
        } else {
            mip = GX_TRUE;
        }
        GXInitTexObj(&texObj, desc->textureHeader->data, desc->textureHeader->width, desc->textureHeader->height, (GXTexFmt)desc->textureHeader->format,
                     (GXTexWrapMode)texwrap_tbl[sampler->wrapS], (GXTexWrapMode)texwrap_tbl[sampler->wrapT],
                     mip);
        GXInitTexObjLOD(&texObj, GX_LINEAR, GX_LINEAR, desc->textureHeader->minLOD, desc->textureHeader->maxLOD, desc->textureHeader->LODBias, GX_FALSE, desc->textureHeader->edgeLODEnable, GX_ANISO_1);
        GXLoadTexObj(&texObj, (GXTexMapID)texIdx);
        texIdx++;
    }
    mapSetMaterialTev(mat->samplerCount, mat->tevMode ? *mat->tevMode : 0, obj->flags, obj->modelWorldMtx);
}

/**
 * Sets the ambient colour used with the paper light for models (mapSetMaterialLight flag 1);
 * mot_slit sets it for Mario's Paper Mode.
 */
void mapSetPaperAmbColor(GXColor* color) {
    paper_ambient = *color;
}

/** Resets the paper ambient colour to grey 0x70; done on every map load and by mot_slit. */
void mapResetPaperAmbColor(void) {
    paper_ambient = (GXColor){0x70, 0x70, 0x70, 0xFF};
}

/** Resets the paper-craft light's ambient colour to grey 0x70; done on every map load. */
static inline void mapResetPaperCraftAmbColor(void) {
    paperCraft_ambient = (GXColor){0x70, 0x70, 0x70, 0xFF};
}

/**
 * Sets up the GX lighting channel for an animdrv model at position:
 * flags 1 and 0x10 add the paper light, 8 the paper-craft light, 2 the nearest character lights;
 * flag 4 lights a white material colour instead of the vertex colours. Fog is turned off.
 */
void mapSetMaterialLight(s32 flags, Vec position) {
    GXColor matColor = {0xFF, 0xFF, 0xFF, 0xFF};
    GXColor ambColor = {0x00, 0x00, 0x00, 0xFF};
    s32 count;
    u32 lightMask;
    u32 paper;
    s32 attnFn;
    s32 i;
    u32 paperCraft;
    LightEntry* light;
    GXLightObj lightObj;
    Mtx rotX, rotY, rotZ;
    LightEntry* lights[8];
    GXColor ambient;
    Vec pos;

#ifdef TARGET_PORT
    // npcmemo: with none of the light flags set (and no character light for the character flag) the channel is unlit and
    // the function reads the flags and the character ambient colour alone. A lit channel reads the light objects, their
    // positions, the camera matrix and (character lights) the position: never memoized.
    u32 port_memo_key[2];
    int port_memo = GXMEMO_OFF;
    int port_memo_kind = GXMEMO_CHAN;
    if (!(flags & (ANIM_MATERIAL_LIGHT_PAPER | ANIM_MATERIAL_LIGHT_PAPER_CRAFT | ANIM_MATERIAL_LIGHT_PAPER_NO_AMB)) &&
        !((flags & ANIM_MATERIAL_LIGHT_CHARA) && lightCheckCharaLight())) {
        LightEntry* port_amb = lightGetCharaAmbient();
        GXColor port_c = port_amb ? port_amb->color : ambColor;
        port_memo_key[0] = (u32)flags;
        port_memo_key[1] = (u32)port_c.r << 24 | (u32)port_c.g << 16 | (u32)port_c.b << 8 | (u32)port_c.a;
        port_memo_kind = (flags & ANIM_MATERIAL_LIGHT_NO_VTX_COLOR) ? GXMEMO_CHAN_MAT : GXMEMO_CHAN;
        port_memo = gx_memo_enter(port_memo_kind, port_memo_key, 2);
        if (port_memo == GXMEMO_SKIP) {
            return;
        }
    }
#endif
    count = 0;
    attnFn = GX_AF_NONE;
    paper = flags & ANIM_MATERIAL_LIGHT_PAPER;
    if (paper) {
        lights[0] = lightGetPaper();
        count = 1;
    }
    paperCraft = flags & ANIM_MATERIAL_LIGHT_PAPER_CRAFT;
    if (paperCraft) {
        lights[count] = lightGetPaperCraft();
        count++;
    }
    if (flags & ANIM_MATERIAL_LIGHT_PAPER_NO_AMB) {
        lights[count] = lightGetPaper();
        count++;
    }
    if ((flags & ANIM_MATERIAL_LIGHT_CHARA) && lightCheckCharaLight() && count < 8) {
        count += lightGetNearObj(&position, &lights[count], 8 - count, LIGHT_CHARA);
    }
    if (flags & (ANIM_MATERIAL_LIGHT_PAPER | ANIM_MATERIAL_LIGHT_PAPER_CRAFT | ANIM_MATERIAL_LIGHT_PAPER_NO_AMB)) {
        if (count == 1) {
            if (paper) {
                ambColor = paper_ambient;
            } else if (paperCraft) {
                ambColor = paperCraft_ambient;
            } else {
                ambColor = (GXColor){0x00, 0x00, 0x00, 0xFF};
            }
        } else {
            count = lightGetNearObj(&position, lights, 8, LIGHT_CHARA);
        }
    }

    lightMask = 0;
    for (i = 0; i < count; i++) {
        Vec dir = {0.0f, 0.0f, -1.0f};

        light = lights[i];
        if (light->flags & LIGHT_POINT) {
            MTXMultVec(camGetCurPtr()->view, &light->position, &pos);
            GXInitLightPos(&lightObj, pos.x, pos.y, pos.z);
            GXInitLightColor(&lightObj, lights[i]->color);
            if (lights[i]->flags & LIGHT_NO_DIST_ATTEN) {
                GXInitLightAttn(&lightObj, lights[i]->attenAngle, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
            } else {
                GXInitLightAttn(&lightObj, lights[i]->attenAngle, 0.0f, 0.0f, lights[i]->attenDistCoef.x, lights[i]->attenDistCoef.y, lights[i]->attenDistCoef.z);
                attnFn = GX_AF_SPOT;
            }
            GXLoadLightObjImm(&lightObj, lightid_tbl[i]);
        } else if (light->flags & LIGHT_SPOT) {
            MTXRotRad(rotX, 'x', MTXDegToRad(light->rotation.x));
            MTXRotRad(rotY, 'y', MTXDegToRad(lights[i]->rotation.y));
            MTXRotRad(rotZ, 'z', MTXDegToRad(lights[i]->rotation.z));
            MTXConcat(rotZ, rotY, rotY);
            MTXConcat(rotY, rotX, rotX);
            MTXMultVec(rotX, &dir, &dir);
            VECScale(&dir, &dir, -1048576.0f);
            VECAdd(&lights[i]->position, &dir, &pos);
            MTXMultVec(camGetCurPtr()->view, &pos, &pos);
            GXInitLightPos(&lightObj, pos.x, pos.y, pos.z);
            GXInitLightColor(&lightObj, lights[i]->color);
            GXLoadLightObjImm(&lightObj, lightid_tbl[i]);
        } else if (light->flags & LIGHT_DIRECTIONAL) {
            MTXMultVec(camGetCurPtr()->view, &light->position, &pos);
            MTXRotRad(rotX, 'x', MTXDegToRad(lights[i]->rotation.x));
            MTXRotRad(rotY, 'y', MTXDegToRad(lights[i]->rotation.y));
            MTXRotRad(rotZ, 'z', MTXDegToRad(lights[i]->rotation.z));
            MTXConcat(rotZ, rotY, rotY);
            MTXConcat(rotY, rotX, rotX);
            MTXMultVec(rotX, &dir, &dir);
            MTXMultVecSR(camGetCurPtr()->view, &dir, &dir);
            GXInitLightPos(&lightObj, pos.x, pos.y, pos.z);
            GXInitLightDir(&lightObj, dir.x, dir.y, dir.z);
            {
                f32 ang = lights[i]->spotAngle;
                ang *= 0.5f;
                GXInitLightSpot(&lightObj, ang, GX_SP_SHARP);
            }
            GXInitLightDistAttn(&lightObj, 1000.0f, 0.5f, GX_DA_OFF);
            GXInitLightColor(&lightObj, lights[i]->color);
            GXLoadLightObjImm(&lightObj, lightid_tbl[i]);
            attnFn = GX_AF_SPOT;
        }
        lightMask |= lightid_tbl[i];
    }

    light = lightGetCharaAmbient();
    if (light) {
        ambient = light->color;
    } else {
        ambient = ambColor;
    }
    GXSetFog(GX_FOG_NONE, 0.0f, 0.0f, 0.0f, 0.0f, matColor);
    GXSetNumChans(1);
    GXSetChanAmbColor(GX_COLOR0A0, ambient);
    if (flags & ANIM_MATERIAL_LIGHT_NO_VTX_COLOR) {
        GXSetChanMatColor(GX_COLOR0A0, matColor);
        GXSetChanCtrl(GX_COLOR0, count > 0, GX_SRC_REG, GX_SRC_REG, lightMask, GX_DF_CLAMP, (GXAttnFn)attnFn);
        GXSetChanCtrl(GX_ALPHA0, GX_FALSE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_CLAMP, GX_AF_NONE);
    } else {
        GXSetChanCtrl(GX_COLOR0, count > 0, GX_SRC_REG, GX_SRC_VTX, lightMask, GX_DF_CLAMP, (GXAttnFn)attnFn);
        GXSetChanCtrl(GX_ALPHA0, GX_FALSE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT_NULL, GX_DF_CLAMP, GX_AF_NONE);
    }
#ifdef TARGET_PORT
    if (port_memo == GXMEMO_RUN) {
        gx_memo_leave(port_memo_kind, port_memo_key, 2);
    }
#endif
}

/** Vertex formats of map geometry (float positions, normals and texture coordinates, RGBA8 colours). */
const GXVtxAttrFmtList attr_fmt[12] = {
    { GX_VA_POS, GX_POS_XYZ, GX_F32, 0 },
    { GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0 },
    { GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0 },
    { GX_VA_TEX0, GX_TEX_ST, GX_F32, 0 },
    { GX_VA_TEX1, GX_TEX_ST, GX_F32, 0 },
    { GX_VA_TEX2, GX_TEX_ST, GX_F32, 0 },
    { GX_VA_TEX3, GX_TEX_ST, GX_F32, 0 },
    { GX_VA_TEX4, GX_TEX_ST, GX_F32, 0 },
    { GX_VA_TEX5, GX_TEX_ST, GX_F32, 0 },
    { GX_VA_TEX6, GX_TEX_ST, GX_F32, 0 },
    { GX_VA_TEX7, GX_TEX_ST, GX_F32, 0 },
    { GX_VA_NULL, GX_POS_XY, GX_U8, 0 },
};

/**
 * Sends the mesh's geometry to GX: older map files as indexed float triangle strips written vertex by vertex,
 * ver1.02 files as packed s16 vertex arrays and the file's display lists.
 */
static void mapSetPolygon(MapObject* obj, MapFileMesh* mesh) {
    MapWork* wp;
    void* pos;
    void* nrm;
    s32 texCount;
    MapVcdTable* vcd;

    int i;
    int j;
    int k;
    MapRawDL* dl;
    MapVtxRec* v;

    wp = mapGetWork();
    vcd = mesh->vcdTable;
    pos = vcd->positions->data;
    nrm = vcd->normals->data;
    texCount = vcd->texCount;

    GXSetCullMode(culling[obj->joints->drawMode->cullMode]);
    if (!(wp->entries[obj->groupIndex].flags & MAPENT_FLAG_VER_1_02)) {
        GXClearVtxDesc();
        GXSetVtxAttrFmtv(GX_VTXFMT0, attr_fmt);
        GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
        GXSetArray(GX_VA_POS, pos, 12);
        GXSetVtxDesc(GX_VA_NRM, GX_INDEX16);
        GXSetArray(GX_VA_NRM, nrm, 12);
        GXSetVtxDesc(GX_VA_CLR0, GX_INDEX16);
        GXSetArray(GX_VA_CLR0, mesh->vcdTable->colors[0]->data, 4);
        for (i = 0; i < texCount; i++) {
            GXSetVtxDesc(GX_VA_TEX0 + i, GX_INDEX16);
            GXSetArray(GX_VA_TEX0 + i, mesh->vcdTable->texCoords[i]->data, 8);
        }
        for (i = 0; i < mesh->displayListCount; i++) {
            dl = mesh->displayLists.normalLists[i];
            GXBegin(GX_TRIANGLESTRIP, GX_VTXFMT0, (u16)dl->count);
            for (j = 0; j < dl->count; j++) {
                v = &dl->vtx[j];
                GXPosition1x16(v->pos);
                GXNormal1x16(v->nrm);
                GXColor1x16(v->clr);
                for (k = 0; k < texCount; k++) {

                    GXTexCoord1x16(v->tex[k] != -1 ? (u16)v->tex[k] : 0);
                }
            }
        }
    } else {
        u32 mask = mesh->elementMask;
        GXClearVtxDesc();
        GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_S16, (u8)wp->entries[obj->groupIndex].vcdTable->posFrac);
        GXSetArray(GX_VA_POS, pos, 6);
        GXSetVtxDesc(GX_VA_NRM, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_S8, 6);
        GXSetArray(GX_VA_NRM, nrm, 3);
        for (i = 0; i < 2; i++) {
            if (!(mask & (1 << (i + 2)))) {
                break;
            }
            GXSetVtxDesc(GX_VA_CLR0, GX_INDEX16);
            GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
            GXSetArray(GX_VA_CLR0, mesh->vcdTable->colors[i]->data, 4);
        }
        for (i = 0; i < 8; i++) {
            if (!(mask & (1 << (i + 4)))) {

                break;
            }
            GXSetVtxDesc(GX_VA_TEX0 + i, GX_INDEX16);
            GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0 + i, GX_TEX_ST, GX_S16, (u8)wp->entries[obj->groupIndex].vcdTable->texFrac[i]);
            GXSetArray(GX_VA_TEX0 + i, mesh->vcdTable->texCoords[i]->data, 4);
        }
        for (i = 0; i < mesh->displayListCount; i++) {
            GXCallDisplayList((void*)mesh->displayLists.packedLists[i].offset, mesh->displayLists.packedLists[i].size);
        }
    }
}

/** Sets the GX vertex descriptors, formats and arrays for a ver1.02 packed mesh, ahead of calling its display lists. */
static void mapSetPolygonVtxDesc(MapObject* obj, MapFileMesh* mesh) {

    MapWork* wp;
    u32 mask;
    MapVcdTable* vcd;
    void* pos;
    void* nrm;
    int i;

    wp = mapGetWork();

    vcd = mesh->vcdTable;
    mask = mesh->elementMask;
    pos = vcd->positions->data;
    nrm = vcd->normals->data;
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_S16, (u8)wp->entries[obj->groupIndex].vcdTable->posFrac);
    GXSetArray(GX_VA_POS, pos, 6);
    GXSetVtxDesc(GX_VA_NRM, GX_INDEX16);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_S8, 6);
    GXSetArray(GX_VA_NRM, nrm, 3);
    for (i = 0; i < 2; i++) {
        if (!(mask & (1 << (i + 2)))) {
            break;
        }
        GXSetVtxDesc(GX_VA_CLR0, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
        GXSetArray(GX_VA_CLR0, mesh->vcdTable->colors[i]->data, 4);
    }
    for (i = 0; i < 8; i++) {
        if (!(mask & (1 << (i + 4)))) {
            break;
        }
        GXSetVtxDesc(GX_VA_TEX0 + i, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0 + i, GX_TEX_ST, GX_S16, (u8)wp->entries[obj->groupIndex].vcdTable->texFrac[i]);
        GXSetArray(GX_VA_TEX0 + i, mesh->vcdTable->texCoords[i]->data, 4);
    }
}

/** Depth-first search of the joint tree (children, then later siblings) for the joint called name. */
static MapFileJoint* mapSearchDmdJointSub(MapFileJoint* joint, const char* name) {
    MapFileJoint* found;

    if (!strcmp(joint->name, name)) {
        return joint;
    }
    if (joint->child) {
        found = mapSearchDmdJointSub(joint->child, name);
        if (found) {
            return found;
        }
    }
    if (joint->next) {
        found = mapSearchDmdJointSub(joint->next, name);
        if (found) {
            return found;
        }
    }
    return NULL;
}

/**
 * Depth-first search by full path: matches name against the joint's "|"-separated path from the root (prefix
 * plus its name).
 */
static MapFileJoint* mapSearchDmdJointSub2(MapFileJoint* joint, const char* name, const char* prefix) {
    MapFileJoint* found;
    char path[256];

    strcpy(path, prefix);
    strcat(path, joint->name);
    if (!strcmp(path, name)) {
        return joint;
    }
    if (joint->child) {
        strcat(path, "|");
        found = mapSearchDmdJointSub2(joint->child, name, path);
        if (found) {
            return found;
        }
    }
    if (joint->next) {
        found = mapSearchDmdJointSub2(joint->next, name, prefix);
        if (1) {
            if (found) {
                return found;
            }
        }
    }
    return NULL;
}

/**
 * The joint called name in the tree under joint;
 * a name starting with "|" is a full path ("|a|b"), anything else a plain joint name.
 * Used to find the map and hit roots named in the information chunk.
 */
MapFileJoint* mapSearchDmdJoint(MapFileJoint* joint, const char* name) {
    if ((s32)name[0] != '|') {
        return mapSearchDmdJointSub(joint, name);
    }
    return mapSearchDmdJointSub2(joint, name, "|");
}

/**
 * The map object of the active group whose joint is called name, or NULL;
 * the lookup behind the map object script helpers.
 */
MapObject* mapGetMapObj(const char* name) { // 1:1
    MapWork* wp;
    MapEntry* entry;
    int j;
    int i;
    MapObject* object;

    wp = mapGetWork();
    if (!name) {
        return 0;
    }
#ifdef TARGET_PORT
    if (port_nameidx_on()) { // mapnameidx (or gamecnt's probe counts): port3ds/game/nameidx.c
        return portMapGetMapObj(wp, name, __builtin_return_address(0));
    }
#endif
    for (i = 0; i < wp->entries[0].count; i++) {
        entry = &wp->entries[i];
        object = entry->objects;
        for (j = 0; j < entry->numJoints; j++, object++) {
            if (!strcmp(object->joints->name, name)) {
                return object;
            }
        }
    }
    return 0;
}

/**
 * Sets flags (MAPOBJ_FLAG_*) on the map object name only, logging a map error if it does not exist.
 * Retail versions do not set the display-list flag on an object that has no display list.
 */
void mapObjFlagOn(const char* name, u32 flags) {
    MapObject* obj = mapGetMapObj(name);

    if (!obj) {
        error_data[error_count].type = 0;
        strncpy(error_data[error_count].name, name, sizeof(error_data[0].name) - 1);
        error_flag = TRUE;
        error_count++;
        error_count %= 32;
        return;
    }
#if VERSION <= VERSION_DEMO_JP
    obj->flags |= flags;
#else
    if (!(flags & MAPOBJ_FLAG_DISPLAY_LIST) || obj->displayListSize[0]) {
        obj->flags |= flags;
    }
#endif
}

/** Clears flags (MAPOBJ_FLAG_*) on the map object name only, logging a map error if it does not exist. */
void mapObjFlagOff(const char* name, u32 flags) {
    MapObject* obj = mapGetMapObj(name);

    if (!obj) {
        error_data[error_count].type = 0;
        strncpy(error_data[error_count].name, name, sizeof(error_data[0].name) - 1);
        error_flag = TRUE;
        error_count++;
        error_count %= 32;
        return;
    }
    obj->flags &= ~flags;
}

/**
 * Sets flags on obj and its whole subtree, and its later siblings when doNext;
 * retail versions skip the display-list flag on objects without a display list.
 */
static void mapFlgOn(MapObject* obj, u32 flags, BOOL doNext) {
#if VERSION <= VERSION_DEMO_JP
    obj->flags |= flags;
#else
    if (!(flags & MAPOBJ_FLAG_DISPLAY_LIST) || obj->displayListSize[0]) {
        obj->flags |= flags;
    }
#endif
    if (obj->child) {
        mapFlgOn(obj->child, flags, TRUE);
    }
    if (doNext && obj->next) {
        mapFlgOn(obj->next, flags, TRUE);
    }
}

/** Clears flags on obj and its whole subtree, and its later siblings when doNext. */
static void mapFlgOff(MapObject* obj, u32 flags, BOOL doNext) {
    obj->flags &= ~flags;
    if (obj->child) {
        mapFlgOff(obj->child, flags, TRUE);
    }
    if (doNext && obj->next) {
        mapFlgOff(obj->next, flags, TRUE);
    }
}

/** Sets flags on the map object name and everything under it, logging a map error if it does not exist. */
void mapGrpFlagOn(const char* name, u32 flags) {
    MapObject* obj = mapGetMapObj(name);

    if (!obj) {
        error_data[error_count].type = 0;
        strncpy(error_data[error_count].name, name, sizeof(error_data[0].name) - 1);
        error_flag = TRUE;
        error_count++;
        error_count %= 32;
        return;
    }
    mapFlgOn(obj, flags, FALSE);
}

/** Clears flags on the map object name and everything under it, logging a map error if it does not exist. */
void mapGrpFlagOff(const char* name, u32 flags) {
    MapObject* obj = mapGetMapObj(name);

    if (!obj) {
        error_data[error_count].type = 0;
        strncpy(error_data[error_count].name, name, sizeof(error_data[0].name) - 1);
        error_flag = TRUE;
        error_count++;
        error_count %= 32;
        return;
    }
    mapFlgOff(obj, flags, FALSE);
}

/**
 * Assigns offscreen buffer id to obj and its subtree (and later siblings when doNext),
 * setting the offscreen flag 0x80, or clearing it for id -1.
 */
static void _setOffScrnId(MapObject* obj, s32 id, BOOL doNext) {
    obj->offscreenId = id;
    if (id != -1) {
        obj->flags |= MAPOBJ_FLAG_OFFSCREEN;
    } else {
        obj->flags &= ~MAPOBJ_FLAG_OFFSCREEN;
    }
    if (obj->child) {
        _setOffScrnId(obj->child, id, TRUE);
    }
    if (doNext && obj->next) {
        _setOffScrnId(obj->next, id, TRUE);
    }
}

/** Makes the map object name also draw into the offscreen buffer called offscreen (evt_map). */
void mapObjSetOffScreen(const char* name, const char* offscreen) {
    MapObject* obj;
    MapObject* object;
    int i;
    int j;
    MapWork* wp;
    MapEntry* entry;

    // the search exits through `done` (an inline helper returning the object, or a flag, changes the code)
    wp = &mapWork[activeGroup];
    if (!name) {
        obj = NULL;
        goto done;
    }
    entry = &wp->entries[0];
    for (i = 0; i < wp->entries[0].count; entry++, i++) {
        object = entry->objects;
        for (j = 0; j < entry->numJoints; j++, object++) {
            if (!strcmp(object->joints->name, name)) {
                obj = object;
                goto done;
            }
        }
    }
    obj = NULL;
done:
    // BUG: an unknown name leaves obj NULL and the two stores below write near address 0
    obj->offscreenId = offscreenNameToId(offscreen);
    obj->flags |= MAPOBJ_FLAG_OFFSCREEN;
}

/**
 * Makes the map object name and everything under it also draw into the offscreen buffer called offscreen
 * (evt_map, evt_cloud).
 */
void mapGrpSetOffScreen(const char* name, const char* offscreen) {
    MapObject* obj = mapGetMapObj(name);
    s32 id = offscreenNameToId(offscreen);

    _setOffScrnId(obj, id, FALSE);
}

/** Stops the map object name drawing into an offscreen buffer; crashes on an unknown name. */
void mapObjClearOffScreen(const char* name) {
    MapObject* obj = mapGetMapObj(name);

    obj->offscreenId = -1;
    obj->flags &= ~MAPOBJ_FLAG_OFFSCREEN;
}

/** Stops the map object name and everything under it drawing into an offscreen buffer. */
void mapGrpClearOffScreen(const char* name) {
    MapObject* obj = mapGetMapObj(name);

    _setOffScrnId(obj, -1, FALSE);
}

/**
 * Adds a rotation (degrees, applied z, y, x) to the script transform of the map object name,
 * which then follows its world matrix; the transform restarts from identity
 * unless a change is still pending this frame. Used by evt_map and battle stage objects.
 */
void mapObjRotate(const char* name, f32 x, f32 y, f32 z) {
    MapObject* obj = mapGetMapObj(name);
    Mtx rotX, rotY, rotZ;

    if (obj) {
        if (!(obj->flags & MAPOBJ_FLAG_MTX_DIRTY)) {
            MTXIdentity(obj->transformMtx);
        }
        MTXRotRad(rotX, 'x', MTXDegToRad(x));
        MTXRotRad(rotY, 'y', MTXDegToRad(y));
        MTXRotRad(rotZ, 'z', MTXDegToRad(z));
        if (1) {
            MTXConcat(obj->transformMtx, rotZ, obj->transformMtx);
            MTXConcat(obj->transformMtx, rotY, obj->transformMtx);
            MTXConcat(obj->transformMtx, rotX, obj->transformMtx);
        }
        obj->flags |= MAPOBJ_FLAG_TRANSFORM_MTX;
        obj->flags |= MAPOBJ_FLAG_MTX_DIRTY;
    }
}

/**
 * Adds a translation in world units to the script transform of the map object name (divided by the map's x10
 * scale); the transform restarts from identity unless a change is still pending this frame.
 */
void mapObjTranslate(const char* name, f32 x, f32 y, f32 z) {
    MapObject* obj = mapGetMapObj(name);
    Mtx trans;

    if (obj) {
        if (!(obj->flags & MAPOBJ_FLAG_MTX_DIRTY)) {
            MTXIdentity(obj->transformMtx);
        }
        MTXTrans(trans, x / 10.0f, y / 10.0f, z / 10.0f);
        MTXConcat(obj->transformMtx, trans, obj->transformMtx);
        obj->flags |= MAPOBJ_FLAG_TRANSFORM_MTX;
        obj->flags |= MAPOBJ_FLAG_MTX_DIRTY;
    }
}

/**
 * Adds a scale to the script transform of the map object name;
 * the transform restarts from identity unless a change is still pending this frame.
 */
void mapObjScale(const char* name, f32 x, f32 y, f32 z) {
    MapObject* obj = mapGetMapObj(name);
    Mtx scale;

    if (obj) {
        if (!(obj->flags & MAPOBJ_FLAG_MTX_DIRTY)) {
            MTXIdentity(obj->transformMtx);
        }
        MTXScale(scale, x, y, z);
        MTXConcat(obj->transformMtx, scale, obj->transformMtx);
        obj->flags |= MAPOBJ_FLAG_TRANSFORM_MTX;
        obj->flags |= MAPOBJ_FLAG_MTX_DIRTY;
    }
}

/**
 * Adds the world-space centre of each leaf object under obj (and its later siblings when doNext) to *sum,
 * counting them in *count.
 */
static void mapObjGetPosSub(MapObject* obj, Vec* sum, s32* count, BOOL doNext) {
    Vec pos;

    if (obj->child) {
        mapObjGetPosSub(obj->child, sum, count, TRUE);
    } else {
        MTXMultVec(obj->modelWorldMtx, &obj->center, &pos);
        VECAdd(sum, &pos, sum);
        (*count)++;
    }
    if (doNext && obj->next) {
        mapObjGetPosSub(obj->next, sum, count, TRUE);
    }
}

/**
 * World position of the map object name: the average centre of the leaf objects under it,
 * or the origin if it does not exist. Used by evt_map, evt_shop, evt_movefloor and others.
 */
void mapObjGetPos(const char* name, Vec* pos) {
    s32 count = 0;
    Vec sum = {0.0f, 0.0f, 0.0f};
    MapObject* obj = mapGetMapObj(name);

    if (!obj) {
        *pos = (Vec){0.0f, 0.0f, 0.0f};
        return;
    }
    mapObjGetPosSub(obj, &sum, &count, FALSE);
    VECScale(&sum, pos, 1.0f / count);
}

/** Sets the active map's fog type (index into fog_type), start, end and colour; mapFogOn turns it on. */
void mapSetFog(s32 type, f32 start, f32 end, GXColor color) {
    MapWork* wp = &mapWork[activeGroup];

    wp->entries[0].fogType = type;
    wp->entries[0].fogStart = start;
    wp->entries[0].fogEnd = end;
    wp->entries[0].fogColor = color;
}

/** Reads back the active map's fog type, start, end and colour. */
void mapGetFog(s32* type, f32* start, f32* end, GXColor* color) {
    MapWork* wp = &mapWork[activeGroup];

    *type = wp->entries[0].fogType;
    *start = wp->entries[0].fogStart;
    *end = wp->entries[0].fogEnd;
    *color = wp->entries[0].fogColor;
}

/** Turns the active map's fog on. */
void mapFogOn(void) {
    mapGetWork()->entries[0].flags |= MAPENT_FLAG_FOG;
}

/** Turns the active map's fog off. */
void mapFogOff(void) {
    mapGetWork()->entries[0].flags &= ~MAPENT_FLAG_FOG;
}

/**
 * Sets and enables the map-wide blend colour, which tints
 * and fades every map object that does not opt out (flag 0x800); evt_map.
 */
void mapSetBlend(GXColor color) {
    MapWork* wp = &mapWork[activeGroup];

    wp->entries[0].blend = color;
    wp->entries[0].flags |= MAPENT_FLAG_BLEND;
}

/**
 * Sets and enables the second map-wide blend colour, applied like mapSetBlend to objects without flag 0x1000;
 * evt_map.
 */
void mapSetBlend2(GXColor color) {
    MapWork* wp = &mapWork[activeGroup];

    wp->entries[0].blend2 = color;
    wp->entries[0].flags |= MAPENT_FLAG_BLEND2;
}

/** The map-wide blend colour, or white when it is off. */
void mapGetBlend(GXColor* color) {
    MapWork* wp = &mapWork[activeGroup];

    if (wp->entries[0].flags & MAPENT_FLAG_BLEND) {
        *color = wp->entries[0].blend;
    } else {
        *color = (GXColor){0xFF, 0xFF, 0xFF, 0xFF};
    }
}

/** The second map-wide blend colour, or white when it is off. */
void mapGetBlend2(GXColor* color) {
    MapWork* wp = &mapWork[activeGroup];

    if (wp->entries[0].flags & MAPENT_FLAG_BLEND2) {
        *color = wp->entries[0].blend2;
    } else {
        *color = (GXColor){0xFF, 0xFF, 0xFF, 0xFF};
    }
}

/** Turns the map-wide blend colour off. */
void mapBlendOff(void) {
    mapGetWork()->entries[0].flags &= ~MAPENT_FLAG_BLEND;
}

/** Turns the second map-wide blend colour off. */
void mapBlendOff2(void) {
    mapGetWork()->entries[0].flags &= ~MAPENT_FLAG_BLEND2;
}

/**
 * Tints the map object name by color, alpha included (flag 0x40);
 * objects with alpha below 255 draw translucent and at 0 not at all.
 */
void mapObjSetColor(const char* name, GXColor* color) {
    MapObject* obj = mapGetMapObj(name);

    if (obj) {
        obj->color = *color;
        obj->flags |= MAPOBJ_FLAG_COLOR_ALPHA;
    }
}

/** Sets the tint colour and flag 0x40 on obj, its subtree and, when doNext, its later siblings. */
static void setColor(MapObject* obj, GXColor color, BOOL doNext) {
    if (obj) {
        obj->color = color;
        obj->flags |= MAPOBJ_FLAG_COLOR_ALPHA;
        if (obj->child) {
            setColor(obj->child, color, TRUE);
        }
        if (doNext && obj->next) {
            setColor(obj->next, color, TRUE);
        }
    }
}

/** Tints the map object name and everything under it by color (see mapObjSetColor). */
void mapGrpSetColor(const char* name, GXColor color) {
    setColor(mapGetMapObj(name), color, FALSE);
}

/** Stores the texture for the projected texture stage of objects with flag 0x400; no callers in the tree. */
void mapSetProjTexObj(GXTexObj* obj, void* imgRef) {
    projTexObj = *obj;
    projTexImgRef = imgRef;
}

/** Stores the projection matrix for the projected texture stage of objects with flag 0x400; no callers in the tree. */
void mapSetProjMtx(Mtx mtx) {
    MTXCopy(mtx, projMtx);
}

/**
 * Prepares a cubic spline through the n points pts for spline_getvalue:
 * t gets each point's parameter (cumulative distance normalised to 0..1) and out the second-derivative table.
 * Used by evt_sub.
 */
void spline_maketable(s32 n, Vec* pts, f32* t, Vec* out) {
    f32* h;
    Vec* w;
    s32 i;
    f32 dx, dy, dz;
    f32 ax, ay, az;

    h = _mapAlloc(n * sizeof(f32));
    w = _mapAlloc(n * sizeof(Vec));
    t[0] = 0.0f;
    for (i = 1; i < n; i++) {
        dx = pts[i].x - pts[i - 1].x;
        dy = pts[i].y - pts[i - 1].y;
        dz = pts[i].z - pts[i - 1].z;
        t[i] = t[i - 1] + sqrtf(dx * dx + dy * dy + dz * dz);
    }
    for (i = 1; i < n; i++) {
        t[i] /= t[n - 1];
    }
    out[0].x = 0.0f;
    out[0].y = 0.0f;
    out[0].z = 0.0f;
    out[n - 1].x = 0.0f;
    out[n - 1].y = 0.0f;
    out[n - 1].z = 0.0f;
    for (i = 0; i < n - 1; i++) {
        h[i] = t[i + 1] - t[i];
        if (h[i] == 0.0f) {
            h[i] = 0.0001f;
        }
        w[i + 1].x = (pts[i + 1].x - pts[i].x) / h[i];
        w[i + 1].y = (pts[i + 1].y - pts[i].y) / h[i];
        w[i + 1].z = (pts[i + 1].z - pts[i].z) / h[i];
    }
    out[1].x = w[2].x - w[1].x;
    out[1].y = w[2].y - w[1].y;
    out[1].z = w[2].z - w[1].z;
    w[1].x = 2.0f * (t[2] - t[0]);
    w[1].y = 2.0f * (t[2] - t[0]);
    w[1].z = 2.0f * (t[2] - t[0]);
    for (i = 1; i < n - 2; i++) {
        ax = h[i] / w[i].x;
        ay = h[i] / w[i].y;
        az = h[i] / w[i].z;
        out[i + 1].x = (w[i + 2].x - w[i + 1].x) - ax * out[i].x;
        out[i + 1].y = (w[i + 2].y - w[i + 1].y) - ay * out[i].y;
        out[i + 1].z = (w[i + 2].z - w[i + 1].z) - az * out[i].z;
        w[i + 1].x = 2.0f * (t[i + 2] - t[i]) - ax * h[i];
        w[i + 1].y = 2.0f * (t[i + 2] - t[i]) - ay * h[i];
        w[i + 1].z = 2.0f * (t[i + 2] - t[i]) - az * h[i];
    }
    out[n - 2].x -= h[n - 2] * out[n - 1].x;
    out[n - 2].y -= h[n - 2] * out[n - 1].y;
    out[n - 2].z -= h[n - 2] * out[n - 1].z;
    for (i = n - 2; i > 0; i--) {
        out[i].x = (out[i].x - h[i] * out[i + 1].x) / w[i].x;
        out[i].y = (out[i].y - h[i] * out[i + 1].y) / w[i].y;
        out[i].z = (out[i].z - h[i] * out[i + 1].z) / w[i].z;
    }
    _mapFree(w);
    _mapFree(h);
}

/**
 * Point at parameter t (0..1) on the spline through the n points pts,
 * from the ts and tbl tables of spline_maketable; straight line for two points.
 */
void spline_getvalue(Vec* out, f32 t, s32 n, Vec* pts, f32* ts, Vec* tbl) {
    s32 lo;
    s32 hi;
    s32 mid;
    f32 y0;
    f32 u;
    f32 h;

    if (n == 2) {
        out->x = t * (pts[1].x - pts[0].x) + pts[0].x;
        y0 = pts[0].y;
        out->y = t * (pts[1].y - y0) + y0;
        out->z = t * (pts[1].z - pts[0].z) + pts[0].z;
        return;
    }
    hi = n - 1;
    lo = 0;
    while (lo < hi) {
        mid = (lo + hi) / 2;
        if (ts[mid] < t) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo > 0) {
        lo--;
    }
    u = t - ts[lo];
    h = ts[lo + 1] - ts[lo];
    out->x = pts[lo].x + u * ((pts[lo + 1].x - pts[lo].x) / h - h * (2.0f * tbl[lo].x + tbl[lo + 1].x) + u * (3.0f * tbl[lo].x + u * (tbl[lo + 1].x - tbl[lo].x) / h));
    out->y = pts[lo].y + u * ((pts[lo + 1].y - pts[lo].y) / h - h * (2.0f * tbl[lo].y + tbl[lo + 1].y) + u * (3.0f * tbl[lo].y + u * (tbl[lo + 1].y - tbl[lo].y) / h));
    out->z = pts[lo].z + u * ((pts[lo + 1].z - pts[lo].z) / h - h * (2.0f * tbl[lo].z + tbl[lo + 1].z) + u * (3.0f * tbl[lo].z + u * (tbl[lo + 1].z - tbl[lo].z) / h));
}

/**
 * Same translucency test as mapObjIsTranslucent, for animdrv models:
 * TRUE when the model colour (flag 0x40), material colour or a map-wide blend colour is not fully opaque.
 */
BOOL mapTestXLU(u32 flags, GXColor* color, GXColor* matColor) {
    if ((flags & MAPOBJ_FLAG_COLOR_ALPHA) && color->a != 0xFF) {
        return TRUE;
    }
    if (matColor->a != 0xFF) {
        return TRUE;
    }
    if (!(flags & MAPOBJ_FLAG_NO_BLEND) && (mapGetWork()->entries[0].flags & MAPENT_FLAG_BLEND) && mapGetWork()->entries[0].blend.a != 0xFF) {
        return TRUE;
    }
    if (!(flags & MAPOBJ_FLAG_NO_BLEND2) && (mapGetWork()->entries[0].flags & MAPENT_FLAG_BLEND2) && mapGetWork()->entries[0].blend2.a != 0xFF) {
        return TRUE;
    }
    return FALSE;
}

/**
 * Installs callback in slot index of the active map's TEV callbacks;
 * objects or models whose flags carry that index in bits 24-27 get extra TEV stages from it (eff_mahojin uses
 * 10, unit_mario 11).
 */
void mapSetTevCallback(s32 index, MapTevCallback callback) {
    mapGetWork()->entries[0].tevCallbacks[index] = callback;
}

/** Turns on the flash colour of the map object name: its tint colour is added on top of its texture (flag 0x100000). */
void mapObjFlushOn(const char* name) {
    mapObjFlagOn(name, 0x100000);
}

/** Turns off the flash colour of the map object name. */
void mapObjFlushOff(const char* name) {
    mapObjFlagOff(name, 0x100000);
}

/** Turns on the flash colour of the map object name and everything under it. */
void mapGrpFlushOn(const char* name) {
    mapGrpFlagOn(name, 0x100000);
}

/** Turns off the flash colour of the map object name and everything under it. */
void mapGrpFlushOff(const char* name) {
    mapGrpFlagOff(name, 0x100000);
}

/**
 * Sets the flash colour of the map object name (stored as its tint colour,
 * with the tint flag cleared so it does not also tint).
 */
void mapObjSetFlushColor(const char* name, u8 r, u8 g, u8 b, u8 a) {
    GXColor color = {0};

    color.r = r;
    color.g = g;
    color.b = b;
    color.a = a;

    mapObjSetColor(name, &color);
    mapObjFlagOff(name, 0x40);
}

/** Sets the flash colour of the map object name and everything under it, without enabling the tint. */
void mapGrpSetFlushColor(const char* name, u8 r, u8 g, u8 b, u8 a) {
    mapGrpSetColor(name, (GXColor){r, g, b, a});
    mapGrpFlagOff(name, 0x40);
}

/** Reads the flash (tint) colour of the map object name, logging a map error if it does not exist. */
void mapObjGetFlushColor(const char* name, u8* r, u8* g, u8* b, u8* a) {
    MapObject* obj = mapGetMapObj(name);

    if (!obj) {
        error_data[error_count].type = 0;
        strncpy(error_data[error_count].name, name, sizeof(error_data[0].name) - 1);
        error_flag = TRUE;
        error_count++;
        error_count %= 32;
        return;
    }
    *r = obj->color.r;
    *g = obj->color.g;
    *b = obj->color.b;
    *a = obj->color.a;
}

// FAKE: stand-in for a function the original linker dead-stripped (its strings point at a map.dat
// version check: "information", "ver1.01"/"ver1.02", "not converted"); it only keeps the constants that
// function left behind in .rodata/.sdata2 in their original order and emits nothing in the DOL.
static void mapStrippedPool(const char** str, f32* val) {
    str[0] = ".";
    val[0] = 3.0f;
    val[1] = 0.0f;
    val[2] = 0.5f;
    val[3] = 2.0f;
#if VERSION <= VERSION_DEMO_JP
    str[1] = "%s/map/%s/map.dat";
#else
    str[1] = "%s/m/%s/d";
#endif
    str[2] = "information";
    str[3] = "ver1.01";
    str[4] = "ver1.02";
    str[5] = "--/--/-- --:--:--";
    str[6] = "\x83\x52\x83\x93\x83\x6F\x81\x5B\x83\x67\x82\xB3\x82\xEA\x82\xC4\x82\xA2\x82\xDC\x82\xB9\x82\xF1";
    str[7] = "animation_table";
    str[8] = "curve_table";
}

#ifdef TARGET_PORT
/* switch dispgroup (port3ds/game/dispgroup.c): is this draw callback one of this file's opaque-band callbacks? */
int port_dispcls_map(const void* cb) {
    return cb == (const void*)mapDispMapObj || cb == (const void*)mapDispMapGrp;
}
#endif
