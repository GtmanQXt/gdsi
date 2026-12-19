// GDSi scripts: what a script can reach in the engine (the gds_host_* functions gds_vm.c calls).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gds_vm.h"
#include "gdsi.h"

#define ONE 4096

// ------------------------------------------------------------------ rotation as Euler angles
// Scripts see rotation in radians (Godot's YXZ order); the engine keeps a quaternion. The angles a
// script last wrote are kept with the quaternion they made, so rotation.y += x keeps exact values;
// when an animation (or rotate_y) has changed the quaternion, the angles are worked out again.
static void quat_from_euler(const int32_t e[3], int32_t q[4])
{
    // 20.12 radians to libnds angle units (32768 per turn): * 32768 / (2 pi) / 4096 = * 1.27324
    int pitch = (int)(((int64_t)e[0] * 83443) >> 16), yaw = (int)(((int64_t)e[1] * 83443) >> 16),
        roll = (int)(((int64_t)e[2] * 83443) >> 16);
    pitch &= 0x7FFF; yaw &= 0x7FFF; roll &= 0x7FFF;
    int32_t qy[4] = { 0, sinLerp(yaw / 2), 0, cosLerp(yaw / 2) };
    int32_t qx[4] = { sinLerp(pitch / 2), 0, 0, cosLerp(pitch / 2) };
    int32_t qz[4] = { 0, 0, sinLerp(roll / 2), cosLerp(roll / 2) };
    int32_t t[4];
    gdsi_quat_mul(qy, qx, t);
    gdsi_quat_mul(t, qz, q);
}

static void euler_from_quat(const int32_t qi[4], int32_t e[3])
{
    double x = qi[0] / 4096.0, y = qi[1] / 4096.0, z = qi[2] / 4096.0, w = qi[3] / 4096.0;
    // the basis rows of Godot's YXZ decomposition
    double m12 = 2 * (y * z - w * x);
    double sx = -m12;
    if (sx > 1) sx = 1;
    if (sx < -1) sx = -1;
    double ex = asin(sx), ey, ez;
    if (fabs(sx) < 0.9999) {
        ey = atan2(2 * (x * z + w * y), 1 - 2 * (x * x + y * y));
        ez = atan2(2 * (x * y + w * z), 1 - 2 * (x * x + z * z));
    } else {
        ey = atan2(-(2 * (x * z - w * y)), 1 - 2 * (y * y + z * z));
        ez = 0;
    }
    e[0] = (int32_t)lround(ex * ONE);
    e[1] = (int32_t)lround(ey * ONE);
    e[2] = (int32_t)lround(ez * ONE);
}

static int32_t *euler_of(GdsiScene *s, int node)
{
    int32_t *c = s->euler[node];
    if (memcmp(c + 3, s->state[node].rot, 16)) {
        euler_from_quat(s->state[node].rot, c);
        memcpy(c + 3, s->state[node].rot, 16);
    }
    return c;
}

static void set_euler(GdsiScene *s, int node, const int32_t e[3])
{
    int32_t *c = s->euler[node];
    memcpy(c, e, 12);
    quat_from_euler(e, s->state[node].rot);
    memcpy(c + 3, s->state[node].rot, 16);
}

// ------------------------------------------------------------------ host interface
int gds_host_parent(void *h, int n) { return ((GdsiScene *)h)->nodes[n].parent; }
const char *gds_host_name(void *h, int n) { return gdsi_node_name(h, n); }
int gds_host_node_count(void *h) { return ((GdsiScene *)h)->nodeCount; }
uint32_t gds_host_ticks(void *h) { return (uint32_t)((GdsiScene *)h)->clock ^ TIMER_DATA(0); }

void gds_host_print(void *h, const char *text, bool error)
{
    (void)h;
    printf(error ? "\x1b[31m%s\x1b[39m\n" : "%s\n", text);
}

static bool is_ui(GdsiScene *s, int n) { return s->nodes[n].type == NT_UI; }
static bool is_button(GdsiScene *s, int n) { return is_ui(s, n) && s->ui[s->nodes[n].extra[0]].kind == UI_BUTTON; }
static bool is_audio(GdsiScene *s, int n) { return s->nodes[n].type == NT_AUDIO || s->nodes[n].type == NT_AUDIO3D; }

