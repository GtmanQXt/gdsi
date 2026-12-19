// GDSi scripts: the bytecode virtual machine (see tools/gdsc.py for the compiler and the module layout).
//
// A stack machine. Every function call (script to script, signal to handler) is a nested run(), so the
// C stack bounds the call depth (GDS_MAX_DEPTH). Strings and arrays are reference counted; numbers,
// vectors, nodes, callables and signals are plain values. float is fixed point 20.12.
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gds_ops.h"
#include "gds_vm.h"

// On the DS the interpreter runs as ARM code from ITCM (fast memory, no cache misses); the helpers it
// calls most are ARM code too. Elsewhere these are plain functions.
#if defined(ARM9)
#define GDS_ITCM __attribute__((target("arm"), section(".itcm.text.gds_vm"), long_call, noinline))
#define GDS_ARM __attribute__((target("arm")))
#else
#define GDS_ITCM
#define GDS_ARM
#endif

#define GDS_STACK     1024
#define GDS_MAX_DEPTH 48
#define FX_ONE        4096
#define IMMORTAL      0x40000000
#define ACTION_CACHE  16

// ------------------------------------------------------------------ module records
typedef struct { uint16_t name, memberCount, firstMember, funcCount, firstFunc, signalCount, firstSignal, pad; } Script;
typedef struct __attribute__((packed)) {
    uint16_t name; uint8_t nparams, nlocals; uint32_t code, firstLine; uint16_t lineCount; uint8_t script, required;
} Func;
typedef struct { uint8_t type, pad[3]; int32_t a, b, c; } Const;
typedef struct { int16_t node; uint16_t script, firstOverride, overrideCount; } InstRec;
typedef struct { uint16_t member, constant; } Override;
typedef struct { int16_t src; uint16_t signal; int16_t target; uint16_t method; } Conn;
typedef struct { uint16_t name, pad; uint32_t mask; } Action;

enum { N_READY, N_PROCESS, N_INIT, N_ONREADY };   // the first names the compiler registers

typedef struct {
    int16_t script;          // -1: no script
    bool freed, process;
    GdsValue *members;
} Inst;

// methods the VM itself knows (on arrays, strings, vectors, signals, callables, Input and nodes)
static const char *const vm_methods[] = {
    "append", "push_back", "push_front", "pop_back", "pop_front", "size", "clear", "has", "erase", "remove_at",
    "insert", "is_empty", "front", "back", "pick_random", "find", "shuffle", "duplicate",
    "length", "length_squared", "normalized", "dot", "cross", "distance_to", "lerp", "abs",
    "to_upper", "to_lower",
    "emit", "connect", "disconnect", "is_connected", "call",
    "is_action_pressed", "is_action_just_pressed", "is_action_just_released", "get_axis", "get_vector",
    "get_node", "get_parent", "emit_signal", "has_node", "get_child", "get_child_count", "queue_free",
    "set_process", "is_visible", "get_children",
};
enum {
    VM_APPEND, VM_PUSH_BACK, VM_PUSH_FRONT, VM_POP_BACK, VM_POP_FRONT, VM_SIZE, VM_CLEAR, VM_HAS, VM_ERASE,
    VM_REMOVE_AT, VM_INSERT, VM_IS_EMPTY, VM_FRONT, VM_BACK, VM_PICK_RANDOM, VM_FIND, VM_SHUFFLE, VM_DUPLICATE,
    VM_LENGTH, VM_LENGTH_SQUARED, VM_NORMALIZED, VM_DOT, VM_CROSS, VM_DISTANCE_TO, VM_LERP, VM_ABS,
    VM_TO_UPPER, VM_TO_LOWER,
    VM_EMIT, VM_CONNECT, VM_DISCONNECT, VM_IS_CONNECTED, VM_CALL,
    VM_IS_ACTION_PRESSED, VM_IS_ACTION_JUST_PRESSED, VM_IS_ACTION_JUST_RELEASED, VM_GET_AXIS, VM_GET_VECTOR,
    VM_GET_NODE, VM_GET_PARENT, VM_EMIT_SIGNAL, VM_HAS_NODE, VM_GET_CHILD, VM_GET_CHILD_COUNT, VM_QUEUE_FREE,
    VM_SET_PROCESS, VM_IS_VISIBLE, VM_GET_CHILDREN, VM_METHOD_COUNT
};
static const char *const host_props[GP_COUNT] = {
    "position", "rotation", "rotation_degrees", "scale", "visible", "text", "name"
};
static const char *const host_methods[GM_COUNT] = {
    "play", "stop", "is_playing", "rotate_x", "rotate_y", "rotate_z", "translate", "hide", "show"
};
static const char *const builtins[] = {
    "print", "printerr", "push_error", "push_warning", "str", "int", "float", "bool", "len", "abs", "sign",
    "min", "max", "clamp", "lerp", "sin", "cos", "tan", "atan2", "sqrt", "pow", "floor", "ceil", "round",
    "randi", "randf", "randi_range", "randf_range", "randomize", "deg_to_rad", "rad_to_deg", "move_toward",
    "posmod", "fmod", "absf", "absi", "minf", "maxf", "mini", "maxi", "clampf", "clampi", "floorf", "ceilf",
    "roundf", "Vector2", "Vector3", "Vector2i", "Vector3i",
};
enum {
    B_PRINT, B_PRINTERR, B_PUSH_ERROR, B_PUSH_WARNING, B_STR, B_INT, B_FLOAT, B_BOOL, B_LEN, B_ABS, B_SIGN,
    B_MIN, B_MAX, B_CLAMP, B_LERP, B_SIN, B_COS, B_TAN, B_ATAN2, B_SQRT, B_POW, B_FLOOR, B_CEIL, B_ROUND,
    B_RANDI, B_RANDF, B_RANDI_RANGE, B_RANDF_RANGE, B_RANDOMIZE, B_DEG_TO_RAD, B_RAD_TO_DEG, B_MOVE_TOWARD,
    B_POSMOD, B_FMOD, B_ABSF, B_ABSI, B_MINF, B_MAXF, B_MINI, B_MAXI, B_CLAMPF, B_CLAMPI, B_FLOORF, B_CEILF,
    B_ROUNDF, B_VECTOR2, B_VECTOR3, B_VECTOR2I, B_VECTOR3I, B_COUNT
};
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

struct GdsVm {
    void *host;
    const uint8_t *mod;
    const char *pool;
    int nameCount, constCount, scriptCount, funcCount, lineCount, instCount, actionCount;
    const uint32_t *names;
    const Script *scripts;
    const Func *funcs;
    const uint16_t *members, *signals;
    const uint8_t *code;
    uint32_t codeSize;
    const uint32_t *lines;
    const InstRec *insts;
    const Override *overrides;
    const Action *actions;
    GdsValue *consts;
    int8_t *nameComp;               // per name: vector component 0..2, or -1
    int8_t *nameProp, *nameHostMethod, *nameVmMethod, *nameBuiltin;
    int16_t (*scriptCallbacks)[4];  // per script: _ready, _process, @init, @onready function (-1: none)

    Conn *conns;
    int connCount, connCap;

    int nodeCount;
    Inst *inst;
    int *firstChild, *nextSibling;

    GdsValue stack[GDS_STACK];
    int sp, depth;
    uint32_t held, down, up;
    uint32_t rng;
    int errors;
    char msg[160];
    struct { const GdsObj *key; int action; } actionCache[16];
    int actionCacheNext;
};

// ------------------------------------------------------------------ values
static inline bool is_obj(const GdsValue *v) { return v->type == GDS_STRING || v->type == GDS_ARRAY; }
static inline void ref(const GdsValue *v) { if (is_obj(v)) v->o->rc++; }
static inline void unref(GdsValue *v);

static void free_obj(GdsValue *v)
{
    if (v->type == GDS_ARRAY) {
        GdsArr *a = (GdsArr *)v->o;
        for (int i = 0; i < a->len; i++)
            unref(&a->v[i]);
        free(a->v);
    }
    free(v->o);
}

static inline void unref(GdsValue *v)
{
    if (is_obj(v) && --v->o->rc == 0)
        free_obj(v);
    v->type = GDS_NIL;
}

void gds_release(GdsValue *v) { unref(v); }

static GdsValue mk_int(int32_t i) { GdsValue v = { .type = GDS_INT }; v.i = i; return v; }
static GdsValue mk_float(int32_t f) { GdsValue v = { .type = GDS_FLOAT }; v.i = f; return v; }
static GdsValue mk_bool(bool b) { GdsValue v = { .type = GDS_BOOL }; v.i = b; return v; }
static GdsValue mk_node(int n) { GdsValue v = { .type = n >= 0 ? GDS_NODE : GDS_NIL }; v.i = n; return v; }
static GdsValue mk_vec(int type, int32_t x, int32_t y, int32_t z)
{
    GdsValue v = { .type = type };
    v.v[0] = x; v.v[1] = y; v.v[2] = type == GDS_VEC3 ? z : 0;
    return v;
}

static GdsValue mk_str_len(const char *s, int len)
{
    GdsStr *o = malloc(sizeof(GdsStr) + len + 1);
    GdsValue v = { .type = GDS_NIL };
    if (!o)
        return v;
    o->h.rc = 1;
    o->len = len;
    memcpy(o->s, s, len);
    o->s[len] = 0;
    v.type = GDS_STRING;
    v.o = &o->h;
    return v;
}

GdsValue gds_str(const char *s) { return mk_str_len(s, strlen(s)); }
static inline GdsStr *S(const GdsValue *v) { return (GdsStr *)v->o; }
static inline GdsArr *A(const GdsValue *v) { return (GdsArr *)v->o; }
const char *gds_cstr(const GdsValue *v) { return v->type == GDS_STRING ? S(v)->s : NULL; }

static GdsValue mk_array(int cap)
{
    GdsArr *a = malloc(sizeof(GdsArr));
    GdsValue v = { .type = GDS_NIL };
    if (!a)
        return v;
    a->h.rc = 1;
    a->len = 0;
    a->cap = cap > 4 ? cap : 4;
    a->v = malloc(a->cap * sizeof(GdsValue));
    v.type = GDS_ARRAY;
    v.o = &a->h;
    return v;
}

static bool arr_reserve(GdsArr *a, int n)
{
    if (n <= a->cap)
        return true;
    int cap = a->cap * 2 > n ? a->cap * 2 : n;
    GdsValue *nv = realloc(a->v, cap * sizeof(GdsValue));
    if (!nv)
        return false;
    a->v = nv;
    a->cap = cap;
    return true;
}

static const char *name(const GdsVm *vm, int id) { return vm->pool + vm->names[id]; }
static const char *type_name(int t)
{
    static const char *const n[] = { "null", "bool", "int", "float", "String", "Vector2", "Vector3", "Array",
                                     "Node", "Input", "Callable", "Signal" };
    return t < COUNT(n) ? n[t] : "?";
}

