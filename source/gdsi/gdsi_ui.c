// GDSi UI: Godot Control nodes drawn on the touch screen.
//
// The sub engine shows a 16-bit bitmap (BG3, VRAM C). The UI is drawn by the CPU into a buffer in
// main RAM and copied over only when something changed: a touch, a new text, a visibility change.
// Positions and sizes were laid out by Godot at 256 x 192 when the scene was exported.
#include <stdlib.h>
#include <string.h>

#include "gdsi.h"

#define W 256
#define H 192

static u16 *fb;
static int bg = -1;

void gdsi_ui_init(void)
{
    videoSetModeSub(MODE_5_2D);
    vramSetBankC(VRAM_C_SUB_BG);
    bg = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    fb = malloc(W * H * 2);
}

// ------------------------------------------------------------------ drawing
static inline u16 blend(u16 dst, u16 src, int a)  // a: 0..31
{
    if (a >= 31)
        return src | 0x8000;
    // x / 31 as (x * 1057) >> 15: the ARM9 has no divide instruction
    int r = (((src & 31) * a + (dst & 31) * (31 - a)) * 1057) >> 15;
    int g = ((((src >> 5) & 31) * a + ((dst >> 5) & 31) * (31 - a)) * 1057) >> 15;
    int b = ((((src >> 10) & 31) * a + ((dst >> 10) & 31) * (31 - a)) * 1057) >> 15;
    return r | (g << 5) | (b << 10) | 0x8000;
}

// fill a rectangle, with corners rounded to radius r (as StyleBoxFlat's corner_radius)
static void fill(int x, int y, int w, int h, u16 c, int a, int r)
{
    if (a <= 0 || w <= 0 || h <= 0)
        return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= H)
            continue;
        int inset = 0;
        if (r > 0 && (j < r || j >= h - r)) {
            // distance from the corner circle's centre row; keep the columns inside the circle
            int dy = j < r ? r - j : j - (h - r) + 1;
            int k = r;
            while (k > 0 && k * k + (dy - 1) * (dy - 1) > r * r)
                k--;
            inset = r - k;
        }
        for (int i = inset; i < w - inset; i++) {
            int px = x + i;
            if (px >= 0 && px < W)
                fb[py * W + px] = blend(fb[py * W + px], c, a);
        }
    }
}

static void frame(int x, int y, int w, int h, u16 c, int a, const uint8_t bw[4])
{
    fill(x, y, bw[0], h, c, a, 0);
    fill(x + w - bw[2], y, bw[2], h, c, a, 0);
    fill(x + bw[0], y, w - bw[0] - bw[2], bw[1], c, a, 0);
    fill(x + bw[0], y + h - bw[3], w - bw[0] - bw[2], bw[3], c, a, 0);
}

static void blit(const GdsiScene *s, const GscImage *im, int x, int y)
{
    const u16 *px = (const u16 *)(s->blob + im->pixels);
    for (int j = 0; j < im->h; j++) {
        int py = y + j;
        if (py < 0 || py >= H)
            continue;
        for (int i = 0; i < im->w; i++) {
            int qx = x + i;
            u16 c = px[j * im->w + i];
            if (qx >= 0 && qx < W && (c & 0x8000))
                fb[py * W + qx] = c;
        }
    }
}

// ------------------------------------------------------------------ text
static int next_cp(const char **p)  // UTF-8 decode; code points past 255 become '?'
{
    const unsigned char *u = (const unsigned char *)*p;
    int cp;
    if (u[0] < 0x80) { cp = u[0]; *p += 1; }
    else if ((u[0] & 0xE0) == 0xC0 && u[1]) { cp = ((u[0] & 31) << 6) | (u[1] & 63); *p += 2; }
    else if ((u[0] & 0xF0) == 0xE0 && u[1] && u[2]) { cp = '?'; *p += 3; }
    else if (u[1] && u[2] && u[3]) { cp = '?'; *p += 4; }
    else { cp = '?'; *p += 1; }
    if (u[0] == 0xE2 && u[1] == 0x80 && (u[2] == 0x94 || u[2] == 0x93))
        cp = '-';  // em / en dash
    return cp;
}