static GdsValue vec3(const int32_t *v)
{
    GdsValue r = { .type = GDS_VEC3 };
    memcpy(r.v, v, 12);
    return r;
}

bool gds_host_get(void *h, int n, int prop, GdsValue *out)
{
    GdsiScene *s = h;
    GdsiNodeState *st = &s->state[n];
    switch (prop) {
    case GP_POSITION: if (is_ui(s, n)) return false; *out = vec3(st->pos); return true;
    case GP_SCALE: if (is_ui(s, n)) return false; *out = vec3(st->scale); return true;
    case GP_ROTATION: if (is_ui(s, n)) return false; *out = vec3(euler_of(s, n)); return true;
    case GP_ROTATION_DEGREES:
        if (is_ui(s, n)) return false;
        *out = vec3(euler_of(s, n));
        for (int i = 0; i < 3; i++)
            out->v[i] = (int32_t)(((int64_t)out->v[i] * 3754936) >> 16);
        return true;
    case GP_VISIBLE: out->type = GDS_BOOL; out->i = st->visible; return true;
    case GP_TEXT: {
        if (!is_ui(s, n)) return false;
        const char *t = gdsi_ui_get_text(s, n);
        *out = gds_str(t ? t : "");
        return true;
    }
    case GP_NAME: *out = gds_str(gdsi_node_name(s, n)); return true;
    }
    return false;
}

bool gds_host_set(void *h, int n, int prop, const GdsValue *v)
{
    GdsiScene *s = h;
    GdsiNodeState *st = &s->state[n];
    switch (prop) {
    case GP_POSITION: if (v->type != GDS_VEC3 || is_ui(s, n)) return false; memcpy(st->pos, v->v, 12); return true;
    case GP_SCALE: if (v->type != GDS_VEC3 || is_ui(s, n)) return false; memcpy(st->scale, v->v, 12); return true;
    case GP_ROTATION: if (v->type != GDS_VEC3 || is_ui(s, n)) return false; set_euler(s, n, v->v); return true;
    case GP_ROTATION_DEGREES: {
        if (v->type != GDS_VEC3 || is_ui(s, n)) return false;
        int32_t e[3];
        for (int i = 0; i < 3; i++)
            e[i] = (int32_t)(((int64_t)v->v[i] * 18302) >> 20);
        set_euler(s, n, e);
        return true;
    }
    case GP_VISIBLE: {
        bool vis = v->i != 0;
        if (is_ui(s, n)) gdsi_ui_set_visible(s, n, vis);
        else st->visible = vis;
        return true;
    }
    case GP_TEXT:
        if (!is_ui(s, n) || !gds_cstr(v)) return false;
        gdsi_ui_set_text(s, n, gds_cstr(v));
        return true;
    }
    return false;
}

// rotation of a vector by a quaternion: v + 2w(q x v) + 2 q x (q x v)
static void quat_rotate(const int32_t q[4], const int32_t v[3], int32_t out[3])
{
#define M(a, b) ((int32_t)(((int64_t)(a) * (b)) >> 12))
    int32_t tx = 2 * (M(q[1], v[2]) - M(q[2], v[1]));
    int32_t ty = 2 * (M(q[2], v[0]) - M(q[0], v[2]));
    int32_t tz = 2 * (M(q[0], v[1]) - M(q[1], v[0]));
    out[0] = v[0] + M(q[3], tx) + M(q[1], tz) - M(q[2], ty);
    out[1] = v[1] + M(q[3], ty) + M(q[2], tx) - M(q[0], tz);
    out[2] = v[2] + M(q[3], tz) + M(q[0], ty) - M(q[1], tx);
#undef M
}

static int32_t num(const GdsValue *v) { return v->type == GDS_FLOAT ? v->i : v->i * ONE; }