static bool fail(GdsVm *vm, const char *fmt, ...)
{
    if (vm->msg[0])
        return false;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(vm->msg, sizeof(vm->msg), fmt, ap);
    va_end(ap);
    return false;
}

// ------------------------------------------------------------------ fixed point
static inline int32_t fx_mul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 12); }
static inline int32_t fx_div(int32_t a, int32_t b) { return (int32_t)(((int64_t)a << 12) / b); }

static uint32_t isqrt64(uint64_t x)
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > x)
        bit >>= 2;
    while (bit) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r;
}

static int32_t fx_sqrt(int32_t x) { return x <= 0 ? 0 : (int32_t)isqrt64((uint64_t)x << 12); }

// sin of 20.12 radians, worked in 16.16: Taylor to x^9 on [-pi/2, pi/2] (error < 4e-6)
GDS_ARM static int32_t fx_sin(int32_t x)
{
    const int64_t PI16 = 205887, TAU16 = 411775, HALF16 = 102944;
    int64_t X = ((int64_t)x << 4) % TAU16;
    if (X < 0)
        X += TAU16;
    if (X > PI16)
        X -= TAU16;
    if (X > HALF16)
        X = PI16 - X;
    else if (X < -HALF16)
        X = -PI16 - X;
    int64_t x2 = (X * X) >> 16;
    int64_t t = 65536 - x2 / 72;
    t = 65536 - ((x2 * t) >> 16) / 42;
    t = 65536 - ((x2 * t) >> 16) / 20;
    t = 65536 - ((x2 * t) >> 16) / 6;
    return (int32_t)(((X * t) >> 16) + 8) >> 4;
}

static int32_t fx_cos(int32_t x) { return fx_sin(x + 6434); }   // + pi/2
static int32_t to_fx(double d) { return (int32_t)lround(d * FX_ONE); }
static double from_fx(int32_t f) { return f / (double)FX_ONE; }

static uint32_t rnd(GdsVm *vm)
{
    uint32_t x = vm->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return vm->rng = x;
}

// ------------------------------------------------------------------ strings
typedef struct { char *p; int len, cap; } Buf;