static const GscGlyph *glyph(const GdsiScene *s, const GscFont *f, int cp)
{
    if (cp < 32 || cp >= 32 + f->glyphCount)
        cp = '?';
    return &s->glyphs[f->firstGlyph + cp - 32];
}

static int text_width(const GdsiScene *s, const GscFont *f, const char *a, const char *b)
{
    int w = 0;
    while (a < b) {
        int cp = next_cp(&a);
        w += glyph(s, f, cp)->advance;
    }
    return w;
}

static void draw_run(const GdsiScene *s, const GscFont *f, const char *a, const char *b, int x, int base, u16 c, int alpha)
{
    while (a < b) {
        const GscGlyph *g = glyph(s, f, next_cp(&a));
        if (g->w) {
            const uint8_t *bits = s->blob + g->bitmap;
            int row = (g->w + 1) / 2;
            for (int j = 0; j < g->h; j++) {
                int py = base + g->top + j;
                if (py < 0 || py >= H)
                    continue;
                for (int i = 0; i < g->w; i++) {
                    int px = x + g->left + i;
                    int v = (bits[j * row + i / 2] >> (4 * (i & 1))) & 15;
                    if (v && px >= 0 && px < W)
                        fb[py * W + px] = blend(fb[py * W + px], c, ((v * 2 + 1) * alpha * 1057) >> 15);
                }
            }
        }
        x += g->advance;
    }
}

// split into lines (at '\n', and at spaces to fit maxw when wrapping); returns the line count
#define MAX_LINES 16
static int layout(const GdsiScene *s, const GscFont *f, const char *t, int maxw, bool wrap,
                  const char *ls[MAX_LINES], const char *le[MAX_LINES])
{
    int n = 0;
    const char *p = t;
    while (*p && n < MAX_LINES) {
        const char *start = p, *end = p, *lastSpace = NULL;
        while (*end && *end != '\n') {
            const char *q = end;
            next_cp(&q);
            if (wrap && lastSpace && text_width(s, f, start, q) > maxw) {
                end = lastSpace;
                break;
            }
            if (*end == ' ')
                lastSpace = end;
            end = q;
        }
        ls[n] = start;
        le[n] = end;
        n++;
        p = end;
        if (*p == '\n' || *p == ' ')
            p++;
    }
    return n;
}

static void draw_text(const GdsiScene *s, const GscUi *u, const char *t, u16 c, int alpha)
{
    if (!t || !*t || u->font >= s->hdr->sec[SEC_FONTS].count)
        return;
    const GscFont *f = &s->fonts[u->font];
    const char *ls[MAX_LINES], *le[MAX_LINES];
    int n = layout(s, f, t, u->w, u->flags & UIF_WRAP, ls, le);
    int lh = f->lineHeight + u->lineSpacing;
    int th = n * lh - u->lineSpacing;
    int y = u->y + (u->valign == 1 ? (u->h - th) / 2 : u->valign == 2 ? u->h - th : 0);
    for (int i = 0; i < n; i++) {
        int lw = text_width(s, f, ls[i], le[i]);
        int x = u->x + (u->halign == 1 ? (u->w - lw) / 2 : u->halign == 2 ? u->w - lw : 0);
        draw_run(s, f, ls[i], le[i], x, y + f->ascent + i * lh, c, alpha);
    }
}

static const char *node_text(const GdsiScene *s, int node)
{
    if (s->uiText[node])
        return s->uiText[node];
    const GscUi *u = &s->ui[s->nodes[node].extra[0]];
    return u->text == 0xFFFFFFFFu ? NULL : (const char *)s->blob + u->text;
}

