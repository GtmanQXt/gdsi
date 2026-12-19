// GDSi: a small engine that plays Godot 4 scenes on the Nintendo DS / DSi.
//
//   GdsiScene *s = gdsi_load("nitro:/scenes/demo.gsc");
//   loop { gdsi_update(s, dt); gdsi_render(s); glFlush(0); swiWaitForVBlank(); }
#pragma once
#include <nds.h>
#include "format.h"

#define GDSI_MAX_PLAYING 8

typedef struct {
    int32_t pos[3], rot[4], scale[3];  // local transform (animated)
    m4x3 world;
    bool visible;
} GdsiNodeState;

typedef struct {
    int32_t pos[3], rot[4], scale[3];  // local pose (animated)
    m4x3 global;                       // relative to the skeleton node
} GdsiBoneState;

typedef struct {
    int anim;      // index into anims, -1 when stopped
    int32_t time;  // f32 seconds
    int32_t speed; // f32, 1.0 = 4096
} GdsiPlayback;

typedef struct GdsiScene {
    uint8_t *file;
    const GscHeader *hdr;
    const GscNode *nodes;
    const GscDraw *draws;
    const GscMaterial *mats;
    const GscTexture *texs;
    const GscAnim *anims;
    const GscTrack *tracks;
    const GscKey *keys;
    const GscBone *bones;
    const GscBind *binds;
    const GscSound *sounds;
    const GscUi *ui;
    const GscFont *fonts;
    const GscGlyph *glyphs;
    const GscImage *images;
    const uint8_t *blob;
    int nodeCount, animCount, texCount;

    GdsiNodeState *state;
    GdsiBoneState *boneState;
    int boneCount;
    m4x3 view;               // camera view matrix of the last gdsi_render()
    int *texNames;           // GL texture names
    int camera;              // node index of the active camera, -1 = none
    GdsiPlayback play[GDSI_MAX_PLAYING];
    int trianglesDrawn;

    // audio: per node, the playing channel (-1 = none) and when a one-shot ends (in vblanks)
    int *voice;
    int32_t *voiceEnd;       // f32 scene time
    int32_t clock;           // f32 seconds of gdsi_update() time
    uint8_t *voicePan, *voiceVol;
    char *path;              // scene file, for the files of streamed sounds
    struct GdsiStream *stream; // the streamed sound playing (one at a time), NULL = none
    int streamNode;          // its node, -1 = none
    int streamUnderruns;     // times the stream fell behind the channel
    int streamStartLag;      // samples soundPlaySample() took to start the stream's channel

    // GDScript (gds_vm.c, gds_bind.c): NULL when the scene has no scripts
    struct GdsVm *vm;
    int32_t (*euler)[7];     // per node: rotation in radians (f32) as scripts last saw it, and that quaternion

    // UI on the touch screen
    bool hasUi, uiDirty;
    uint32_t uiVisHash;
    int uiPressed;           // node of the Button held down, -1 = none
    int uiClicked;           // node of the Button released this frame, -1 = none
    char **uiText;           // per node: text set by gdsi_ui_set_text (NULL = the packed text)
} GdsiScene;

GdsiScene *gdsi_load(const char *path);

typedef struct GdsiStream GdsiStream;
// streaming (gdsi_stream.c; gdsi_sound_play / gdsi_update call these)
int gdsi_stream_start(GdsiScene *s, int node, const GscSound *snd, int volume);
void gdsi_stream_stop(GdsiScene *s);
void gdsi_stream_update(GdsiScene *s);
void gdsi_free(GdsiScene *s);

// dt is f32 seconds (4096 = 1 s)
void gdsi_update(GdsiScene *s, int32_t dt);
void gdsi_render(GdsiScene *s);

int gdsi_find_node(const GdsiScene *s, const char *name);
bool gdsi_node_visible(const GdsiScene *s, int node);  // the node and all its parents
const char *gdsi_node_name(const GdsiScene *s, int node);
int gdsi_find_anim(const GdsiScene *s, const char *name);
// starts an animation on its AnimationPlayer (replacing what that player was playing)
bool gdsi_play(GdsiScene *s, const char *name);
void gdsi_stop(GdsiScene *s, const char *name);
// the same, on one AnimationPlayer node (for scripts: $AnimationPlayer.play("Run"))
bool gdsi_play_on(GdsiScene *s, int player, const char *name);
void gdsi_stop_player(GdsiScene *s, int player);
bool gdsi_player_playing(const GdsiScene *s, int player);

// set a node's local transform from game code (f32)
void gdsi_set_position(GdsiScene *s, int node, int32_t x, int32_t y, int32_t z);
void gdsi_set_rotation_euler(GdsiScene *s, int node, int pitch, int yaw, int roll);  // DEGREES_IN_CIRCLE units

// audio (AudioStreamPlayer / AudioStreamPlayer3D nodes)
void gdsi_sound_play(GdsiScene *s, int node);
void gdsi_sound_stop(GdsiScene *s, int node);
bool gdsi_sound_playing(const GdsiScene *s, int node);

// UI on the touch screen (Control nodes). Call gdsi_ui_init() once, then gdsi_ui_update() every
// frame after scanKeys(): it handles touch input and redraws the screen when something changed.
void gdsi_ui_init(void);
void gdsi_ui_update(GdsiScene *s);
int gdsi_ui_clicked(const GdsiScene *s);   // the Button released this frame, -1 if none
void gdsi_ui_set_text(GdsiScene *s, int node, const char *text);
void gdsi_ui_set_visible(GdsiScene *s, int node, bool visible);
const char *gdsi_ui_get_text(const GdsiScene *s, int node);   // NULL if the node has no text

// bone of a Skeleton3D node by name, as an index for gdsi_bone(); -1 if missing
int gdsi_find_bone(const GdsiScene *s, int skeleton, const char *name);
GdsiBoneState *gdsi_bone(GdsiScene *s, int skeleton, int bone);

// fixed point helpers
void gdsi_quat_to_m4x3(const int32_t q[4], const int32_t scale[3], const int32_t pos[3], m4x3 *out);
void gdsi_mul4x3(const m4x3 *a, const m4x3 *b, m4x3 *out);  // out = a then b (row vectors)
void gdsi_quat_mul(const int32_t a[4], const int32_t b[4], int32_t out[4]);

// scripts (gds_bind.c): called by gdsi_load / gdsi_update / gdsi_free
void gdsi_scripts_load(GdsiScene *s);
void gdsi_scripts_update(GdsiScene *s, int32_t dt);
void gdsi_scripts_free(GdsiScene *s);
void gdsi_scripts_anim_finished(GdsiScene *s, int player, const char *anim);
