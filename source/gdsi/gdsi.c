// GDSi runtime: loads a .gsc scene, plays its animations and draws it with the DS 3D engine.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gdsi.h"

#define FMUL(a, b) ((int32_t)(((int64_t)(a) * (b)) >> 12))
#define ONE 4096

// ------------------------------------------------------------------ math
void gdsi_quat_to_m4x3(const int32_t q[4], const int32_t s[3], const int32_t p[3], m4x3 *o)
{
    int32_t x = q[0], y = q[1], z = q[2], w = q[3];
    int32_t xx = FMUL(x, x), yy = FMUL(y, y), zz = FMUL(z, z);
    int32_t xy = FMUL(x, y), xz = FMUL(x, z), yz = FMUL(y, z);
    int32_t wx = FMUL(w, x), wy = FMUL(w, y), wz = FMUL(w, z);
    // rows are the basis vectors (row-vector convention used by the DS matrix hardware)
    int32_t r[9] = {
        ONE - 2 * (yy + zz), 2 * (xy + wz), 2 * (xz - wy),
        2 * (xy - wz), ONE - 2 * (xx + zz), 2 * (yz + wx),
        2 * (xz + wy), 2 * (yz - wx), ONE - 2 * (xx + yy),
    };
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            o->m[i * 3 + j] = FMUL(r[i * 3 + j], s[i]);
    o->m[9] = p[0];
    o->m[10] = p[1];
    o->m[11] = p[2];
}

void gdsi_mul4x3(const m4x3 *a, const m4x3 *b, m4x3 *o)
{
    m4x3 r;
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 3; j++) {
            int64_t acc = 0;
            for (int k = 0; k < 3; k++)
                acc += (int64_t)a->m[i * 3 + k] * b->m[k * 3 + j];
            r.m[i * 3 + j] = (int32_t)(acc >> 12) + (i == 3 ? b->m[9 + j] : 0);
        }
    }
    *o = r;
}

static int32_t len3(const int *v)
{
    int64_t sq = (int64_t)v[0] * v[0] + (int64_t)v[1] * v[1] + (int64_t)v[2] * v[2];
    return (int32_t)sqrtf32((uint32_t)(sq >> 12));
}

static void quat_normalize(int32_t q[4])
{
    int64_t sq = 0;
    for (int i = 0; i < 4; i++)
        sq += (int64_t)q[i] * q[i];
    int32_t len = (int32_t)sqrtf32((uint32_t)(sq >> 12));
    if (len <= 0)
        return;
    for (int i = 0; i < 4; i++)
        q[i] = divf32(q[i], len);
}

void gdsi_quat_mul(const int32_t a[4], const int32_t b[4], int32_t o[4])
{
    int32_t r[4];
    r[0] = FMUL(a[3], b[0]) + FMUL(a[0], b[3]) + FMUL(a[1], b[2]) - FMUL(a[2], b[1]);
    r[1] = FMUL(a[3], b[1]) - FMUL(a[0], b[2]) + FMUL(a[1], b[3]) + FMUL(a[2], b[0]);
    r[2] = FMUL(a[3], b[2]) + FMUL(a[0], b[1]) - FMUL(a[1], b[0]) + FMUL(a[2], b[3]);
    r[3] = FMUL(a[3], b[3]) - FMUL(a[0], b[0]) - FMUL(a[1], b[1]) - FMUL(a[2], b[2]);
    memcpy(o, r, sizeof(r));
}

// ------------------------------------------------------------------ loading
static const char *str(const GdsiScene *s, uint32_t off)
{
    return (const char *)s->blob + off;
}