static void buf_put(Buf *b, const char *s, int n)
{
    if (b->len + n + 1 > b->cap) {
        int cap = (b->len + n + 1) * 2;
        char *np = realloc(b->p, cap);
        if (!np)
            return;
        b->p = np;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}

static void buf_str(Buf *b, const char *s) { buf_put(b, s, strlen(s)); }

static void fmt_fixed(char *out, int n, int32_t f, int decimals)
{
    // decimals < 0: Godot style, up to 3 decimals with trailing zeros dropped
    int d = decimals < 0 ? 3 : decimals;
    int64_t scale = 1;
    for (int i = 0; i < d; i++)
        scale *= 10;
    bool neg = f < 0;
    int64_t a = neg ? -(int64_t)f : f;
    int64_t q = (a * scale * 2 + FX_ONE) / (2 * FX_ONE);    // rounded
    int64_t ip = q / scale, fp = q % scale;
    if (d == 0)
        snprintf(out, n, "%s%lld", neg && q ? "-" : "", (long long)ip);
    else
        snprintf(out, n, "%s%lld.%0*lld", neg && q ? "-" : "", (long long)ip, d, (long long)fp);
    if (decimals < 0 && d > 0) {
        int len = strlen(out);
        while (len > 0 && out[len - 1] == '0')
            out[--len] = 0;
        if (len > 0 && out[len - 1] == '.')
            out[--len] = 0;
    }
}

static void to_str(GdsVm *vm, Buf *b, const GdsValue *v, bool quote)
{
    char t[48];
    switch (v->type) {
    case GDS_NIL: buf_str(b, "<null>"); break;
    case GDS_BOOL: buf_str(b, v->i ? "true" : "false"); break;
    case GDS_INT: snprintf(t, sizeof(t), "%ld", (long)v->i); buf_str(b, t); break;
    case GDS_FLOAT: fmt_fixed(t, sizeof(t), v->i, -1); buf_str(b, t); break;
    case GDS_STRING:
        if (quote) buf_str(b, "\"");
        buf_put(b, S(v)->s, S(v)->len);
        if (quote) buf_str(b, "\"");
        break;
    case GDS_VEC2: case GDS_VEC3:
        buf_str(b, "(");
        for (int i = 0; i < (v->type == GDS_VEC3 ? 3 : 2); i++) {
            if (i) buf_str(b, ", ");
            fmt_fixed(t, sizeof(t), v->v[i], -1);
            buf_str(b, t);
        }
        buf_str(b, ")");
        break;
    case GDS_ARRAY:
        buf_str(b, "[");
        for (int i = 0; i < A(v)->len; i++) {
            if (i) buf_str(b, ", ");
            to_str(vm, b, &A(v)->v[i], true);
        }
        buf_str(b, "]");
        break;
    case GDS_NODE: buf_str(b, gds_host_name(vm->host, v->i)); break;
    case GDS_SINGLETON: buf_str(b, "Input"); break;
    case GDS_CALLABLE: buf_str(b, "Callable"); break;
    case GDS_SIGNAL: buf_str(b, "Signal"); break;
    }
}

static GdsValue buf_value(Buf *b)
{
    GdsValue v = mk_str_len(b->p ? b->p : "", b->len);
    free(b->p);
    return v;
}

static int utf8_len(const char *s, int n)
{
    int c = 0;
    for (int i = 0; i < n; i++)
        c += (s[i] & 0xC0) != 0x80;
    return c;
}

// "Puntos: %d" % x   and   "%s tiene %03d" % [a, b]
static bool format(GdsVm *vm, const GdsValue *fmt, const GdsValue *arg, GdsValue *out)
{
    const GdsValue *args = arg;
    int argc = 1;
    if (arg->type == GDS_ARRAY) {
        args = A(arg)->v;
        argc = A(arg)->len;
    }
    Buf b = { 0 };
    int ai = 0;
    const char *s = S(fmt)->s;
    for (int i = 0; s[i]; i++) {
        if (s[i] != '%') {
            buf_put(&b, s + i, 1);
            continue;
        }
        i++;
        if (s[i] == '%') {
            buf_str(&b, "%");
            continue;
        }
        bool zero = false, left = false, plus = false;
        for (;; i++) {
            if (s[i] == '0') zero = true;
            else if (s[i] == '-') left = true;
            else if (s[i] == '+') plus = true;
            else break;
        }
        int width = 0, prec = -1;
        while (s[i] >= '0' && s[i] <= '9')
            width = width * 10 + (s[i++] - '0');
        if (s[i] == '.') {
            prec = 0;
            i++;
            while (s[i] >= '0' && s[i] <= '9')
                prec = prec * 10 + (s[i++] - '0');
        }
        char conv = s[i];
        if (!conv)
            break;
        if (ai >= argc) {
            free(b.p);
            return fail(vm, "faltan argumentos para el formato \"%s\"", s);
        }
        const GdsValue *a = &args[ai++];
        char t[64];
        Buf tmp = { 0 };
        if (conv == 'd' || conv == 'i' || conv == 'x' || conv == 'X') {
            long n = a->type == GDS_FLOAT ? a->i / FX_ONE : (long)a->i;
            snprintf(t, sizeof(t), conv == 'x' ? "%lx" : conv == 'X' ? "%lX" : (plus ? "%+ld" : "%ld"), n);
            buf_str(&tmp, t);
        } else if (conv == 'f') {
            int32_t f = a->type == GDS_INT ? a->i * FX_ONE : a->i;
            fmt_fixed(t, sizeof(t), f, prec < 0 ? 6 : prec > 6 ? 6 : prec);
            if (plus && f >= 0)
                buf_str(&tmp, "+");
            buf_str(&tmp, t);
        } else if (conv == 's' || conv == 'v') {
            to_str(vm, &tmp, a, false);
        } else if (conv == 'c') {
            snprintf(t, sizeof(t), "%c", (char)a->i);
            buf_str(&tmp, t);
        } else {
            free(b.p);
            free(tmp.p);
            return fail(vm, "formato %%%c no soportado", conv);
        }
        int len = tmp.len;
        if (!left)
            for (int k = len; k < width; k++) {
                // zero padding goes after the sign
                if (zero && k == len && tmp.p && tmp.p[0] == '-') {
                    buf_str(&b, "-");
                    memmove(tmp.p, tmp.p + 1, tmp.len--);
                }
                buf_str(&b, zero ? "0" : " ");
            }
        if (tmp.p)
            buf_put(&b, tmp.p, tmp.len);
        if (left)
            for (int k = len; k < width; k++)
                buf_str(&b, " ");
        free(tmp.p);
    }
    *out = buf_value(&b);
    return true;
}

// ------------------------------------------------------------------ operators
static bool truthy(const GdsValue *v)
{
    switch (v->type) {
    case GDS_NIL: return false;
    case GDS_BOOL: case GDS_INT: case GDS_FLOAT: return v->i != 0;
    case GDS_STRING: return S(v)->len > 0;
    case GDS_ARRAY: return A(v)->len > 0;
    case GDS_VEC2: case GDS_VEC3: return v->v[0] || v->v[1] || v->v[2];
    default: return true;
    }
}

static inline bool is_num(const GdsValue *v) { return v->type == GDS_INT || v->type == GDS_FLOAT || v->type == GDS_BOOL; }
static inline int32_t as_fx(const GdsValue *v) { return v->type == GDS_FLOAT ? v->i : v->i * FX_ONE; }
static inline int32_t as_int(const GdsValue *v) { return v->type == GDS_FLOAT ? v->i / FX_ONE : v->i; }
static inline bool is_vec(const GdsValue *v) { return v->type == GDS_VEC2 || v->type == GDS_VEC3; }

static bool equal(const GdsValue *a, const GdsValue *b)
{
    if (is_num(a) && is_num(b)) {
        if (a->type == GDS_FLOAT || b->type == GDS_FLOAT)
            return as_fx(a) == as_fx(b);
        return a->i == b->i;
    }
    if (a->type != b->type)
        return false;
    switch (a->type) {
    case GDS_NIL: return true;
    case GDS_STRING: return S(a)->len == S(b)->len && !memcmp(S(a)->s, S(b)->s, S(a)->len);
    case GDS_VEC2: case GDS_VEC3: return !memcmp(a->v, b->v, sizeof(a->v));
    case GDS_ARRAY:
        if (A(a)->len != A(b)->len)
            return false;
        for (int i = 0; i < A(a)->len; i++)
            if (!equal(&A(a)->v[i], &A(b)->v[i]))
                return false;
        return true;
    case GDS_CALLABLE: case GDS_SIGNAL: return a->r.node == b->r.node && a->r.id == b->r.id;
    default: return a->i == b->i;
    }
}

GDS_ARM static bool binop(GdsVm *vm, int op, GdsValue *a, GdsValue *b, GdsValue *out)
{
    if (op == OP_EQ || op == OP_NE) {
        bool e = equal(a, b);
        *out = mk_bool(op == OP_EQ ? e : !e);
        return true;
    }
    if (op == OP_IN) {
        if (b->type == GDS_ARRAY) {
            for (int i = 0; i < A(b)->len; i++)
                if (equal(a, &A(b)->v[i])) {
                    *out = mk_bool(true);
                    return true;
                }
            *out = mk_bool(false);
            return true;
        }
        if (b->type == GDS_STRING && a->type == GDS_STRING) {
            *out = mk_bool(strstr(S(b)->s, S(a)->s) != NULL);
            return true;
        }
        return fail(vm, "operador `in` no válido con %s", type_name(b->type));
    }
    // numbers
    if (is_num(a) && is_num(b)) {
        bool fl = a->type == GDS_FLOAT || b->type == GDS_FLOAT;
        if (op >= OP_BAND && op <= OP_SHR) {
            if (fl)
                return fail(vm, "operador de bits con float");
            int32_t x = a->i, y = b->i, r = 0;
            switch (op) {
            case OP_BAND: r = x & y; break;
            case OP_BOR: r = x | y; break;
            case OP_BXOR: r = x ^ y; break;
            case OP_SHL: r = (int32_t)((uint32_t)x << (y & 31)); break;
            case OP_SHR: r = x >> (y & 31); break;
            }
            *out = mk_int(r);
            return true;
        }
        if (op >= OP_LT && op <= OP_GE) {
            int32_t x = fl ? as_fx(a) : a->i, y = fl ? as_fx(b) : b->i;
            bool r = op == OP_LT ? x < y : op == OP_LE ? x <= y : op == OP_GT ? x > y : x >= y;
            *out = mk_bool(r);
            return true;
        }
        if (!fl) {
            int32_t x = a->i, y = b->i;
            switch (op) {
            case OP_ADD: *out = mk_int((int32_t)((uint32_t)x + (uint32_t)y)); return true;
            case OP_SUB: *out = mk_int((int32_t)((uint32_t)x - (uint32_t)y)); return true;
            case OP_MUL: *out = mk_int((int32_t)((uint32_t)x * (uint32_t)y)); return true;
            case OP_DIV: if (!y) return fail(vm, "división entre cero"); *out = mk_int(x / y); return true;
            case OP_MOD: if (!y) return fail(vm, "módulo entre cero"); *out = mk_int(x % y); return true;
            case OP_POW:
                if (y >= 0) {
                    int32_t r = 1;
                    while (y--) r *= x;
                    *out = mk_int(r);
                    return true;
                }
                *out = mk_float(to_fx(pow(x, y)));
                return true;
            }
        } else {
            int32_t x = as_fx(a), y = as_fx(b);
            switch (op) {
            case OP_ADD: *out = mk_float(x + y); return true;
            case OP_SUB: *out = mk_float(x - y); return true;
            case OP_MUL: *out = mk_float(fx_mul(x, y)); return true;
            case OP_DIV: if (!y) return fail(vm, "división entre cero"); *out = mk_float(fx_div(x, y)); return true;
            case OP_MOD: if (!y) return fail(vm, "módulo entre cero");
                *out = mk_float(x - (int32_t)((((int64_t)x << 12) / y) >> 12) * y);
                return true;
            case OP_POW: *out = mk_float(to_fx(pow(from_fx(x), from_fx(y)))); return true;
            }
        }
    }
    // vectors
    if (is_vec(a) || is_vec(b)) {
        int t = is_vec(a) ? a->type : b->type;
        int n = t == GDS_VEC3 ? 3 : 2;
        GdsValue r = mk_vec(t, 0, 0, 0);
        if (is_vec(a) && is_vec(b) && a->type == b->type) {
            for (int i = 0; i < n; i++) {
                int32_t x = a->v[i], y = b->v[i];
                switch (op) {
                case OP_ADD: r.v[i] = x + y; break;
                case OP_SUB: r.v[i] = x - y; break;
                case OP_MUL: r.v[i] = fx_mul(x, y); break;
                case OP_DIV: if (!y) return fail(vm, "división entre cero"); r.v[i] = fx_div(x, y); break;
                default: return fail(vm, "operador no válido entre vectores");
                }
            }
            *out = r;
            return true;
        }
        if (is_vec(a) && is_num(b) && (op == OP_MUL || op == OP_DIV)) {
            int32_t y = as_fx(b);
            if (op == OP_DIV && !y)
                return fail(vm, "división entre cero");
            for (int i = 0; i < n; i++)
                r.v[i] = op == OP_MUL ? fx_mul(a->v[i], y) : fx_div(a->v[i], y);
            *out = r;
            return true;
        }
        if (is_num(a) && is_vec(b) && op == OP_MUL) {
            int32_t x = as_fx(a);
            for (int i = 0; i < n; i++)
                r.v[i] = fx_mul(x, b->v[i]);
            *out = r;
            return true;
        }
    }
    // strings
    if (a->type == GDS_STRING && op == OP_ADD && b->type == GDS_STRING) {
        Buf bb = { 0 };
        buf_put(&bb, S(a)->s, S(a)->len);
        buf_put(&bb, S(b)->s, S(b)->len);
        *out = buf_value(&bb);
        return true;
    }
    if (a->type == GDS_STRING && op == OP_MOD)
        return format(vm, a, b, out);
    if (a->type == GDS_STRING && b->type == GDS_STRING && op >= OP_LT && op <= OP_GE) {
        int c = strcmp(S(a)->s, S(b)->s);
        *out = mk_bool(op == OP_LT ? c < 0 : op == OP_LE ? c <= 0 : op == OP_GT ? c > 0 : c >= 0);
        return true;
    }
    if (a->type == GDS_ARRAY && b->type == GDS_ARRAY && op == OP_ADD) {
        GdsValue r = mk_array(A(a)->len + A(b)->len);
        if (r.type != GDS_ARRAY)
            return fail(vm, "sin memoria");
        for (int k = 0; k < 2; k++) {
            GdsArr *src = A(k ? b : a);
            for (int i = 0; i < src->len; i++) {
                ref(&src->v[i]);
                A(&r)->v[A(&r)->len++] = src->v[i];
            }
        }
        *out = r;
        return true;
    }
    static const char *const ops[] = { "+", "-", "*", "/", "%", "**" };
    const char *o = op >= OP_ADD && op <= OP_POW ? ops[op - OP_ADD] : "?";
    if (a->type == GDS_STRING && op == OP_ADD)
        return fail(vm, "no se puede sumar String y %s: usa str() o el formato %%", type_name(b->type));
    return fail(vm, "operador %s no válido entre %s y %s", o, type_name(a->type), type_name(b->type));
}

// ------------------------------------------------------------------ nodes and members
GDS_ARM static int find_member(const GdsVm *vm, int node, int nameId)
{
    const Inst *in = &vm->inst[node];
    if (in->script < 0)
        return -1;
    const Script *sc = &vm->scripts[in->script];
    for (int i = 0; i < sc->memberCount; i++)
        if (vm->members[sc->firstMember + i] == nameId)
            return i;
    return -1;
}

GDS_ARM static int find_func(const GdsVm *vm, int node, int nameId)
{
    if (node < 0 || node >= vm->nodeCount || vm->inst[node].script < 0)
        return -1;
    const Script *sc = &vm->scripts[vm->inst[node].script];
    for (int i = 0; i < sc->funcCount; i++)
        if (vm->funcs[sc->firstFunc + i].name == nameId)
            return sc->firstFunc + i;
    return -1;
}

static bool has_script_signal(const GdsVm *vm, int node, int nameId)
{
    if (vm->inst[node].script < 0)
        return false;
    const Script *sc = &vm->scripts[vm->inst[node].script];
    for (int i = 0; i < sc->signalCount; i++)
        if (vm->signals[sc->firstSignal + i] == nameId)
            return true;
    return false;
}

static int child_named(const GdsVm *vm, int node, const char *nm, int len)
{
    for (int c = vm->firstChild[node]; c >= 0; c = vm->nextSibling[c]) {
        const char *cn = gds_host_name(vm->host, c);
        if ((int)strlen(cn) == len && !memcmp(cn, nm, len))
            return c;
    }
    return -1;
}

static int find_path(const GdsVm *vm, int from, const char *path)
{
    int cur = from;
    const char *p = path;
    if (!*p)
        return from;
    while (*p && cur >= 0) {
        const char *e = strchr(p, '/');
        int len = e ? (int)(e - p) : (int)strlen(p);
        if (len == 2 && p[0] == '.' && p[1] == '.')
            cur = gds_host_parent(vm->host, cur);
        else if (!(len == 1 && p[0] == '.') && len > 0)
            cur = child_named(vm, cur, p, len);
        p += len;
        if (*p == '/')
            p++;
    }
    return cur;
}

static void free_subtree(GdsVm *vm, int node)
{
    vm->inst[node].freed = true;
    for (int c = vm->firstChild[node]; c >= 0; c = vm->nextSibling[c])
        free_subtree(vm, c);
}

GDS_ARM static bool get_prop(GdsVm *vm, GdsValue *obj, int nameId, GdsValue *out)
{
    if (is_vec(obj)) {
        int c = vm->nameComp[nameId];
        if (c < 0 || (c == 2 && obj->type == GDS_VEC2))
            return fail(vm, "%s no tiene .%s", type_name(obj->type), name(vm, nameId));
        *out = mk_float(obj->v[c]);
        return true;
    }
    if (obj->type == GDS_NODE) {
        int node = obj->i;
        int m = find_member(vm, node, nameId);
        if (m >= 0) {
            *out = vm->inst[node].members[m];
            ref(out);
            return true;
        }
        int p = vm->nameProp[nameId];
        if (p >= 0 && gds_host_get(vm->host, node, p, out))
            return true;
        if (has_script_signal(vm, node, nameId) || gds_host_has_signal(vm->host, node, name(vm, nameId))) {
            out->type = GDS_SIGNAL;
            out->r.node = node;
            out->r.id = nameId;
            return true;
        }
        return fail(vm, "el nodo %s no tiene la propiedad %s", gds_host_name(vm->host, node), name(vm, nameId));
    }
    return fail(vm, "%s no tiene la propiedad %s", type_name(obj->type), name(vm, nameId));
}

// sets obj.name = val; obj becomes the updated value (vectors are values, so the caller stores it back)
GDS_ARM static bool set_prop(GdsVm *vm, GdsValue *obj, int nameId, GdsValue *val)
{
    if (is_vec(obj)) {
        int c = vm->nameComp[nameId];
        if (c < 0 || (c == 2 && obj->type == GDS_VEC2))
            return fail(vm, "%s no tiene .%s", type_name(obj->type), name(vm, nameId));
        if (!is_num(val))
            return fail(vm, "no se puede asignar %s a .%s", type_name(val->type), name(vm, nameId));
        obj->v[c] = as_fx(val);
        return true;
    }
    if (obj->type == GDS_NODE) {
        int node = obj->i;
        int m = find_member(vm, node, nameId);
        if (m >= 0) {
            GdsValue *slot = &vm->inst[node].members[m];
            unref(slot);
            *slot = *val;
            ref(slot);
            return true;
        }
        int p = vm->nameProp[nameId];
        if (p >= 0 && gds_host_set(vm->host, node, p, val))
            return true;
        return fail(vm, "no se puede asignar %s en el nodo %s", name(vm, nameId), gds_host_name(vm->host, node));
    }
    return fail(vm, "no se puede asignar .%s en %s", name(vm, nameId), type_name(obj->type));
}

static bool get_index(GdsVm *vm, GdsValue *obj, GdsValue *idx, GdsValue *out)
{
    if (idx->type != GDS_INT)
        return fail(vm, "el índice debe ser int, no %s", type_name(idx->type));
    int i = idx->i;
    if (obj->type == GDS_ARRAY) {
        GdsArr *a = A(obj);
        if (i < 0)
            i += a->len;
        if (i < 0 || i >= a->len)
            return fail(vm, "índice %d fuera del array (tamaño %d)", idx->i, a->len);
        *out = a->v[i];
        ref(out);
        return true;
    }
    if (obj->type == GDS_STRING) {
        GdsStr *s = S(obj);
        if (i < 0)
            i += s->len;
        if (i < 0 || i >= s->len)
            return fail(vm, "índice %d fuera del String", idx->i);
        *out = mk_str_len(s->s + i, 1);
        return true;
    }
    if (is_vec(obj)) {
        int n = obj->type == GDS_VEC3 ? 3 : 2;
        if (i < 0 || i >= n)
            return fail(vm, "índice %d fuera del vector", i);
        *out = mk_float(obj->v[i]);
        return true;
    }
    return fail(vm, "no se puede indexar %s", type_name(obj->type));
}

static bool set_index(GdsVm *vm, GdsValue *obj, GdsValue *idx, GdsValue *val)
{
    if (idx->type != GDS_INT)
        return fail(vm, "el índice debe ser int");
    int i = idx->i;
    if (obj->type == GDS_ARRAY) {
        GdsArr *a = A(obj);
        if (i < 0)
            i += a->len;
        if (i < 0 || i >= a->len)
            return fail(vm, "índice %d fuera del array (tamaño %d)", idx->i, a->len);
        unref(&a->v[i]);
        a->v[i] = *val;
        ref(val);
        return true;
    }
    if (is_vec(obj)) {
        int n = obj->type == GDS_VEC3 ? 3 : 2;
        if (i < 0 || i >= n || !is_num(val))
            return fail(vm, "asignación no válida al vector");
        obj->v[i] = as_fx(val);
        return true;
    }
    return fail(vm, "no se puede asignar por índice en %s", type_name(obj->type));
}

// ------------------------------------------------------------------ calls
GDS_ITCM static bool run(GdsVm *vm, int self, int fi, int argc);

static bool push(GdsVm *vm, GdsValue v)
{
    if (vm->sp >= GDS_STACK) {
        unref(&v);
        return fail(vm, "pila llena");
    }
    vm->stack[vm->sp++] = v;
    return true;
}

// calls function fi on node with argc values copied from args; the result is stored in *ret (owned)
GDS_ARM static bool call_with(GdsVm *vm, int node, int fi, int argc, const GdsValue *args, GdsValue *ret)
{
    const Func *f = &vm->funcs[fi];
    if (argc > f->nparams)
        argc = f->nparams;     // signal handlers may take fewer arguments than the signal sends
    for (int i = 0; i < argc; i++) {
        GdsValue v = args[i];
        ref(&v);
        if (!push(vm, v))
            return false;
    }
    if (!run(vm, node, fi, argc))
        return false;
    *ret = vm->stack[--vm->sp];
    return true;
}

static bool emit_signal(GdsVm *vm, int node, int nameId, int argc, const GdsValue *args)
{
    for (int i = 0; i < vm->connCount; i++) {
        Conn c = vm->conns[i];
        if (c.src != node || c.signal != nameId)
            continue;
        if (c.target < 0 || vm->inst[c.target].freed)
            continue;
        int fi = find_func(vm, c.target, c.method);
        if (fi < 0)
            return fail(vm, "la señal %s está conectada a %s, que no existe en %s", name(vm, nameId),
                        name(vm, c.method), gds_host_name(vm->host, c.target));
        GdsValue r;
        if (!call_with(vm, c.target, fi, argc, args, &r))
            return false;
        unref(&r);
    }
    return true;
}

static bool connect(GdsVm *vm, int src, int sig, int target, int method)
{
    for (int i = 0; i < vm->connCount; i++) {
        Conn c = vm->conns[i];
        if (c.src == src && c.signal == sig && c.target == target && c.method == method)
            return true;
    }
    if (vm->connCount == vm->connCap) {
        int cap = vm->connCap ? vm->connCap * 2 : 16;
        Conn *n = realloc(vm->conns, cap * sizeof(Conn));
        if (!n)
            return fail(vm, "sin memoria");
        vm->conns = n;
        vm->connCap = cap;
    }
    vm->conns[vm->connCount++] = (Conn){ (int16_t)src, (uint16_t)sig, (int16_t)target, (uint16_t)method };
    return true;
}

GDS_ARM static uint32_t action_mask(GdsVm *vm, const GdsValue *a, bool *ok)
{
    const char *s = gds_cstr(a);
    *ok = false;
    if (!s) {
        fail(vm, "el nombre de la acción debe ser un String");
        return 0;
    }
    // the names are almost always constants in the code (immortal strings): remember where they point
    const GdsObj *key = a->o;
    bool constant = key->rc >= IMMORTAL / 2;
    if (constant)
        for (int i = 0; i < ACTION_CACHE; i++)
            if (vm->actionCache[i].key == key) {
                *ok = true;
                return vm->actions[vm->actionCache[i].action].mask;
            }
    for (int i = 0; i < vm->actionCount; i++)
        if (!strcmp(name(vm, vm->actions[i].name), s)) {
            if (constant) {
                vm->actionCache[vm->actionCacheNext].key = key;
                vm->actionCache[vm->actionCacheNext].action = i;
                vm->actionCacheNext = (vm->actionCacheNext + 1) % ACTION_CACHE;
            }
            *ok = true;
            return vm->actions[i].mask;
        }
    fail(vm, "la acción \"%s\" no existe en el Input Map del proyecto", s);
    return 0;
}

#define NEED(n) do { if (argc != (n)) return fail(vm, "%s() espera %d argumentos", mname, (n)); } while (0)

static bool vec_len2(const GdsValue *v, uint64_t *out)
{
    int64_t s = 0;
    for (int i = 0; i < 3; i++)
        s += (int64_t)v->v[i] * v->v[i];
    *out = (uint64_t)s;
    return true;
}

GDS_ARM static bool call_method(GdsVm *vm, int self, GdsValue *obj, int nameId, int argc, GdsValue *args, GdsValue *out)
{
    const char *mname = name(vm, nameId);
    int m = vm->nameVmMethod[nameId];
    out->type = GDS_NIL;

    if (obj->type == GDS_NODE) {
        int node = obj->i;
        int fi = find_func(vm, node, nameId);
        if (fi >= 0)
            return call_with(vm, node, fi, argc, args, out);
        switch (m) {
        case VM_GET_NODE: case VM_HAS_NODE: {
            NEED(1);
            const char *p = gds_cstr(&args[0]);
            if (!p)
                return fail(vm, "%s() espera una ruta (String)", mname);
            int n = find_path(vm, node, p);
            if (m == VM_HAS_NODE) {
                *out = mk_bool(n >= 0);
                return true;
            }
            if (n < 0)
                return fail(vm, "no existe el nodo \"%s\" desde %s", p, gds_host_name(vm->host, node));
            *out = mk_node(n);
            return true;
        }
        case VM_GET_PARENT: *out = mk_node(gds_host_parent(vm->host, node)); return true;
        case VM_GET_CHILD_COUNT: {
            int c = 0;
            for (int k = vm->firstChild[node]; k >= 0; k = vm->nextSibling[k]) c++;
            *out = mk_int(c);
            return true;
        }
        case VM_GET_CHILDREN: {
            GdsValue r = mk_array(4);
            if (r.type != GDS_ARRAY) return fail(vm, "sin memoria");
            for (int k = vm->firstChild[node]; k >= 0; k = vm->nextSibling[k]) {
                if (!arr_reserve(A(&r), A(&r)->len + 1)) { unref(&r); return fail(vm, "sin memoria"); }
                A(&r)->v[A(&r)->len++] = mk_node(k);
            }
            *out = r;
            return true;
        }
        case VM_GET_CHILD: {
            NEED(1);
            int want = as_int(&args[0]), c = 0;
            for (int k = vm->firstChild[node]; k >= 0; k = vm->nextSibling[k], c++)
                if (c == want) {
                    *out = mk_node(k);
                    return true;
                }
            return fail(vm, "get_child(%d): índice fuera de rango", want);
        }
        case VM_EMIT_SIGNAL: {
            if (argc < 1 || !gds_cstr(&args[0]))
                return fail(vm, "emit_signal() espera el nombre de la señal");
            const char *sn = gds_cstr(&args[0]);
            for (int k = 0; k < vm->nameCount; k++)
                if (!strcmp(name(vm, k), sn))
                    return emit_signal(vm, node, k, argc - 1, args + 1);
            return true;   // nothing can be connected to a name no script mentions
        }
        case VM_QUEUE_FREE:
            free_subtree(vm, node);
            gds_host_queue_free(vm->host, node);
            return true;
        case VM_SET_PROCESS: NEED(1); vm->inst[node].process = truthy(&args[0]); return true;
        case VM_IS_VISIBLE: {
            GdsValue v;
            if (!gds_host_get(vm->host, node, GP_VISIBLE, &v))
                return fail(vm, "is_visible() no disponible");
            *out = v;
            return true;
        }
        }
        int hm = vm->nameHostMethod[nameId];
        if (hm >= 0 && gds_host_call(vm->host, node, hm, argc, args, out))
            return true;
        return fail(vm, "el nodo %s no tiene el método %s()", gds_host_name(vm->host, node), mname);
    }

    if (obj->type == GDS_ARRAY) {
        GdsArr *a = A(obj);
        switch (m) {
        case VM_APPEND: case VM_PUSH_BACK:
            NEED(1);
            if (!arr_reserve(a, a->len + 1)) return fail(vm, "sin memoria");
            a->v[a->len] = args[0];
            ref(&args[0]);
            a->len++;
            return true;
        case VM_PUSH_FRONT: case VM_INSERT: {
            int at = 0;
            GdsValue *v = &args[0];
            if (m == VM_INSERT) {
                NEED(2);
                at = as_int(&args[0]);
                v = &args[1];
                if (at < 0) at += a->len;
                if (at < 0 || at > a->len) return fail(vm, "insert(): posición fuera del array");
            } else {
                NEED(1);
            }
            if (!arr_reserve(a, a->len + 1)) return fail(vm, "sin memoria");
            memmove(&a->v[at + 1], &a->v[at], (a->len - at) * sizeof(GdsValue));
            a->v[at] = *v;
            ref(v);
            a->len++;
            return true;
        }
        case VM_POP_BACK:
            if (a->len) *out = a->v[--a->len];
            return true;
        case VM_POP_FRONT:
            if (a->len) {
                *out = a->v[0];
                memmove(&a->v[0], &a->v[1], (--a->len) * sizeof(GdsValue));
            }
            return true;
        case VM_SIZE: *out = mk_int(a->len); return true;
        case VM_IS_EMPTY: *out = mk_bool(a->len == 0); return true;
        case VM_CLEAR:
            for (int i = 0; i < a->len; i++) unref(&a->v[i]);
            a->len = 0;
            return true;
        case VM_HAS: case VM_FIND: case VM_ERASE: {
            NEED(1);
            int at = -1;
            for (int i = 0; i < a->len; i++)
                if (equal(&a->v[i], &args[0])) { at = i; break; }
            if (m == VM_HAS) { *out = mk_bool(at >= 0); return true; }
            if (m == VM_FIND) { *out = mk_int(at); return true; }
            if (at >= 0) {
                unref(&a->v[at]);
                memmove(&a->v[at], &a->v[at + 1], (--a->len - at) * sizeof(GdsValue));
            }
            return true;
        }
        case VM_REMOVE_AT: {
            NEED(1);
            int at = as_int(&args[0]);
            if (at < 0) at += a->len;
            if (at < 0 || at >= a->len) return fail(vm, "remove_at(%d): fuera del array", at);
            unref(&a->v[at]);
            memmove(&a->v[at], &a->v[at + 1], (--a->len - at) * sizeof(GdsValue));
            return true;
        }
        case VM_FRONT: case VM_BACK:
            if (!a->len) return fail(vm, "%s() en un array vacío", mname);
            *out = a->v[m == VM_FRONT ? 0 : a->len - 1];
            ref(out);
            return true;
        case VM_PICK_RANDOM:
            if (!a->len) return true;
            *out = a->v[rnd(vm) % a->len];
            ref(out);
            return true;
        case VM_SHUFFLE:
            for (int i = a->len - 1; i > 0; i--) {
                int j = rnd(vm) % (i + 1);
                GdsValue t = a->v[i]; a->v[i] = a->v[j]; a->v[j] = t;
            }
            return true;
        case VM_DUPLICATE: {
            GdsValue r = mk_array(a->len);
            if (r.type != GDS_ARRAY) return fail(vm, "sin memoria");
            for (int i = 0; i < a->len; i++) {
                ref(&a->v[i]);
                A(&r)->v[i] = a->v[i];
            }
            A(&r)->len = a->len;
            *out = r;
            return true;
        }
        }
        return fail(vm, "Array no tiene el método %s()", mname);
    }

    if (obj->type == GDS_STRING) {
        GdsStr *s = S(obj);
        switch (m) {
        case VM_LENGTH: *out = mk_int(utf8_len(s->s, s->len)); return true;
        case VM_IS_EMPTY: *out = mk_bool(s->len == 0); return true;
        case VM_TO_UPPER: case VM_TO_LOWER: {
            GdsValue r = mk_str_len(s->s, s->len);
            for (int i = 0; i < s->len; i++) {
                char c = S(&r)->s[i];
                if (m == VM_TO_UPPER && c >= 'a' && c <= 'z') c -= 32;
                if (m == VM_TO_LOWER && c >= 'A' && c <= 'Z') c += 32;
                S(&r)->s[i] = c;
            }
            *out = r;
            return true;
        }
        case VM_FIND: {
            NEED(1);
            const char *n = gds_cstr(&args[0]);
            const char *p = n ? strstr(s->s, n) : NULL;
            *out = mk_int(p ? (int)(p - s->s) : -1);
            return true;
        }
        }
        return fail(vm, "String no tiene el método %s()", mname);
    }

    if (is_vec(obj)) {
        int n = obj->type == GDS_VEC3 ? 3 : 2;
        uint64_t l2;
        switch (m) {
        case VM_LENGTH: vec_len2(obj, &l2); *out = mk_float((int32_t)isqrt64(l2)); return true;
        case VM_LENGTH_SQUARED: vec_len2(obj, &l2); *out = mk_float((int32_t)(l2 >> 12)); return true;
        case VM_NORMALIZED: {
            vec_len2(obj, &l2);
            int32_t l = (int32_t)isqrt64(l2);
            *out = *obj;
            if (l)
                for (int i = 0; i < n; i++) out->v[i] = fx_div(obj->v[i], l);
            return true;
        }
        case VM_ABS:
            *out = *obj;
            for (int i = 0; i < n; i++) out->v[i] = out->v[i] < 0 ? -out->v[i] : out->v[i];
            return true;
        case VM_DOT: case VM_DISTANCE_TO: case VM_CROSS: case VM_LERP: {
            if (argc < 1 || args[0].type != obj->type) return fail(vm, "%s() espera un %s", mname, type_name(obj->type));
            const int32_t *a = obj->v, *b = args[0].v;
            if (m == VM_DOT) {
                int64_t d = 0;
                for (int i = 0; i < n; i++) d += (int64_t)a[i] * b[i];
                *out = mk_float((int32_t)(d >> 12));
            } else if (m == VM_DISTANCE_TO) {
                GdsValue d = *obj;
                for (int i = 0; i < n; i++) d.v[i] = a[i] - b[i];
                vec_len2(&d, &l2);
                *out = mk_float((int32_t)isqrt64(l2));
            } else if (m == VM_CROSS) {
                if (n != 3) return fail(vm, "cross() de Vector2 no soportado");
                *out = mk_vec(GDS_VEC3, fx_mul(a[1], b[2]) - fx_mul(a[2], b[1]), fx_mul(a[2], b[0]) - fx_mul(a[0], b[2]),
                              fx_mul(a[0], b[1]) - fx_mul(a[1], b[0]));
            } else {
                NEED(2);
                int32_t w = as_fx(&args[1]);
                *out = *obj;
                for (int i = 0; i < n; i++) out->v[i] = a[i] + fx_mul(b[i] - a[i], w);
            }
            return true;
        }
        }
        return fail(vm, "%s no tiene el método %s()", type_name(obj->type), mname);
    }

    if (obj->type == GDS_SIGNAL) {
        switch (m) {
        case VM_EMIT: return emit_signal(vm, obj->r.node, obj->r.id, argc, args);
        case VM_CONNECT: case VM_DISCONNECT: case VM_IS_CONNECTED: {
            if (argc < 1 || args[0].type != GDS_CALLABLE) return fail(vm, "%s() espera una función", mname);
            int target = args[0].r.node, method = vm->funcs[args[0].r.id].name;
            if (m == VM_CONNECT) return connect(vm, obj->r.node, obj->r.id, target, method);
            for (int i = 0; i < vm->connCount; i++) {
                Conn c = vm->conns[i];
                if (c.src == obj->r.node && c.signal == obj->r.id && c.target == target && c.method == method) {
                    if (m == VM_IS_CONNECTED) { *out = mk_bool(true); return true; }
                    vm->conns[i] = vm->conns[--vm->connCount];
                    return true;
                }
            }
            if (m == VM_IS_CONNECTED) *out = mk_bool(false);
            return true;
        }
        }
        return fail(vm, "Signal no tiene el método %s()", mname);
    }

    if (obj->type == GDS_CALLABLE && m == VM_CALL)
        return call_with(vm, obj->r.node, obj->r.id, argc, args, out);

    if (obj->type == GDS_SINGLETON) {
        bool ok;
        switch (m) {
        case VM_IS_ACTION_PRESSED: case VM_IS_ACTION_JUST_PRESSED: case VM_IS_ACTION_JUST_RELEASED: {
            if (argc < 1) return fail(vm, "%s() espera el nombre de la acción", mname);
            uint32_t k = action_mask(vm, &args[0], &ok);
            if (!ok) return false;
            uint32_t st = m == VM_IS_ACTION_PRESSED ? vm->held : m == VM_IS_ACTION_JUST_PRESSED ? vm->down : vm->up;
            *out = mk_bool((st & k) != 0);
            return true;
        }
        case VM_GET_AXIS: {
            NEED(2);
            uint32_t neg = action_mask(vm, &args[0], &ok);
            if (!ok) return false;
            uint32_t pos = action_mask(vm, &args[1], &ok);
            if (!ok) return false;
            *out = mk_float(((vm->held & pos) ? FX_ONE : 0) - ((vm->held & neg) ? FX_ONE : 0));
            return true;
        }
        case VM_GET_VECTOR: {
            NEED(4);
            uint32_t k[4];
            for (int i = 0; i < 4; i++) {
                k[i] = action_mask(vm, &args[i], &ok);
                if (!ok) return false;
            }
            int32_t x = ((vm->held & k[1]) ? FX_ONE : 0) - ((vm->held & k[0]) ? FX_ONE : 0);
            int32_t y = ((vm->held & k[3]) ? FX_ONE : 0) - ((vm->held & k[2]) ? FX_ONE : 0);
            if (x && y) {   // diagonals have length 1
                x = x > 0 ? 2896 : -2896;
                y = y > 0 ? 2896 : -2896;
            }
            *out = mk_vec(GDS_VEC2, x, y, 0);
            return true;
        }
        }
        return fail(vm, "Input no tiene el método %s()", mname);
    }
    (void)self;
    return fail(vm, "%s no tiene el método %s()", type_name(obj->type), mname);
}

static bool num_args(GdsVm *vm, const char *fn, int argc, const GdsValue *args)
{
    for (int i = 0; i < argc; i++)
        if (!is_num(&args[i]))
            return fail(vm, "%s() espera números, no %s", fn, type_name(args[i].type));
    return true;
}

static bool any_float(int argc, const GdsValue *args)
{
    for (int i = 0; i < argc; i++)
        if (args[i].type == GDS_FLOAT)
            return true;
    return false;
}

GDS_ARM static bool builtin(GdsVm *vm, int nameId, int argc, GdsValue *args, GdsValue *out)
{
    int b = vm->nameBuiltin[nameId];
    const char *fn = name(vm, nameId);
    out->type = GDS_NIL;
    switch (b) {
    case B_PRINT: case B_PRINTERR: case B_PUSH_ERROR: case B_PUSH_WARNING: case B_STR: {
        Buf bb = { 0 };
        for (int i = 0; i < argc; i++)
            to_str(vm, &bb, &args[i], false);
        if (b == B_STR) {
            *out = buf_value(&bb);
            return true;
        }
        gds_host_print(vm->host, bb.p ? bb.p : "", b != B_PRINT);
        free(bb.p);
        return true;
    }
    case B_INT:
        if (argc != 1) return fail(vm, "int() espera 1 argumento");
        if (args[0].type == GDS_STRING) { *out = mk_int(atoi(S(&args[0])->s)); return true; }
        if (!is_num(&args[0])) return fail(vm, "int() no acepta %s", type_name(args[0].type));
        *out = mk_int(as_int(&args[0]));
        return true;
    case B_FLOAT:
        if (argc != 1) return fail(vm, "float() espera 1 argumento");
        if (args[0].type == GDS_STRING) { *out = mk_float(to_fx(atof(S(&args[0])->s))); return true; }
        if (!is_num(&args[0])) return fail(vm, "float() no acepta %s", type_name(args[0].type));
        *out = mk_float(as_fx(&args[0]));
        return true;
    case B_BOOL: if (argc != 1) return fail(vm, "bool() espera 1 argumento"); *out = mk_bool(truthy(&args[0])); return true;
    case B_LEN:
        if (argc == 1 && args[0].type == GDS_STRING) { *out = mk_int(utf8_len(S(&args[0])->s, S(&args[0])->len)); return true; }
        if (argc == 1 && args[0].type == GDS_ARRAY) { *out = mk_int(A(&args[0])->len); return true; }
        return fail(vm, "len() espera un String o un Array");
    case B_VECTOR2: case B_VECTOR3: case B_VECTOR2I: case B_VECTOR3I: {
        int n = (b == B_VECTOR3 || b == B_VECTOR3I) ? 3 : 2;
        GdsValue v = mk_vec(n == 3 ? GDS_VEC3 : GDS_VEC2, 0, 0, 0);
        if (argc == 1 && args[0].type == v.type) { *out = args[0]; return true; }
        if (argc != 0 && argc != n) return fail(vm, "%s() espera %d números", fn, n);
        if (!num_args(vm, fn, argc, args)) return false;
        for (int i = 0; i < argc; i++)
            v.v[i] = (b == B_VECTOR2I || b == B_VECTOR3I) ? as_int(&args[i]) * FX_ONE : as_fx(&args[i]);
        *out = v;
        return true;
    }
    case B_LERP:
        if (argc != 3) return fail(vm, "lerp() espera 3 argumentos");
        if (is_vec(&args[0])) {
            GdsValue w = args[2];
            return call_method(vm, -1, &args[0], nameId, 2, (GdsValue[]){ args[1], w }, out);
        }
        break;
    case B_RANDI: *out = mk_int((int32_t)(rnd(vm) >> 1)); return true;
    case B_RANDF: *out = mk_float((int32_t)(rnd(vm) >> 20)); return true;
    case B_RANDOMIZE: vm->rng = gds_host_ticks(vm->host) * 2654435761u | 1; return true;
    case B_MIN: case B_MAX: case B_MINF: case B_MAXF: case B_MINI: case B_MAXI: {
        if (argc < 2) return fail(vm, "%s() espera al menos 2 argumentos", fn);
        if (!num_args(vm, fn, argc, args)) return false;
        bool fl = any_float(argc, args) || b == B_MINF || b == B_MAXF;
        bool mx = b == B_MAX || b == B_MAXF || b == B_MAXI;
        int best = 0;
        for (int i = 1; i < argc; i++) {
            int32_t x = fl ? as_fx(&args[i]) : as_int(&args[i]), y = fl ? as_fx(&args[best]) : as_int(&args[best]);
            if (mx ? x > y : x < y) best = i;
        }
        *out = fl ? mk_float(as_fx(&args[best])) : mk_int(as_int(&args[best]));
        return true;
    }
    }
    // numeric functions
    if (!num_args(vm, fn, argc, args))
        return false;
    bool fl = any_float(argc, args);
    int32_t a0 = argc > 0 ? as_fx(&args[0]) : 0, a1 = argc > 1 ? as_fx(&args[1]) : 0, a2 = argc > 2 ? as_fx(&args[2]) : 0;
#define ARGS(n) do { if (argc != (n)) return fail(vm, "%s() espera %d argumentos", fn, (n)); } while (0)
    switch (b) {
    case B_ABS: case B_ABSF: case B_ABSI: ARGS(1);
        if (b == B_ABSF || (b == B_ABS && fl)) *out = mk_float(a0 < 0 ? -a0 : a0);
        else { int32_t i = as_int(&args[0]); *out = mk_int(i < 0 ? -i : i); }
        return true;
    case B_SIGN: ARGS(1);
        *out = fl ? mk_float(a0 > 0 ? FX_ONE : a0 < 0 ? -FX_ONE : 0) : mk_int(a0 > 0 ? 1 : a0 < 0 ? -1 : 0);
        return true;
    case B_CLAMP: case B_CLAMPF: case B_CLAMPI: ARGS(3);
        if (b == B_CLAMPF || (b == B_CLAMP && fl)) *out = mk_float(a0 < a1 ? a1 : a0 > a2 ? a2 : a0);
        else { int32_t x = as_int(&args[0]), lo = as_int(&args[1]), hi = as_int(&args[2]); *out = mk_int(x < lo ? lo : x > hi ? hi : x); }
        return true;
    case B_LERP: ARGS(3); *out = mk_float(a0 + fx_mul(a1 - a0, a2)); return true;
    case B_SIN: ARGS(1); *out = mk_float(fx_sin(a0)); return true;
    case B_COS: ARGS(1); *out = mk_float(fx_cos(a0)); return true;
    case B_TAN: ARGS(1); { int32_t c = fx_cos(a0); *out = mk_float(c ? fx_div(fx_sin(a0), c) : 0x7FFFFFFF); } return true;
    case B_ATAN2: ARGS(2); *out = mk_float(to_fx(atan2(from_fx(a0), from_fx(a1)))); return true;
    case B_SQRT: ARGS(1); *out = mk_float(fx_sqrt(a0)); return true;
    case B_POW: ARGS(2); *out = mk_float(to_fx(pow(from_fx(a0), from_fx(a1)))); return true;
    case B_FLOOR: case B_CEIL: case B_ROUND: case B_FLOORF: case B_CEILF: case B_ROUNDF: ARGS(1);
        if (!fl && b <= B_ROUND) { *out = args[0]; out->type = GDS_INT; return true; }
        if (b == B_FLOOR || b == B_FLOORF) *out = mk_float(a0 & ~(FX_ONE - 1));
        else if (b == B_CEIL || b == B_CEILF) *out = mk_float((a0 + FX_ONE - 1) & ~(FX_ONE - 1));
        else *out = mk_float(a0 >= 0 ? (a0 + FX_ONE / 2) & ~(FX_ONE - 1) : -((-a0 + FX_ONE / 2) & ~(FX_ONE - 1)));
        return true;
    case B_RANDI_RANGE: {
        ARGS(2);
        int32_t lo = as_int(&args[0]), hi = as_int(&args[1]);
        if (hi < lo) { int32_t t = lo; lo = hi; hi = t; }
        *out = mk_int(lo + (int32_t)(rnd(vm) % (uint32_t)(hi - lo + 1)));
        return true;
    }
    case B_RANDF_RANGE: ARGS(2); *out = mk_float(a0 + fx_mul(a1 - a0, (int32_t)(rnd(vm) >> 20))); return true;
    case B_DEG_TO_RAD: ARGS(1); *out = mk_float((int32_t)(((int64_t)a0 * 18302) >> 20)); return true;   // pi/180
    case B_RAD_TO_DEG: ARGS(1); *out = mk_float((int32_t)(((int64_t)a0 * 3754936) >> 16)); return true; // 180/pi
    case B_MOVE_TOWARD: ARGS(3);
        *out = mk_float(a1 - a0 > a2 ? a0 + a2 : a0 - a1 > a2 ? a0 - a2 : a1);
        return true;
    case B_POSMOD: {
        ARGS(2);
        int32_t x = as_int(&args[0]), y = as_int(&args[1]);
        if (!y) return fail(vm, "posmod entre cero");
        int32_t r = x % y;
        if ((r < 0 && y > 0) || (r > 0 && y < 0)) r += y;
        *out = mk_int(r);
        return true;
    }
    case B_FMOD: ARGS(2);
        if (!a1) return fail(vm, "fmod entre cero");
        *out = mk_float(a0 - (int32_t)((((int64_t)a0 << 12) / a1) >> 12) * a1);
        return true;
    }
    return fail(vm, "función desconocida: %s()", fn);
}

// ------------------------------------------------------------------ interpreter
static inline uint8_t rd8(const uint8_t *p) { return p[0]; }
static inline uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static inline uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static int line_of(const GdsVm *vm, const Func *f, uint32_t pc)
{
    int line = 0;
    for (int i = 0; i < f->lineCount; i++) {
        const uint32_t *l = &vm->lines[(f->firstLine + i) * 2];
        if (l[0] > pc)
            break;
        line = l[1];
    }
    return line;
}

static void report(GdsVm *vm, int fi, uint32_t pc)
{
    if (!vm->msg[0])
        return;
    const Func *f = &vm->funcs[fi];
    char out[256];
    snprintf(out, sizeof(out), "%s:%d: error en %s(): %s", name(vm, vm->scripts[f->script].name),
             line_of(vm, f, pc), name(vm, f->name), vm->msg);
    gds_host_print(vm->host, out, true);
    vm->errors++;
    vm->msg[0] = 0;
    vm->msg[1] = 1;   // marks "already reported" for the frames that unwind after this one
}

GDS_ITCM static bool run(GdsVm *vm, int self, int fi, int argc)
{
    const Func *f = &vm->funcs[fi];
    int base = vm->sp - argc;
    uint32_t pc = f->code, at = pc;
    if (argc < f->required || argc > f->nparams) {
        fail(vm, "%s() espera %d argumentos y recibe %d", name(vm, f->name), f->nparams, argc);
        goto fail;
    }
    if (vm->depth >= GDS_MAX_DEPTH) {
        fail(vm, "demasiadas llamadas anidadas (¿recursión infinita?)");
        goto fail;
    }
    if (base + f->nlocals + 64 > GDS_STACK) {
        fail(vm, "pila llena");
        goto fail;
    }
    vm->depth++;
    for (int i = argc; i < f->nlocals; i++)
        vm->stack[base + i].type = GDS_NIL;
    vm->sp = base + f->nlocals;
    GdsValue *L = &vm->stack[base];
    const uint8_t *code = vm->code;
#define TOP (vm->stack[vm->sp - 1])
#define POPV (vm->stack[--vm->sp])
#define PUSHV(v) do { if (!push(vm, (v))) goto err; } while (0)
#define CHECK(x) do { if (!(x)) goto err; } while (0)

    for (;;) {
        at = pc;
        uint8_t op = code[pc++];
        switch (op) {
        case OP_NOP: break;
        case OP_PUSH_NIL: PUSHV((GdsValue){ .type = GDS_NIL }); break;
        case OP_PUSH_TRUE: PUSHV(mk_bool(true)); break;
        case OP_PUSH_FALSE: PUSHV(mk_bool(false)); break;
        case OP_PUSH_INT: PUSHV(mk_int((int32_t)rd32(code + pc))); pc += 4; break;
        case OP_PUSH_FLOAT: PUSHV(mk_float((int32_t)rd32(code + pc))); pc += 4; break;
        case OP_PUSH_CONST: {
            GdsValue v = vm->consts[rd16(code + pc)];
            pc += 2;
            ref(&v);
            PUSHV(v);
            break;
        }
        case OP_PUSH_SELF: PUSHV(mk_node(self)); break;
        case OP_PUSH_SINGLETON: { GdsValue v = { .type = GDS_SINGLETON }; v.i = code[pc++]; PUSHV(v); break; }
        case OP_PUSH_CALLABLE: case OP_PUSH_SIGNAL: {
            GdsValue v = { .type = op == OP_PUSH_CALLABLE ? GDS_CALLABLE : GDS_SIGNAL };
            v.r.node = self;
            v.r.id = rd16(code + pc);
            pc += 2;
            PUSHV(v);
            break;
        }
        case OP_LOAD_LOCAL: { GdsValue v = L[code[pc++]]; ref(&v); PUSHV(v); break; }
        case OP_STORE_LOCAL: { GdsValue *s = &L[code[pc++]]; unref(s); *s = POPV; break; }
        case OP_LOAD_MEMBER: { GdsValue v = vm->inst[self].members[code[pc++]]; ref(&v); PUSHV(v); break; }
        case OP_STORE_MEMBER: { GdsValue *s = &vm->inst[self].members[code[pc++]]; unref(s); *s = POPV; break; }
        case OP_GET_PROP: {
            int n = rd16(code + pc);
            pc += 2;
            GdsValue obj = POPV, r;
            bool ok = get_prop(vm, &obj, n, &r);
            unref(&obj);
            CHECK(ok);
            PUSHV(r);
            break;
        }
        case OP_SET_PROP: {
            int n = rd16(code + pc);
            pc += 2;
            GdsValue val = POPV;
            bool ok = set_prop(vm, &TOP, n, &val);
            unref(&val);
            CHECK(ok);
            break;
        }
        case OP_GET_INDEX: {
            GdsValue idx = POPV, obj = POPV, r;
            bool ok = get_index(vm, &obj, &idx, &r);
            unref(&obj);
            unref(&idx);
            CHECK(ok);
            PUSHV(r);
            break;
        }
        case OP_SET_INDEX: {
            GdsValue val = POPV, idx = POPV;
            bool ok = set_index(vm, &TOP, &idx, &val);
            unref(&val);
            unref(&idx);
            CHECK(ok);
            break;
        }
        case OP_GET_NODE: {
            const GdsValue *p = &vm->consts[rd16(code + pc)];
            pc += 2;
            int n = find_path(vm, self, S(p)->s);
            if (n < 0) {
                fail(vm, "no existe el nodo $%s desde %s", S(p)->s, gds_host_name(vm->host, self));
                goto err;
            }
            PUSHV(mk_node(n));
            break;
        }
        case OP_POP: { GdsValue v = POPV; unref(&v); break; }
        case OP_DUP: { GdsValue v = TOP; ref(&v); PUSHV(v); break; }
        case OP_DUP2: {
            GdsValue a = vm->stack[vm->sp - 2], b = vm->stack[vm->sp - 1];
            ref(&a);
            ref(&b);
            PUSHV(a);
            PUSHV(b);
            break;
        }
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
            // fast path: two numbers of the same kind
            GdsValue *b = &vm->stack[vm->sp - 1], *a = b - 1;
            if (a->type == b->type && (a->type == GDS_INT || a->type == GDS_FLOAT)) {
                int32_t x = a->i, y = b->i;
                vm->sp--;
                switch (op) {
                case OP_ADD: a->i = (int32_t)((uint32_t)x + (uint32_t)y); break;
                case OP_SUB: a->i = (int32_t)((uint32_t)x - (uint32_t)y); break;
                case OP_MUL: a->i = a->type == GDS_INT ? (int32_t)((uint32_t)x * (uint32_t)y) : fx_mul(x, y); break;
                case OP_LT: *a = mk_bool(x < y); break;
                case OP_LE: *a = mk_bool(x <= y); break;
                case OP_GT: *a = mk_bool(x > y); break;
                default: *a = mk_bool(x >= y); break;
                }
                break;
            }
        }
        // fall through
        case OP_DIV: case OP_MOD: case OP_POW: case OP_BAND: case OP_BOR:
        case OP_BXOR: case OP_SHL: case OP_SHR: case OP_EQ: case OP_NE: case OP_IN: {
            GdsValue b = POPV, a = POPV, r;
            bool ok = binop(vm, op, &a, &b, &r);
            unref(&a);
            unref(&b);
            CHECK(ok);
            PUSHV(r);
            break;
        }
        case OP_NEG: {
            GdsValue *v = &TOP;
            if (v->type == GDS_INT || v->type == GDS_FLOAT) v->i = -v->i;
            else if (is_vec(v)) for (int i = 0; i < 3; i++) v->v[i] = -v->v[i];
            else { fail(vm, "no se puede negar %s", type_name(v->type)); goto err; }
            break;
        }
        case OP_NOT: { GdsValue v = POPV; bool t = truthy(&v); unref(&v); PUSHV(mk_bool(!t)); break; }
        case OP_BNOT:
            if (TOP.type != GDS_INT) { fail(vm, "~ espera un int"); goto err; }
            TOP.i = ~TOP.i;
            break;
        case OP_TO_INT: if (TOP.type == GDS_FLOAT) { TOP.i /= FX_ONE; TOP.type = GDS_INT; } else if (TOP.type == GDS_BOOL) TOP.type = GDS_INT; break;
        case OP_TO_FLOAT: if (TOP.type == GDS_INT || TOP.type == GDS_BOOL) { TOP.i *= FX_ONE; TOP.type = GDS_FLOAT; } break;
        case OP_JMP: pc = rd32(code + pc); break;
        case OP_JMP_IF_FALSE: case OP_JMP_IF_TRUE: {
            GdsValue v = POPV;
            bool t = truthy(&v);
            unref(&v);
            pc = t == (op == OP_JMP_IF_TRUE) ? rd32(code + pc) : pc + 4;
            break;
        }
        case OP_JMP_IF_ARGC_GT: {
            int n = code[pc];
            pc = argc > n ? rd32(code + pc + 1) : pc + 5;
            break;
        }
        case OP_CALL_FUNC: {
            int callee = rd16(code + pc), n = code[pc + 2];
            pc += 3;
            if (!run(vm, self, callee, n))
                goto err;   // the callee has removed its arguments
            break;
        }
        case OP_CALL_METHOD: case OP_CALL_BUILTIN: {
            int nm = rd16(code + pc), n = code[pc + 2];
            pc += 3;
            GdsValue *args = &vm->stack[vm->sp - n], r;
            bool ok;
            if (op == OP_CALL_METHOD) {
                GdsValue *obj = args - 1;
                ok = call_method(vm, self, obj, nm, n, args, &r);
                // call_method may have pushed and popped (nested calls): args stays valid, the stack is above it
                for (int i = -1; i < n; i++)
                    unref(&args[i]);
                vm->sp -= n + 1;
            } else {
                ok = builtin(vm, nm, n, args, &r);
                for (int i = 0; i < n; i++)
                    unref(&args[i]);
                vm->sp -= n;
            }
            CHECK(ok);
            PUSHV(r);
            break;
        }
        case OP_RETURN: case OP_RETURN_NIL: {
            GdsValue r = { .type = GDS_NIL };
            if (op == OP_RETURN)
                r = POPV;
            while (vm->sp > base) {
                GdsValue v = POPV;
                unref(&v);
            }
            vm->stack[vm->sp++] = r;
            vm->depth--;
            return true;
        }
        case OP_MAKE_ARRAY: {
            int n = rd16(code + pc);
            pc += 2;
            GdsValue a = mk_array(n);
            if (a.type != GDS_ARRAY) { fail(vm, "sin memoria"); goto err; }
            memcpy(A(&a)->v, &vm->stack[vm->sp - n], n * sizeof(GdsValue));
            A(&a)->len = n;
            vm->sp -= n;
            PUSHV(a);
            break;
        }
        case OP_ITER_NEXT: {
            GdsValue *cont = &L[code[pc]], *idx = &L[code[pc + 1]], *var = &L[code[pc + 2]];
            uint32_t out = rd32(code + pc + 3);
            pc += 7;
            int i = idx->i;
            if (cont->type == GDS_INT || cont->type == GDS_FLOAT) {
                if (i >= as_int(cont)) { pc = out; break; }
                unref(var);
                *var = mk_int(i);
            } else if (cont->type == GDS_ARRAY) {
                if (i >= A(cont)->len) { pc = out; break; }
                unref(var);
                *var = A(cont)->v[i];
                ref(var);
            } else if (cont->type == GDS_STRING) {
                if (i >= S(cont)->len) { pc = out; break; }
                unref(var);
                *var = mk_str_len(S(cont)->s + i, 1);
            } else {
                fail(vm, "no se puede recorrer %s con for", type_name(cont->type));
                goto err;
            }
            idx->i = i + 1;
            break;
        }
        case OP_FOR_RANGE: {
            GdsValue *ctr = &L[code[pc]], *end = &L[code[pc + 1]], *step = &L[code[pc + 2]], *var = &L[code[pc + 3]];
            uint32_t out = rd32(code + pc + 4);
            pc += 8;
            if (!is_num(ctr) || !is_num(end) || !is_num(step)) { fail(vm, "range() espera números"); goto err; }
            int32_t c = as_int(ctr), e = as_int(end), s = as_int(step);
            if (!s) { fail(vm, "range() con paso 0"); goto err; }
            if (s > 0 ? c >= e : c <= e) { pc = out; break; }
            *ctr = mk_int(c);
            unref(var);
            *var = mk_int(c);
            break;
        }
        default:
            fail(vm, "instrucción desconocida %d", op);
            goto err;
        }
    }
err:
    report(vm, fi, at);
    while (vm->sp > base) {
        GdsValue v = POPV;
        unref(&v);
    }
    vm->depth--;
    return false;
fail:
    report(vm, fi, at);
    while (vm->sp > base) {
        GdsValue v = POPV;
        unref(&v);
    }
    return false;
}

