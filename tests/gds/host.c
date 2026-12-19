// Host test bench for the GDSi script VM: a fake scene tree, scripts compiled by tools/gdsc.py.
//   host <module> <tree> <frames> [events]
// tree: one node per line, "name parent kind" (kind: node, node3d, label, button, anim, audio)
// events: "frame held down up" sets the input of a frame; "frame emit node signal" emits a signal
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gds_vm.h"

typedef struct {
    char name[32], kind[16], text[128];
    int parent;
    int32_t pos[3], rot[3], scale[3];
    bool visible, playing;
} Node;

static Node nodes[256];
static int count;

int gds_host_parent(void *h, int n) { (void)h; return nodes[n].parent; }
const char *gds_host_name(void *h, int n) { (void)h; return nodes[n].name; }
int gds_host_node_count(void *h) { (void)h; return count; }
uint32_t gds_host_ticks(void *h) { (void)h; return 1234; }
void gds_host_queue_free(void *h, int n) { (void)h; nodes[n].visible = false; printf("[free %s]\n", nodes[n].name); }
void gds_host_print(void *h, const char *t, bool err) { (void)h; printf("%s%s\n", err ? "ERROR: " : "", t); }

static GdsValue vec(const int32_t *v)
{
    GdsValue r = { .type = GDS_VEC3 };
    memcpy(r.v, v, 12);
    return r;
}

bool gds_host_get(void *h, int n, int prop, GdsValue *out)
{
    (void)h;
    Node *nd = &nodes[n];
    switch (prop) {
    case GP_POSITION: *out = vec(nd->pos); return true;
    case GP_ROTATION: *out = vec(nd->rot); return true;
    case GP_SCALE: *out = vec(nd->scale); return true;
    case GP_ROTATION_DEGREES: {
        *out = vec(nd->rot);
        for (int i = 0; i < 3; i++) out->v[i] = (int32_t)(((int64_t)out->v[i] * 3754936) >> 16);
        return true;
    }
    case GP_VISIBLE: out->type = GDS_BOOL; out->i = nd->visible; return true;
    case GP_TEXT: if (strcmp(nd->kind, "label") && strcmp(nd->kind, "button")) return false; *out = gds_str(nd->text); return true;
    case GP_NAME: *out = gds_str(nd->name); return true;
    }
    return false;
}

bool gds_host_set(void *h, int n, int prop, const GdsValue *v)
{
    (void)h;
    Node *nd = &nodes[n];
    switch (prop) {
    case GP_POSITION: if (v->type != GDS_VEC3) return false; memcpy(nd->pos, v->v, 12); return true;
    case GP_ROTATION: if (v->type != GDS_VEC3) return false; memcpy(nd->rot, v->v, 12); return true;
    case GP_SCALE: if (v->type != GDS_VEC3) return false; memcpy(nd->scale, v->v, 12); return true;
    case GP_VISIBLE: nd->visible = v->i != 0; return true;
    case GP_TEXT: if (!gds_cstr(v)) return false; snprintf(nd->text, sizeof(nd->text), "%s", gds_cstr(v)); printf("[%s.text = %s]\n", nd->name, nd->text); return true;
    }
    return false;
}

bool gds_host_call(void *h, int n, int m, int argc, const GdsValue *args, GdsValue *ret)
{
    (void)h;
    Node *nd = &nodes[n];
    ret->type = GDS_NIL;
    switch (m) {
    case GM_PLAY:
        if (!strcmp(nd->kind, "anim")) { printf("[%s.play(%s)]\n", nd->name, argc ? gds_cstr(&args[0]) : ""); nd->playing = true; return true; }
        if (!strcmp(nd->kind, "audio")) { printf("[%s.play()]\n", nd->name); nd->playing = true; return true; }
        return false;
    case GM_STOP: nd->playing = false; printf("[%s.stop()]\n", nd->name); return true;
    case GM_IS_PLAYING: ret->type = GDS_BOOL; ret->i = nd->playing; return true;
    case GM_HIDE: nd->visible = false; return true;
    case GM_SHOW: nd->visible = true; return true;
    case GM_ROTATE_Y: if (argc != 1) return false; nd->rot[1] += args[0].type == GDS_FLOAT ? args[0].i : args[0].i * 4096; return true;
    case GM_TRANSLATE: if (argc != 1 || args[0].type != GDS_VEC3) return false; for (int i = 0; i < 3; i++) nd->pos[i] += args[0].v[i]; return true;
    }
    return false;
}

bool gds_host_has_signal(void *h, int n, const char *s)
{
    (void)h;
    if (!strcmp(nodes[n].kind, "button") && !strcmp(s, "pressed")) return true;
    if (!strcmp(nodes[n].kind, "anim") && !strcmp(s, "animation_finished")) return true;
    return false;
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *mod = malloc(size);
    if (fread(mod, 1, size, f) != (size_t)size) return 2;
    fclose(f);
    f = fopen(argv[2], "r");
    char line[256];
    while (f && fgets(line, sizeof(line), f)) {
        Node *nd = &nodes[count];
        if (sscanf(line, "%31s %d %15s", nd->name, &nd->parent, nd->kind) != 3) continue;
        nd->visible = true;
        for (int i = 0; i < 3; i++) nd->scale[i] = 4096;
        count++;
    }
    if (f) fclose(f);
    GdsVm *vm = gds_vm_load(mod, size, count, NULL);
    if (!vm) { printf("load failed\n"); return 1; }
    gds_vm_ready(vm);
    int frames = atoi(argv[3]);
    for (int fr = 0; fr < frames; fr++) {
        unsigned held = 0, down = 0, up = 0;
        FILE *ev = argc > 4 ? fopen(argv[4], "r") : NULL;
        while (ev && fgets(line, sizeof(line), ev)) {
            int efr; char a[32], b[32];
            unsigned x, y, z;
            if (sscanf(line, "%d emit %31s %31s", &efr, a, b) == 3) {
                if (efr != fr) continue;
                for (int i = 0; i < count; i++)
                    if (!strcmp(nodes[i].name, a)) gds_vm_emit(vm, i, b, 0, NULL);
            } else if (sscanf(line, "%d %x %x %x", &efr, &x, &y, &z) == 4 && efr == fr) {
                held = x; down = y; up = z;
            }
        }
        if (ev) fclose(ev);
        gds_vm_set_input(vm, held, down, up);
        gds_vm_process(vm, 4096 / 60);
    }
    for (int i = 0; i < count; i++)
        if (strcmp(nodes[i].kind, "node"))
            printf("%s pos (%.3f, %.3f, %.3f) rot_y %.3f visible %d\n", nodes[i].name, nodes[i].pos[0] / 4096.0,
                   nodes[i].pos[1] / 4096.0, nodes[i].pos[2] / 4096.0, nodes[i].rot[1] / 4096.0, nodes[i].visible);
    printf("errors %d\n", gds_vm_errors(vm));
    gds_vm_free(vm);
    free(mod);
    return 0;
}
