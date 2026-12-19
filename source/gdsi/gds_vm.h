// GDSi scripts: the virtual machine that runs the bytecode tools/gdsc.py makes from GDScript.
// Portable C (no DS headers): the engine side lives in gds_bind.c, behind the gds_host_* functions.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    GDS_NIL, GDS_BOOL, GDS_INT, GDS_FLOAT, GDS_STRING, GDS_VEC2, GDS_VEC3,  // the first 7 match the compiler
    GDS_ARRAY, GDS_NODE, GDS_SINGLETON, GDS_CALLABLE, GDS_SIGNAL,
} GdsType;

typedef struct GdsObj { int32_t rc; } GdsObj;
typedef struct { GdsObj h; int32_t len; char s[]; } GdsStr;
struct GdsValue;
typedef struct { GdsObj h; int32_t len, cap; struct GdsValue *v; } GdsArr;

// float values are fixed point 20.12, like the rest of the engine
typedef struct GdsValue {
    uint8_t type;
    union {
        int32_t i;               // bool, int, float, node index, singleton
        int32_t v[3];            // Vector2 / Vector3
        GdsObj *o;               // string, array
        struct { int32_t node, id; } r;  // callable: node + function; signal: node + name id
    };
} GdsValue;

typedef struct GdsVm GdsVm;

// the engine's properties, methods and signals scripts can use (index = id passed to the host)
enum {
    GP_POSITION, GP_ROTATION, GP_ROTATION_DEGREES, GP_SCALE, GP_VISIBLE, GP_TEXT, GP_NAME, GP_COUNT
};
enum {
    GM_PLAY, GM_STOP, GM_IS_PLAYING, GM_ROTATE_X, GM_ROTATE_Y, GM_ROTATE_Z, GM_TRANSLATE, GM_HIDE, GM_SHOW,
    GM_COUNT
};

// load a module (it must stay in memory); host is passed back to the gds_host_* functions
GdsVm *gds_vm_load(const uint8_t *module, uint32_t size, int nodeCount, void *host);
void gds_vm_free(GdsVm *vm);
// @init, exported values, @onready and _ready, children before parents (call once)
void gds_vm_ready(GdsVm *vm);
// input for Input.is_action_*: DS key masks this frame
void gds_vm_set_input(GdsVm *vm, uint32_t held, uint32_t down, uint32_t up);
// _process(delta) on every scripted node, in tree order (delta f32)
void gds_vm_process(GdsVm *vm, int32_t delta);
// an engine signal (Button "pressed", AnimationPlayer "animation_finished"...): runs its connections
void gds_vm_emit(GdsVm *vm, int node, const char *signal, int argc, const GdsValue *args);
int gds_vm_errors(const GdsVm *vm);

// values for the host
GdsValue gds_str(const char *s);
void gds_release(GdsValue *v);
const char *gds_cstr(const GdsValue *v);   // NULL unless a string

// implemented by the engine (gds_bind.c on the DS, a stub in the host tests)
int gds_host_parent(void *host, int node);
const char *gds_host_name(void *host, int node);
int gds_host_node_count(void *host);
bool gds_host_get(void *host, int node, int prop, GdsValue *out);
bool gds_host_set(void *host, int node, int prop, const GdsValue *v);
bool gds_host_call(void *host, int node, int method, int argc, const GdsValue *args, GdsValue *ret);
bool gds_host_has_signal(void *host, int node, const char *signal);
void gds_host_print(void *host, const char *text, bool error);
void gds_host_queue_free(void *host, int node);
uint32_t gds_host_ticks(void *host);