GdsiScene *gdsi_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = malloc(size);
    if (!data || fread(data, 1, size, f) != (size_t)size) {
        fclose(f);
        free(data);
        return NULL;
    }
    fclose(f);

    const GscHeader *h = (const GscHeader *)data;
    if (h->magic != GSC_MAGIC || h->version != GSC_VERSION) {
        free(data);
        return NULL;
    }
    // display lists are sent to the geometry engine by DMA, which reads main RAM, not the cache
    DC_FlushRange(data, size);

    GdsiScene *s = calloc(1, sizeof(GdsiScene));
    s->file = data;
    s->path = strdup(path);
    s->streamNode = -1;
    s->hdr = h;
    s->nodes = (const GscNode *)(data + h->sec[SEC_NODES].offset);
    s->draws = (const GscDraw *)(data + h->sec[SEC_DRAWS].offset);
    s->mats = (const GscMaterial *)(data + h->sec[SEC_MATS].offset);
    s->texs = (const GscTexture *)(data + h->sec[SEC_TEXS].offset);
    s->anims = (const GscAnim *)(data + h->sec[SEC_ANIMS].offset);
    s->tracks = (const GscTrack *)(data + h->sec[SEC_TRACKS].offset);
    s->keys = (const GscKey *)(data + h->sec[SEC_KEYS].offset);
    s->bones = (const GscBone *)(data + h->sec[SEC_BONES].offset);
    s->binds = (const GscBind *)(data + h->sec[SEC_BINDS].offset);
    s->boneCount = h->sec[SEC_BONES].count;
    s->sounds = (const GscSound *)(data + h->sec[SEC_SOUNDS].offset);
    s->ui = (const GscUi *)(data + h->sec[SEC_UI].offset);
    s->fonts = (const GscFont *)(data + h->sec[SEC_FONTS].offset);
    s->glyphs = (const GscGlyph *)(data + h->sec[SEC_GLYPHS].offset);
    s->images = (const GscImage *)(data + h->sec[SEC_IMAGES].offset);
    s->blob = data + h->blob;
    s->nodeCount = h->sec[SEC_NODES].count;
    s->animCount = h->sec[SEC_ANIMS].count;
    s->texCount = h->sec[SEC_TEXS].count;

    s->state = calloc(s->nodeCount, sizeof(GdsiNodeState));
    s->camera = -1;
    for (int i = 0; i < s->nodeCount; i++) {
        const GscNode *n = &s->nodes[i];
        GdsiNodeState *st = &s->state[i];
        memcpy(st->pos, n->pos, sizeof(st->pos));
        memcpy(st->rot, n->rot, sizeof(st->rot));
        memcpy(st->scale, n->scale, sizeof(st->scale));
        st->visible = n->flags & 1;
        if (n->type == NT_CAMERA && (s->camera < 0 || n->extra[3]))
            s->camera = i;
    }
    for (int i = 0; i < GDSI_MAX_PLAYING; i++)
        s->play[i].anim = -1;
    s->boneState = calloc(s->boneCount ? s->boneCount : 1, sizeof(GdsiBoneState));
    for (int i = 0; i < s->boneCount; i++) {
        memcpy(s->boneState[i].pos, s->bones[i].pos, sizeof(s->boneState[i].pos));
        memcpy(s->boneState[i].rot, s->bones[i].rot, sizeof(s->boneState[i].rot));
        memcpy(s->boneState[i].scale, s->bones[i].scale, sizeof(s->boneState[i].scale));
    }

    // textures to VRAM
    s->texNames = calloc(s->texCount ? s->texCount : 1, sizeof(int));
    if (s->texCount) {
        glGenTextures(s->texCount, s->texNames);
        for (int i = 0; i < s->texCount; i++) {
            const GscTexture *t = &s->texs[i];
            if (!t->texelBytes)
                continue;
            glBindTexture(0, s->texNames[i]);
            int params = TEXGEN_TEXCOORD | GL_TEXTURE_WRAP_S | GL_TEXTURE_WRAP_T;
            if (t->flags & TXF_COLOR0_TRANSPARENT)
                params |= GL_TEXTURE_COLOR0_TRANSPARENT;
            if (!glTexImage2D(0, 0, t->format, t->width, t->height, 0, params, s->blob + t->texels))
                continue;  // out of texture VRAM: the surface draws untextured
            if (t->paletteCount)
                glColorTableEXT(0, 0, t->paletteCount, 0, 0, s->blob + t->palette);
        }
    }

    // audio and UI state
    s->voice = malloc(s->nodeCount * sizeof(int));
    s->voiceEnd = calloc(s->nodeCount, sizeof(int32_t));
    s->voicePan = calloc(s->nodeCount, 1);
    s->voiceVol = calloc(s->nodeCount, 1);
    s->uiText = calloc(s->nodeCount, sizeof(char *));
    for (int i = 0; i < s->nodeCount; i++) {
        s->voice[i] = -1;
        if (s->nodes[i].type == NT_UI)
            s->hasUi = true;
    }
    s->uiDirty = true;
    s->uiPressed = s->uiClicked = -1;

    // autoplay
    for (int i = 0; i < s->nodeCount; i++) {
        const GscNode *n = &s->nodes[i];
        if (n->type == NT_ANIMPLAYER && str(s, n->extra[0])[0])
            gdsi_play(s, str(s, n->extra[0]));
        if ((n->type == NT_AUDIO || n->type == NT_AUDIO3D) && (n->flags & NF_AUTOPLAY))
            gdsi_sound_play(s, i);
    }
    gdsi_scripts_load(s);    // runs _ready
    gdsi_update(s, 0);
    return s;
}

