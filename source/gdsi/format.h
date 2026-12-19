// GDSi binary scene (.gsc) written by tools/pack.py. Every struct here must match the
// struct.pack() format strings there. Little endian, fixed point 20.12 unless noted.
#pragma once
#include <stdint.h>

#define GSC_MAGIC 0x49534447u  // "GDSI"
#define GSC_VERSION 2

enum { NT_NODE, NT_NODE3D, NT_MESH, NT_CAMERA, NT_DIRLIGHT, NT_OMNILIGHT, NT_ANIMPLAYER, NT_SKELETON };
enum { PROP_POSITION, PROP_ROTATION, PROP_SCALE, PROP_VISIBLE };
enum { MF_UNSHADED = 1, MF_ALPHA = 2, MF_CULL_NONE = 4, MF_CULL_FRONT = 8, MF_VCOLOR = 16, MF_TEXTURED = 32 };
enum { TXF_COLOR0_TRANSPARENT = 1 };
enum { SEC_NODES, SEC_DRAWS, SEC_MATS, SEC_TEXS, SEC_ANIMS, SEC_TRACKS, SEC_KEYS, SEC_BONES, SEC_BINDS, SEC_COUNT };

typedef struct __attribute__((packed)) {
    uint32_t count, offset;
} GscSection;

typedef struct __attribute__((packed)) {
    uint32_t magic, version;
    uint16_t clearColor, ambient;  // rgb15
    uint32_t fog;
    uint32_t trianglesPerFrame;    // what the packer counted
    GscSection sec[SEC_COUNT];
    uint32_t blob;                 // offset of names, display lists, texels
} GscHeader;

typedef struct __attribute__((packed)) {
    uint32_t name;                 // blob offset
    int16_t parent;
    uint8_t type, flags;           // flags bit 0: visible
    int32_t pos[3], rot[4], scale[3];  // rot is a quaternion (x, y, z, w)
    uint16_t firstDraw, drawCount;
    int32_t extra[4];              // mesh: scale, skeleton node + 1 (0: not skinned), first bind, bind count
                                   // camera: fov, near, far, current; light: rgb15, range
                                   // anim player: autoplay name; skeleton: first bone, bone count
} GscNode;

typedef struct __attribute__((packed)) {
    uint32_t dlist;                // blob offset of a glCallList() list
    int16_t material;
    uint16_t triangles;
} GscDraw;

typedef struct __attribute__((packed)) {
    uint16_t diffuse, emission, specular, flags;  // rgb15 colours
    int16_t texture;
    uint8_t alpha, pad;            // alpha 0..31
} GscMaterial;

typedef struct __attribute__((packed)) {
    uint16_t width, height, format, flags;  // format is a GL_TEXTURE_TYPE_ENUM
    uint32_t texels, texelBytes, palette;   // blob offsets
    uint16_t paletteCount, pad;
} GscTexture;

typedef struct __attribute__((packed)) {
    uint32_t name;
    int16_t player;
    uint16_t loop;
    int32_t length;
    uint32_t firstTrack, trackCount;
} GscAnim;

typedef struct __attribute__((packed)) {
    int16_t node;
    uint8_t prop, interp;          // interp 0: step, 1: linear
    int16_t bone;                  // -1: the node itself, else a bone of the Skeleton3D node
    uint16_t pad;
    uint32_t firstKey, keyCount;
} GscTrack;

typedef struct __attribute__((packed)) {
    uint32_t name;
    int16_t parent;                // index within its skeleton, -1 for a root bone; parents come first
    uint16_t pad;
    int32_t pos[3], rot[4], scale[3];  // pose at load time
} GscBone;

// One per matrix the skinned mesh uses; bind i lives in hardware matrix stack slot 1 + i
typedef struct __attribute__((packed)) {
    int16_t bone;
    uint16_t pad;
    int32_t inverse[12];           // inverse bind pose, 4x3 rows
} GscBind;

typedef struct __attribute__((packed)) {
    int32_t time;
    int32_t v[4];
} GscKey;

_Static_assert(sizeof(GscHeader) == 96, "header");
_Static_assert(sizeof(GscNode) == 68, "node");
_Static_assert(sizeof(GscDraw) == 8, "draw");
_Static_assert(sizeof(GscMaterial) == 12, "material");
_Static_assert(sizeof(GscTexture) == 24, "texture");
_Static_assert(sizeof(GscAnim) == 20, "anim");
_Static_assert(sizeof(GscTrack) == 16, "track");
_Static_assert(sizeof(GscBone) == 48, "bone");
_Static_assert(sizeof(GscBind) == 52, "bind");
_Static_assert(sizeof(GscKey) == 20, "key");