// a top-level call (callback, signal from the engine): errors are reported and the game goes on
static void call_top(GdsVm *vm, int node, int fi, int argc, const GdsValue *args)
{
    GdsValue r;
    vm->msg[0] = vm->msg[1] = 0;
    if (call_with(vm, node, fi, argc, args, &r))
        unref(&r);
    vm->msg[0] = vm->msg[1] = 0;
}

// ------------------------------------------------------------------ loading
GdsVm *gds_vm_load(const uint8_t *mod, uint32_t size, int nodeCount, void *host)
{
    if (size < 8 + 13 * 8 || memcmp(mod, "GDSB", 4) || rd32(mod + 4) != GDS_MODULE_VERSION)
        return NULL;
    GdsVm *vm = calloc(1, sizeof(GdsVm));
    if (!vm)
        return NULL;
    vm->host = host;
    vm->mod = mod;
    uint32_t cnt[13], off[13];
    for (int i = 0; i < 13; i++) {
        cnt[i] = rd32(mod + 8 + i * 8);
        off[i] = rd32(mod + 12 + i * 8);
    }
    vm->nameCount = cnt[0];   vm->names = (const uint32_t *)(mod + off[0]);
    vm->constCount = cnt[1];
    vm->scriptCount = cnt[2]; vm->scripts = (const Script *)(mod + off[2]);
    vm->funcCount = cnt[3];   vm->funcs = (const Func *)(mod + off[3]);
    vm->members = (const uint16_t *)(mod + off[4]);
    vm->signals = (const uint16_t *)(mod + off[5]);
    vm->code = mod + off[6];  vm->codeSize = cnt[6];
    vm->lineCount = cnt[7];   vm->lines = (const uint32_t *)(mod + off[7]);
    vm->instCount = cnt[8];   vm->insts = (const InstRec *)(mod + off[8]);
    vm->overrides = (const Override *)(mod + off[9]);
    const Conn *conns = (const Conn *)(mod + off[10]);
    vm->actionCount = cnt[11]; vm->actions = (const Action *)(mod + off[11]);
    vm->pool = (const char *)(mod + off[12]);
    vm->rng = 0x12345678;

    // constants: strings become immortal objects
    vm->consts = calloc(vm->constCount ? vm->constCount : 1, sizeof(GdsValue));
    const Const *cr = (const Const *)(mod + off[1]);
    for (int i = 0; i < vm->constCount; i++) {
        GdsValue *v = &vm->consts[i];
        v->type = cr[i].type;
        if (v->type == GDS_STRING) {
            *v = mk_str_len(vm->pool + cr[i].a, cr[i].b);
            if (v->type == GDS_STRING)
                v->o->rc = IMMORTAL;
        } else if (v->type == GDS_VEC2 || v->type == GDS_VEC3) {
            v->v[0] = cr[i].a; v->v[1] = cr[i].b; v->v[2] = cr[i].c;
        } else {
            v->i = cr[i].a;
        }
    }

    // what each name means to the VM, decided once
    int n = vm->nameCount ? vm->nameCount : 1;
    vm->nameComp = malloc(n);
    vm->nameProp = malloc(n);
    vm->nameHostMethod = malloc(n);
    vm->nameVmMethod = malloc(n);
    vm->nameBuiltin = malloc(n);
    for (int i = 0; i < vm->nameCount; i++) {
        const char *s = name(vm, i);
        vm->nameComp[i] = !strcmp(s, "x") ? 0 : !strcmp(s, "y") ? 1 : !strcmp(s, "z") ? 2 : -1;
        vm->nameProp[i] = vm->nameHostMethod[i] = vm->nameVmMethod[i] = vm->nameBuiltin[i] = -1;
        for (int k = 0; k < GP_COUNT; k++) if (!strcmp(s, host_props[k])) vm->nameProp[i] = k;
        for (int k = 0; k < GM_COUNT; k++) if (!strcmp(s, host_methods[k])) vm->nameHostMethod[i] = k;
        for (int k = 0; k < VM_METHOD_COUNT; k++) if (!strcmp(s, vm_methods[k])) vm->nameVmMethod[i] = k;
        for (int k = 0; k < B_COUNT; k++) if (!strcmp(s, builtins[k])) vm->nameBuiltin[i] = k;
    }

    vm->scriptCallbacks = malloc((vm->scriptCount ? vm->scriptCount : 1) * sizeof(*vm->scriptCallbacks));
    for (int s = 0; s < vm->scriptCount; s++)
        for (int k = 0; k < 4; k++) {
            vm->scriptCallbacks[s][k] = -1;
            const Script *sc = &vm->scripts[s];
            for (int f = 0; f < sc->funcCount; f++)
                if (vm->funcs[sc->firstFunc + f].name == k)
                    vm->scriptCallbacks[s][k] = sc->firstFunc + f;
        }

    // the tree
    vm->nodeCount = nodeCount;
    vm->inst = calloc(nodeCount, sizeof(Inst));
    vm->firstChild = malloc(nodeCount * sizeof(int));
    vm->nextSibling = malloc(nodeCount * sizeof(int));
    int *last = malloc(nodeCount * sizeof(int));
    for (int i = 0; i < nodeCount; i++) {
        vm->inst[i].script = -1;
        vm->firstChild[i] = vm->nextSibling[i] = last[i] = -1;
    }
    for (int i = 0; i < nodeCount; i++) {
        int p = gds_host_parent(host, i);
        if (p < 0 || p >= nodeCount)
            continue;
        if (last[p] < 0)
            vm->firstChild[p] = i;
        else
            vm->nextSibling[last[p]] = i;
        last[p] = i;
    }
    free(last);
    for (int i = 0; i < vm->instCount; i++) {
        const InstRec *r = &vm->insts[i];
        if (r->node < 0 || r->node >= nodeCount)
            continue;
        Inst *in = &vm->inst[r->node];
        in->script = r->script;
        in->process = true;
        int mc = vm->scripts[r->script].memberCount;
        in->members = calloc(mc ? mc : 1, sizeof(GdsValue));
    }
    for (uint32_t i = 0; i < cnt[10]; i++)
        connect(vm, conns[i].src, conns[i].signal, conns[i].target, conns[i].method);
    return vm;
}