void gdsi_free(GdsiScene *s)
{
    if (!s)
        return;
    if (s->texCount)
        glDeleteTextures(s->texCount, s->texNames);
    gdsi_scripts_free(s);
    gdsi_stream_stop(s);
    for (int i = 0; i < s->nodeCount; i++) {
        if (s->voice[i] >= 0)
            soundKill(s->voice[i]);
        free(s->uiText[i]);
    }
    free(s->voice);
    free(s->voiceEnd);
    free(s->voicePan);
    free(s->voiceVol);
    free(s->uiText);
    free(s->texNames);
    free(s->state);
    free(s->boneState);
    free(s->file);
    free(s->path);
    free(s);
}

// ------------------------------------------------------------------ queries / control
int gdsi_find_node(const GdsiScene *s, const char *name)
{
    for (int i = 0; i < s->nodeCount; i++)
        if (!strcmp(str(s, s->nodes[i].name), name))
            return i;
    return -1;
}

const char *gdsi_node_name(const GdsiScene *s, int node)
{
    return str(s, s->nodes[node].name);
}

int gdsi_find_anim(const GdsiScene *s, const char *name)
{
    for (int i = 0; i < s->animCount; i++)
        if (!strcmp(str(s, s->anims[i].name), name))
            return i;
    return -1;
}

bool gdsi_play(GdsiScene *s, const char *name)
{
    int a = gdsi_find_anim(s, name);
    if (a < 0)
        return false;
    int slot = -1;
    for (int i = 0; i < GDSI_MAX_PLAYING; i++) {
        int b = s->play[i].anim;
        if (b >= 0 && s->anims[b].player == s->anims[a].player) {
            slot = i;  // one animation per AnimationPlayer, as in Godot
            break;
        }
        if (b < 0 && slot < 0)
            slot = i;
    }
    if (slot < 0)
        return false;
    s->play[slot] = (GdsiPlayback){ a, 0, ONE };
    return true;
}

bool gdsi_play_on(GdsiScene *s, int player, const char *name)
{
    for (int i = 0; i < s->animCount; i++)
        if (s->anims[i].player == player && !strcmp(str(s, s->anims[i].name), name)) {
            gdsi_stop_player(s, player);
            for (int p = 0; p < GDSI_MAX_PLAYING; p++)
                if (s->play[p].anim < 0) {
                    s->play[p].anim = i;
                    s->play[p].time = 0;
                    s->play[p].speed = ONE;
                    return true;
                }
            return false;
        }
    return false;
}

void gdsi_stop_player(GdsiScene *s, int player)
{
    for (int p = 0; p < GDSI_MAX_PLAYING; p++)
        if (s->play[p].anim >= 0 && s->anims[s->play[p].anim].player == player)
            s->play[p].anim = -1;
}

bool gdsi_player_playing(const GdsiScene *s, int player)
{
    for (int p = 0; p < GDSI_MAX_PLAYING; p++)
        if (s->play[p].anim >= 0 && s->anims[s->play[p].anim].player == player)
            return true;
    return false;
}

void gdsi_stop(GdsiScene *s, const char *name)
{
    int a = gdsi_find_anim(s, name);
    for (int i = 0; i < GDSI_MAX_PLAYING; i++)
        if (s->play[i].anim == a)
            s->play[i].anim = -1;
}

void gdsi_set_position(GdsiScene *s, int node, int32_t x, int32_t y, int32_t z)
{
    s->state[node].pos[0] = x;
    s->state[node].pos[1] = y;
    s->state[node].pos[2] = z;
}