bool gds_host_call(void *h, int n, int m, int argc, const GdsValue *args, GdsValue *ret)
{
    GdsiScene *s = h;
    GdsiNodeState *st = &s->state[n];
    ret->type = GDS_NIL;
    switch (m) {
    case GM_PLAY:
        if (s->nodes[n].type == NT_ANIMPLAYER) {
            const char *name = argc ? gds_cstr(&args[0]) : NULL;
            if (!name) {   // play() with no name: the autoplay animation
                name = (const char *)s->blob + s->nodes[n].extra[0];
                if (!name[0]) return true;
            }
            if (!gdsi_play_on(s, n, name))
                printf("\x1b[31m%s: no hay animación \"%s\"\x1b[39m\n", gdsi_node_name(s, n), name);
            return true;
        }
        if (is_audio(s, n)) { gdsi_sound_play(s, n); return true; }
        return false;
    case GM_STOP:
        if (s->nodes[n].type == NT_ANIMPLAYER) { gdsi_stop_player(s, n); return true; }
        if (is_audio(s, n)) { gdsi_sound_stop(s, n); return true; }
        return false;
    case GM_IS_PLAYING:
        ret->type = GDS_BOOL;
        if (s->nodes[n].type == NT_ANIMPLAYER) { ret->i = gdsi_player_playing(s, n); return true; }
        if (is_audio(s, n)) { ret->i = gdsi_sound_playing(s, n); return true; }
        return false;
    case GM_ROTATE_X: case GM_ROTATE_Y: case GM_ROTATE_Z: {
        if (argc != 1 || is_ui(s, n)) return false;
        int a = (int)(((int64_t)num(&args[0]) * 83443) >> 16) & 0x7FFF;   // radians to 1/32768 turns
        int32_t q[4] = { 0, 0, 0, cosLerp(a / 2) }, r[4];
        q[m - GM_ROTATE_X] = sinLerp(a / 2);
        gdsi_quat_mul(q, st->rot, r);            // about the parent's axis, like Godot's rotate_y
        memcpy(st->rot, r, 16);
        return true;
    }
    case GM_TRANSLATE: {
        if (argc != 1 || args[0].type != GDS_VEC3 || is_ui(s, n)) return false;
        int32_t o[3], w[3];
        for (int i = 0; i < 3; i++)
            o[i] = (int32_t)(((int64_t)args[0].v[i] * st->scale[i]) >> 12);
        quat_rotate(st->rot, o, w);              // in the node's own axes
        for (int i = 0; i < 3; i++)
            st->pos[i] += w[i];
        return true;
    }
    case GM_HIDE: case GM_SHOW: {
        GdsValue v = { .type = GDS_BOOL };
        v.i = m == GM_SHOW;
        return gds_host_set(h, n, GP_VISIBLE, &v);
    }
    }
    return false;
}

bool gds_host_has_signal(void *h, int n, const char *signal)
{
    GdsiScene *s = h;
    if (!strcmp(signal, "pressed")) return is_button(s, n);
    if (!strcmp(signal, "animation_finished")) return s->nodes[n].type == NT_ANIMPLAYER;
    return false;
}

void gds_host_queue_free(void *h, int n)
{
    GdsiScene *s = h;
    if (is_audio(s, n))
        gdsi_sound_stop(s, n);
    if (is_ui(s, n))
        gdsi_ui_set_visible(s, n, false);
    s->state[n].visible = false;
}

// ------------------------------------------------------------------ engine side
void gdsi_scripts_load(GdsiScene *s)
{
    const GscSection *sec = &s->hdr->sec[SEC_SCRIPT];
    if (!sec->count)
        return;
    s->euler = calloc(s->nodeCount, sizeof(*s->euler));
    if (!s->euler)
        return;
    for (int i = 0; i < s->nodeCount; i++)
        s->euler[i][6] = 0x7FFFFFFF;           // no cached angles yet
    s->vm = gds_vm_load(s->file + sec->offset, sec->count, s->nodeCount, s);
    if (!s->vm) {
        printf("\x1b[31mscripts: módulo no válido\x1b[39m\n");
        return;
    }
    gds_vm_ready(s->vm);
}

void gdsi_scripts_update(GdsiScene *s, int32_t dt)
{
    if (!s->vm || dt <= 0)
        return;
    gds_vm_set_input(s->vm, keysHeld(), keysDown(), keysUp());
    if (s->uiClicked >= 0)
        gds_vm_emit(s->vm, s->uiClicked, "pressed", 0, NULL);
    gds_vm_process(s->vm, dt);
}

void gdsi_scripts_anim_finished(GdsiScene *s, int player, const char *anim)
{
    GdsValue name = gds_str(anim);
    gds_vm_emit(s->vm, player, "animation_finished", 1, &name);
    gds_release(&name);
}

void gdsi_scripts_free(GdsiScene *s)
{
    gds_vm_free(s->vm);
    s->vm = NULL;
    free(s->euler);
    s->euler = NULL;
}