void gds_vm_free(GdsVm *vm)
{
    if (!vm)
        return;
    for (int i = 0; i < vm->nodeCount; i++) {
        Inst *in = &vm->inst[i];
        if (in->script >= 0) {
            for (int m = 0; m < vm->scripts[in->script].memberCount; m++)
                unref(&in->members[m]);
            free(in->members);
        }
    }
    for (int i = 0; i < vm->constCount; i++)
        if (vm->consts[i].type == GDS_STRING)
            free(vm->consts[i].o);
    while (vm->sp > 0)
        unref(&vm->stack[--vm->sp]);
    free(vm->consts);
    free(vm->nameComp);
    free(vm->nameProp);
    free(vm->nameHostMethod);
    free(vm->nameVmMethod);
    free(vm->nameBuiltin);
    free(vm->scriptCallbacks);
    free(vm->inst);
    free(vm->firstChild);
    free(vm->nextSibling);
    free(vm->conns);
    free(vm);
}

static void ready_tree(GdsVm *vm, int node)
{
    for (int c = vm->firstChild[node]; c >= 0; c = vm->nextSibling[c])
        ready_tree(vm, c);
    Inst *in = &vm->inst[node];
    if (in->script < 0 || in->freed)
        return;
    int f = vm->scriptCallbacks[in->script][N_ONREADY];
    if (f >= 0)
        call_top(vm, node, f, 0, NULL);
    f = vm->scriptCallbacks[in->script][N_READY];
    if (f >= 0 && !in->freed)
        call_top(vm, node, f, 0, NULL);
}