static void draw_node(const GdsiScene *s, int node)
{
    const GscUi *u = &s->ui[s->nodes[node].extra[0]];
    bool pressed = s->uiPressed == node;
    switch (u->kind) {
    case UI_COLORRECT:
        fill(u->x, u->y, u->w, u->h, u->color, u->alpha, 0);
        break;
    case UI_TEXTURE:
        if (u->image >= 0)
            blit(s, &s->images[u->image], u->x, u->y);
        break;
    default:
        if (u->flags & UIF_STYLE) {
            if (pressed && (u->flags & UIF_PRESSED_STYLE))
                fill(u->x, u->y, u->w, u->h, u->pressed, u->pressedAlpha, u->radius);
            else
                fill(u->x, u->y, u->w, u->h, u->color, u->alpha, u->radius);
            frame(u->x, u->y, u->w, u->h, u->border, u->borderAlpha, u->borderWidth);
        }
        if (u->kind == UI_LABEL || u->kind == UI_BUTTON)
            draw_text(s, u, node_text(s, node), pressed ? u->fontPressed : u->fontColor,
                      pressed ? u->fontPressedAlpha : u->fontAlpha);
        break;
    }
}

static void redraw(GdsiScene *s)
{
    u16 cc = s->hdr->clearColor | 0x8000;
    dmaFillHalfWords(cc, fb, W * H * 2);
    for (int i = 0; i < s->nodeCount; i++)  // tree order: parents under their children, as in Godot
        if (s->nodes[i].type == NT_UI && gdsi_node_visible(s, i))
            draw_node(s, i);
    DC_FlushRange(fb, W * H * 2);
    dmaCopy(fb, bgGetGfxPtr(bg), W * H * 2);
}

// ------------------------------------------------------------------ input and updates
static int button_at(const GdsiScene *s, int x, int y)
{
    for (int i = s->nodeCount - 1; i >= 0; i--) {  // topmost first
        if (s->nodes[i].type != NT_UI || !gdsi_node_visible(s, i))
            continue;
        const GscUi *u = &s->ui[s->nodes[i].extra[0]];
        if (u->kind == UI_BUTTON && x >= u->x && x < u->x + u->w && y >= u->y && y < u->y + u->h)
            return i;
    }
    return -1;
}

void gdsi_ui_update(GdsiScene *s)
{
    static int lastX, lastY;
    if (!s->hasUi || !fb)
        return;
    s->uiClicked = -1;
    u32 down = keysDown(), held = keysHeld(), up = keysUp();
    if (held & KEY_TOUCH) {
        touchPosition t;
        touchRead(&t);
        lastX = t.px;
        lastY = t.py;
    }
    if (down & KEY_TOUCH) {
        s->uiPressed = button_at(s, lastX, lastY);
        if (s->uiPressed >= 0)
            s->uiDirty = true;
    } else if ((up & KEY_TOUCH) && s->uiPressed >= 0) {
        // Godot's default action mode: the press counts when released over the button
        if (button_at(s, lastX, lastY) == s->uiPressed)
            s->uiClicked = s->uiPressed;
        s->uiPressed = -1;
        s->uiDirty = true;
    }
    // animations can show and hide Controls: redraw when the set of visible ones changes
    uint32_t hash = 2166136261u;
    for (int i = 0; i < s->nodeCount; i++)
        if (s->nodes[i].type == NT_UI)
            hash = (hash ^ (gdsi_node_visible(s, i) ? (uint32_t)i + 1 : 0)) * 16777619u;
    if (hash != s->uiVisHash) {
        s->uiVisHash = hash;
        s->uiDirty = true;
    }
    if (s->uiDirty) {
        s->uiDirty = false;
        redraw(s);
    }
}

int gdsi_ui_clicked(const GdsiScene *s)
{
    return s->uiClicked;
}

void gdsi_ui_set_text(GdsiScene *s, int node, const char *text)
{
    if (node < 0 || node >= s->nodeCount || s->nodes[node].type != NT_UI)
        return;
    const char *cur = node_text(s, node);
    if (cur && text && !strcmp(cur, text))
        return;
    free(s->uiText[node]);
    s->uiText[node] = text ? strdup(text) : NULL;
    s->uiDirty = true;
}

void gdsi_ui_set_visible(GdsiScene *s, int node, bool visible)
{
    if (node < 0 || node >= s->nodeCount || s->state[node].visible == visible)
        return;
    s->state[node].visible = visible;
    s->uiDirty = true;
}

const char *gdsi_ui_get_text(const GdsiScene *s, int node)
{
    if (node < 0 || node >= s->nodeCount || s->nodes[node].type != NT_UI)
        return NULL;
    return node_text(s, node);
}