void gdsi_set_rotation_euler(GdsiScene *s, int node, int pitch, int yaw, int roll)
{
    // Godot's default Euler order: Y, then X, then Z
    int32_t qy[4] = { 0, sinLerp(yaw / 2), 0, cosLerp(yaw / 2) };
    int32_t qx[4] = { sinLerp(pitch / 2), 0, 0, cosLerp(pitch / 2) };
    int32_t qz[4] = { 0, 0, sinLerp(roll / 2), cosLerp(roll / 2) };
    int32_t t[4];
    gdsi_quat_mul(qy, qx, t);
    gdsi_quat_mul(t, qz, s->state[node].rot);
}

int gdsi_find_bone(const GdsiScene *s, int skeleton, const char *name)
{
    if (skeleton < 0 || s->nodes[skeleton].type != NT_SKELETON)
        return -1;
    const GscNode *n = &s->nodes[skeleton];
    for (int b = 0; b < n->extra[1]; b++)
        if (!strcmp(str(s, s->bones[n->extra[0] + b].name), name))
            return b;
    return -1;
}

GdsiBoneState *gdsi_bone(GdsiScene *s, int skeleton, int bone)
{
    if (skeleton < 0 || s->nodes[skeleton].type != NT_SKELETON || bone < 0 || bone >= s->nodes[skeleton].extra[1])
        return NULL;
    return &s->boneState[s->nodes[skeleton].extra[0] + bone];
}

// ------------------------------------------------------------------ audio
void gdsi_sound_play(GdsiScene *s, int node)
{
    static bool enabled;
    if (node < 0 || node >= s->nodeCount)
        return;
    const GscNode *n = &s->nodes[node];
    if (n->type != NT_AUDIO && n->type != NT_AUDIO3D)
        return;
    if (n->extra[0] < 0 || n->extra[0] >= (int)s->hdr->sec[SEC_SOUNDS].count)
        return;
    const GscSound *snd = &s->sounds[n->extra[0]];
    if (!snd->bytes)
        return;
    if (!enabled) {
        soundEnable();
        enabled = true;
    }
    gdsi_sound_stop(s, node);
    s->voiceVol[node] = (uint8_t)n->extra[1];
    s->voicePan[node] = 64;
    // a one-shot ends after its samples: two per byte, after the 4-byte header
    s->voiceEnd[node] = snd->loop ? INT32_MAX : s->clock + (int32_t)(((int64_t)(snd->bytes - 4) * 2 * ONE) / snd->freq);
    if (snd->format == SND_STREAM) {
        s->voice[node] = gdsi_stream_start(s, node, snd, s->voiceVol[node]);
        return;
    }
    // the hardware plays loopWord words, then repeats the rest: its length counts from the loop start
    u32 bytes = snd->loop ? snd->bytes - snd->loopWord * 4 : snd->bytes;
    s->voice[node] = soundPlaySample(s->blob + snd->data, SoundFormat_ADPCM, bytes, snd->freq,
                                     s->voiceVol[node], 64, snd->loop, snd->loopWord);
}

bool gdsi_sound_playing(const GdsiScene *s, int node);

void gdsi_sound_stop(GdsiScene *s, int node)
{
    if (node < 0 || node >= s->nodeCount || s->voice[node] < 0)
        return;
    // a finished one-shot's channel may already belong to another sound: leave it alone
    if (node == s->streamNode)
        gdsi_stream_stop(s);
    else if (gdsi_sound_playing(s, node))
        soundKill(s->voice[node]);
    s->voice[node] = -1;
}

bool gdsi_sound_playing(const GdsiScene *s, int node)
{
    return node >= 0 && node < s->nodeCount && s->voice[node] >= 0 && s->clock < s->voiceEnd[node];
}

// AudioStreamPlayer3D: volume falls off as unit_size / distance (Godot's inverse distance model),
// silent past max_distance; pan from the side of the camera the sound is on
static void update_3d_audio(GdsiScene *s)
{
    for (int i = 0; i < s->nodeCount; i++) {
        if (s->nodes[i].type != NT_AUDIO3D || !gdsi_sound_playing(s, i))
            continue;
        const GscNode *n = &s->nodes[i];
        const m4x3 *w = &s->state[i].world, *v = &s->view;
        int p[3];
        for (int j = 0; j < 3; j++)
            p[j] = FMUL(w->m[9], v->m[j]) + FMUL(w->m[10], v->m[3 + j]) + FMUL(w->m[11], v->m[6 + j]) + v->m[9 + j];
        int32_t d = len3(p);
        int32_t gain = (d <= n->extra[2]) ? ONE : divf32(n->extra[2], d);
        if (n->extra[3] > 0 && d > n->extra[3])
            gain = 0;
        int vol = FMUL(n->extra[1] * ONE, gain) >> 12;
        int pan = d > 0 ? 64 + ((63 * divf32(p[0], d)) >> 12) : 64;
        vol = vol < 0 ? 0 : vol > 127 ? 127 : vol;
        pan = pan < 0 ? 0 : pan > 127 ? 127 : pan;
        if (vol != s->voiceVol[i]) {
            soundSetVolume(s->voice[i], vol);
            s->voiceVol[i] = vol;
        }
        if (pan != s->voicePan[i]) {
            soundSetPan(s->voice[i], pan);
            s->voicePan[i] = pan;
        }
    }
}

