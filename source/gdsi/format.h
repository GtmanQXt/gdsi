// GDSi binary scene (.gsc) written by tools/pack.py. Every struct here must match the
// struct.pack() format strings there. Little endian, fixed point 20.12 unless noted.
#pragma once
#include <stdint.h>

#define GSC_MAGIC 0x49534447u  // "GDSI"
#define GSC_VERSION 4

enum { NT_NODE, NT_NODE3D, NT_MESH, NT_CAMERA, NT_DIRLIGHT, NT_OMNILIGHT, NT_ANIMPLAYER, NT_SKELETON, NT_AUDIO, NT_AUDIO3D, NT_UI };
enum { PROP_POSITION, PROP_ROTATION, PROP_SCALE, PROP_VISIBLE };
enum { MF_UNSHADED = 1, MF_ALPHA = 2, MF_CULL_NONE = 4, MF_CULL_FRONT = 8, MF_VCOLOR = 16, MF_TEXTURED = 32 };
enum { TXF_COLOR0_TRANSPARENT = 1 };
enum { SEC_NODES, SEC_DRAWS, SEC_MATS, SEC_TEXS, SEC_ANIMS, SEC_TRACKS, SEC_KEYS, SEC_BONES, SEC_BINDS,
       SEC_SOUNDS, SEC_UI, SEC_FONTS, SEC_GLYPHS, SEC_IMAGES, SEC_SCRIPT, SEC_COUNT };  // SEC_SCRIPT: one module, count = bytes
enum { NF_VISIBLE = 1, NF_AUTOPLAY = 2 };
enum { UI_CONTROL, UI_COLORRECT, UI_PANEL, UI_LABEL, UI_BUTTON, UI_TEXTURE };
enum { UIF_WRAP = 1, UIF_STYLE = 2, UIF_PRESSED_STYLE = 4 };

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
                                   // audio: sound, volume 0..127, unit size, max distance (f32)
                                   // UI: index into the UI section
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

// IMA-ADPCM sample (DS header word first); loopWord: loop start in words from the data start, 0 = no loop
typedef struct __attribute__((packed)) {
    uint32_t data, bytes;
    uint16_t freq, loopWord;
    uint8_t loop, format, pad[2];
} GscSound;

enum { SND_ADPCM = 2, SND_STREAM = 3 };   // GscSound.format; a stream's data is its file suffix

// One Control, laid out by Godot at 256 x 192. Colours rgb15, alphas 0..31.
typedef struct __attribute__((packed)) {
    uint8_t kind, flags, halign, valign;
    int16_t x, y, w, h;
    uint16_t color; uint8_t alpha, font;        // fill (ColorRect colour, stylebox background)
    uint16_t border; uint8_t borderAlpha, radius;
    uint8_t borderWidth[4];                     // left, top, right, bottom
    uint16_t pressed; uint8_t pressedAlpha;     // Button pressed background
    int8_t lineSpacing;                         // Label: extra pixels between lines
    uint16_t fontColor; uint8_t fontAlpha, pad1;
    uint16_t fontPressed; uint8_t fontPressedAlpha, pad2;
    uint32_t text;                              // blob offset (UTF-8), ~0 = none
    int16_t image; uint16_t pad3;
} GscUi;

typedef struct __attribute__((packed)) {
    uint8_t size, lineHeight, ascent, pad;
    uint16_t firstGlyph, glyphCount;            // glyphs for code points 32 ..
} GscFont;

typedef struct __attribute__((packed)) {
    uint8_t w, h;
    int8_t left, top;                           // bitmap offset from the pen on the baseline
    uint8_t advance, pad0;
    uint16_t pad1;
    uint32_t bitmap;                            // 4-bit alpha, rows of (w + 1) / 2 bytes, low nibble first
} GscGlyph;

typedef struct __attribute__((packed)) {
    uint16_t w, h;
    uint32_t pixels;                            // rgb15, bit 15 set = opaque
} GscImage;

_Static_assert(sizeof(GscHeader) == 144, "header");
_Static_assert(sizeof(GscSound) == 16, "sound");
_Static_assert(sizeof(GscUi) == 44, "ui");
_Static_assert(sizeof(GscFont) == 8, "font");
_Static_assert(sizeof(GscGlyph) == 12, "glyph");
_Static_assert(sizeof(GscImage) == 8, "image");
_Static_assert(sizeof(GscNode) == 68, "node");
_Static_assert(sizeof(GscDraw) == 8, "draw");
_Static_assert(sizeof(GscMaterial) == 12, "material");
_Static_assert(sizeof(GscTexture) == 24, "texture");
_Static_assert(sizeof(GscAnim) == 20, "anim");
_Static_assert(sizeof(GscTrack) == 16, "track");
_Static_assert(sizeof(GscBone) == 48, "bone");
_Static_assert(sizeof(GscBind) == 52, "bind");
_Static_assert(sizeof(GscKey) == 20, "key");