void gds_vm_ready(GdsVm *vm)
{
    // instantiation: member initializers, then the values set in the editor (@export)
    for (int i = 0; i < vm->instCount; i++) {
        const InstRec *r = &vm->insts[i];
        if (r->node < 0 || r->node >= vm->nodeCount)
            continue;
        int f = vm->scriptCallbacks[r->script][N_INIT];
        if (f >= 0)
            call_top(vm, r->node, f, 0, NULL);
        for (int k = 0; k < r->overrideCount; k++) {
            const Override *o = &vm->overrides[r->firstOverride + k];
            GdsValue *slot = &vm->inst[r->node].members[o->member];
            unref(slot);
            *slot = vm->consts[o->constant];
            ref(slot);
        }
    }
    for (int i = 0; i < vm->nodeCount; i++)
        if (gds_host_parent(vm->host, i) < 0)
            ready_tree(vm, i);
}

void gds_vm_set_input(GdsVm *vm, uint32_t held, uint32_t down, uint32_t up)
{
    vm->held = held;
    vm->down = down;
    vm->up = up;
}

void gds_vm_process(GdsVm *vm, int32_t delta)
{
    GdsValue d = mk_float(delta);
    for (int i = 0; i < vm->nodeCount; i++) {
        Inst *in = &vm->inst[i];
        if (in->script < 0 || in->freed || !in->process)
            continue;
        int f = vm->scriptCallbacks[in->script][N_PROCESS];
        if (f >= 0)
            call_top(vm, i, f, 1, &d);
    }
}

void gds_vm_emit(GdsVm *vm, int node, const char *signal, int argc, const GdsValue *args)
{
    for (int k = 0; k < vm->nameCount; k++)
        if (!strcmp(name(vm, k), signal)) {
            vm->msg[0] = vm->msg[1] = 0;
            emit_signal(vm, node, k, argc, args);
            if (vm->msg[0]) {   // an error outside any script function (a connection to a missing method)
                gds_host_print(vm->host, vm->msg, true);
                vm->errors++;
            }
            vm->msg[0] = vm->msg[1] = 0;
            return;
        }
}

int gds_vm_errors(const GdsVm *vm) { return vm->errors; }