// ------------------------------------------------------------------ animation
static int find_key(const GscKey *k, int count, int32_t t)
{
    int lo = 0, hi = count - 1;
    while (lo < hi) {  // last key with time <= t
        int mid = (lo + hi + 1) / 2;
        if (k[mid].time <= t)
            lo = mid;
        else
            hi = mid - 1;
    }
    return lo;
}

static void apply_track(GdsiScene *s, const GscTrack *tr, int32_t t)
{
    if (tr->node < 0 || tr->node >= s->nodeCount || !tr->keyCount)
        return;
    const GscKey *k = &s->keys[tr->firstKey];
    int i = find_key(k, tr->keyCount, t);
    const GscKey *a = &k[i];
    const GscKey *b = (i + 1 < (int)tr->keyCount) ? &k[i + 1] : a;
    int32_t f = 0;
    if (b != a && tr->interp && t > a->time) {
        int32_t span = b->time - a->time;
        f = span > 0 ? divf32(t - a->time, span) : 0;
        if (f > ONE)
            f = ONE;
    }
    GdsiNodeState *st = &s->state[tr->node];
    int32_t *tpos = st->pos, *trot = st->rot, *tscale = st->scale;
    if (tr->bone >= 0) {
        GdsiBoneState *b = gdsi_bone(s, tr->node, tr->bone);
        if (!b)
            return;
        tpos = b->pos;
        trot = b->rot;
        tscale = b->scale;
    }
    int32_t v[4];
    if (tr->prop == PROP_ROTATION) {
        int32_t sign = ((int64_t)a->v[0] * b->v[0] + (int64_t)a->v[1] * b->v[1] +
                        (int64_t)a->v[2] * b->v[2] + (int64_t)a->v[3] * b->v[3]) < 0 ? -1 : 1;
        for (int j = 0; j < 4; j++)
            v[j] = a->v[j] + FMUL(sign * b->v[j] - a->v[j], f);
        quat_normalize(v);
        memcpy(trot, v, 4 * sizeof(int32_t));
        return;
    }
    for (int j = 0; j < 3; j++)
        v[j] = a->v[j] + FMUL(b->v[j] - a->v[j], f);
    if (tr->prop == PROP_POSITION)
        memcpy(tpos, v, 3 * sizeof(int32_t));
    else if (tr->prop == PROP_SCALE)
        memcpy(tscale, v, 3 * sizeof(int32_t));
    else if (tr->prop == PROP_VISIBLE && tr->bone < 0)
        st->visible = a->v[0] >= ONE / 2;
}

void gdsi_update(GdsiScene *s, int32_t dt)
{
    s->clock += dt;
    gdsi_stream_update(s);
    gdsi_scripts_update(s, dt);   // _process(delta), then the animations
    for (int p = 0; p < GDSI_MAX_PLAYING; p++) {
        GdsiPlayback *pb = &s->play[p];
        if (pb->anim < 0)
            continue;
        const GscAnim *a = &s->anims[pb->anim];
        pb->time += FMUL(dt, pb->speed);
        if (pb->time > a->length) {
            if (a->loop && a->length > 0)
                pb->time %= a->length;
            else
                pb->time = a->length;
        }
        for (uint32_t t = 0; t < a->trackCount; t++)
            apply_track(s, &s->tracks[a->firstTrack + t], pb->time);
        if (!a->loop && pb->time >= a->length) {
            pb->anim = -1;
            if (s->vm)
                gdsi_scripts_anim_finished(s, a->player, str(s, a->name));
        }
    }
    // nodes are stored parents first
    for (int i = 0; i < s->nodeCount; i++) {
        GdsiNodeState *st = &s->state[i];
        m4x3 local;
        gdsi_quat_to_m4x3(st->rot, st->scale, st->pos, &local);
        int par = s->nodes[i].parent;
        if (par >= 0)
            gdsi_mul4x3(&local, &s->state[par].world, &st->world);
        else
            st->world = local;
    }
    // bone poses, relative to their skeleton (parents come first within a skeleton)
    for (int i = 0; i < s->nodeCount; i++) {
        const GscNode *n = &s->nodes[i];
        if (n->type != NT_SKELETON)
            continue;
        for (int b = 0; b < n->extra[1]; b++) {
            GdsiBoneState *bs = &s->boneState[n->extra[0] + b];
            m4x3 local;
            gdsi_quat_to_m4x3(bs->rot, bs->scale, bs->pos, &local);
            int par = s->bones[n->extra[0] + b].parent;
            if (par >= 0)
                gdsi_mul4x3(&local, &s->boneState[n->extra[0] + par].global, &bs->global);
            else
                bs->global = local;
        }
    }
}

// ------------------------------------------------------------------ rendering
static int to_v10(int32_t f)
{
    int v = f >> 3;
    return v > 511 ? 511 : v < -512 ? -512 : v;
}

bool gdsi_node_visible(const GdsiScene *s, int i)
{
    for (; i >= 0; i = s->nodes[i].parent)
        if (!s->state[i].visible)
            return false;
    return true;
}

// current matrix *= w, with w's scale applied by glScale: glScale only touches the position matrix,
// so normals stay unit length and lighting stays right on scaled nodes
static void mult_decomposed(const m4x3 *w, int32_t extraScale)
{
    int32_t sx = len3(&w->m[0]), sy = len3(&w->m[3]), sz = len3(&w->m[6]);
    m4x3 r = *w;
    for (int j = 0; j < 3; j++) {
        r.m[j] = sx ? divf32(w->m[j], sx) : 0;
        r.m[3 + j] = sy ? divf32(w->m[3 + j], sy) : 0;
        r.m[6 + j] = sz ? divf32(w->m[6 + j], sz) : 0;
    }
    glMultMatrix4x3(&r);
    glScalef32(FMUL(sx, extraScale), FMUL(sy, extraScale), FMUL(sz, extraScale));
}

// Skinned mesh: one matrix per bind, in hardware matrix stack slots 1.., which the display list
// selects per vertex with MTX_RESTORE. bind matrix = inverse bind * bone pose * skeleton world * view
static void load_skin(GdsiScene *s, const GscNode *n)
{
    int skel = n->extra[1] - 1;
    const GscNode *sk = &s->nodes[skel];
    int32_t ms = n->extra[0] ? n->extra[0] : ONE;
    for (int j = 0; j < n->extra[3]; j++) {
        const GscBind *bd = &s->binds[n->extra[2] + j];
        m4x3 inv, t, w;
        memcpy(inv.m, bd->inverse, sizeof(inv.m));
        if (bd->bone >= 0 && bd->bone < sk->extra[1]) {
            gdsi_mul4x3(&inv, &s->boneState[sk->extra[0] + bd->bone].global, &t);
            gdsi_mul4x3(&t, &s->state[skel].world, &w);
        } else {
            gdsi_mul4x3(&inv, &s->state[skel].world, &w);
        }
        glLoadMatrix4x3(&s->view);
        mult_decomposed(&w, ms);
        glStoreMatrix(1 + j);
    }
    glLoadMatrix4x3(&s->view);
}

static void draw_mesh(GdsiScene *s, int i, int lightMask, bool alphaPass)
{
    const GscNode *n = &s->nodes[i];
    const m4x3 *w = &s->state[i].world;
    bool pushed = false;
    bool skinned = n->extra[1] > 0 && n->extra[3] > 0;

    for (int d = 0; d < n->drawCount; d++) {
        const GscDraw *dr = &s->draws[n->firstDraw + d];
        const GscMaterial *m = &s->mats[dr->material];
        bool alpha = (m->flags & MF_ALPHA) != 0;
        if (alpha != alphaPass)
            continue;
        if (!pushed) {
            if (skinned) {
                load_skin(s, n);
            } else {
                glPushMatrix();
                mult_decomposed(w, n->extra[0] ? n->extra[0] : ONE);
            }
            pushed = true;
        }
        bool lit = !(m->flags & MF_UNSHADED);
        u32 fmt = POLY_ALPHA(m->alpha) | POLY_ID(alpha ? 1 + (i & 31) : 0);
        fmt |= (m->flags & MF_CULL_NONE) ? POLY_CULL_NONE : (m->flags & MF_CULL_FRONT) ? POLY_CULL_FRONT : POLY_CULL_BACK;
        if (lit)
            fmt |= lightMask;
        glPolyFmt(fmt);
        if ((m->flags & MF_TEXTURED) && m->texture >= 0)
            glBindTexture(0, s->texNames[m->texture]);
        else
            glBindTexture(0, 0);
        if (lit) {
            glMaterialf(GL_AMBIENT, RGB15(0, 0, 0));
            glMaterialf(GL_DIFFUSE, m->diffuse);
            glMaterialf(GL_SPECULAR, m->specular);
            glMaterialf(GL_EMISSION, m->emission);
        } else {
            glColor(m->diffuse);
        }
        glCallList(s->blob + dr->dlist);
        s->trianglesDrawn += dr->triangles;
    }
    if (pushed) {
        if (skinned)
            glLoadMatrix4x3(&s->view);  // the display list left a bind matrix current
        else
            glPopMatrix(1);
    }
}

void gdsi_render(GdsiScene *s)
{
    const GscHeader *h = s->hdr;
    u16 cc = h->clearColor;
    glClearColor(cc & 31, (cc >> 5) & 31, (cc >> 10) & 31, 31);
    s->trianglesDrawn = 0;

    // projection
    int32_t fov = 75 * ONE, znear = ONE / 20, zfar = 100 * ONE;
    m4x3 view;
    if (s->camera >= 0) {
        const GscNode *c = &s->nodes[s->camera];
        fov = c->extra[0];
        znear = c->extra[1];
        zfar = c->extra[2];
        // view = inverse of the camera's (rigid) world transform
        const m4x3 *w = &s->state[s->camera].world;
        int32_t r[9];
        for (int i = 0; i < 3; i++) {
            int32_t l = len3(&w->m[i * 3]);
            for (int j = 0; j < 3; j++)
                r[i * 3 + j] = l ? divf32(w->m[i * 3 + j], l) : 0;
        }
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                view.m[i * 3 + j] = r[j * 3 + i];
        for (int j = 0; j < 3; j++)
            view.m[9 + j] = -(FMUL(w->m[9], r[j * 3]) + FMUL(w->m[10], r[j * 3 + 1]) + FMUL(w->m[11], r[j * 3 + 2]));
    } else {
        memset(&view, 0, sizeof(view));
        view.m[0] = view.m[4] = view.m[8] = ONE;
        view.m[11] = -5 * ONE;
    }
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspectivef32((int)(((int64_t)fov * DEGREES_IN_CIRCLE / 360) >> 12), (256 * ONE) / 192, znear, zfar);

    glMatrixMode(GL_MODELVIEW);
    s->view = view;
    glLoadMatrix4x3(&view);
    update_3d_audio(s);

    // lights: the DS has four directional lights; an omni light is aimed at the scene origin
    int light = 0, mask = 0;
    for (int i = 0; i < s->nodeCount && light < 4; i++) {
        const GscNode *n = &s->nodes[i];
        if ((n->type != NT_DIRLIGHT && n->type != NT_OMNILIGHT) || !gdsi_node_visible(s, i))
            continue;
        const m4x3 *w = &s->state[i].world;
        int d[3];
        if (n->type == NT_DIRLIGHT) {
            d[0] = -w->m[6]; d[1] = -w->m[7]; d[2] = -w->m[8];   // Godot lights shine along -Z
        } else {
            d[0] = -w->m[9]; d[1] = -w->m[10]; d[2] = -w->m[11];
        }
        int32_t l = len3(d);
        if (l <= 0)
            continue;
        glLight(light, n->extra[0], to_v10(divf32(d[0], l)), to_v10(divf32(d[1], l)), to_v10(divf32(d[2], l)));
        mask |= POLY_FORMAT_LIGHT0 << light;
        light++;
    }

    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < s->nodeCount; i++)
            if (s->nodes[i].type == NT_MESH && gdsi_node_visible(s, i))
                draw_mesh(s, i, mask, pass == 1);
}
