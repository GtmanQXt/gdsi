// GDSi viewer: plays a packed Godot scene on the top screen, stats on the bottom screen.
//
//   D-Pad: orbit the camera   L/R: zoom   SELECT: next animation   START: back to the scene camera
//
// Scenes with Control nodes get their UI on the touch screen (otherwise it shows stats). Viewer
// conventions for such scenes: a Button whose text is an animation's name plays that animation
// (and the AudioStreamPlayer named "Click", if any); a Label named "Fps" shows the frame rate.
#include <stdio.h>
#include <filesystem.h>
#include <nds.h>

#include "gdsi/gdsi.h"

#ifndef GDSI_SCENE
#define GDSI_SCENE "nitro:/scenes/demo.gsc"
#endif

static volatile u32 vblanks;
static void on_vblank(void) { vblanks++; }

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    videoSetMode(MODE_0_3D);
    vramSetBankA(VRAM_A_TEXTURE);
    vramSetBankB(VRAM_B_TEXTURE);
    vramSetBankE(VRAM_E_TEX_PALETTE);
    irqSet(IRQ_VBLANK, on_vblank);

    glInit();
    glEnable(GL_TEXTURE_2D | GL_ANTIALIAS | GL_BLEND);
    glClearPolyID(63);
    glClearDepth(GL_MAX_DEPTH);
    glViewport(0, 0, 255, 191);

    // the bottom screen: the scene's UI, or a text console with stats. The console comes first so
    // load errors can be shown; a scene with UI then takes the screen over.
    consoleDemoInit();
    printf("GDSi - Godot scenes on DS/DSi\n");
    printf("mode: %s, %s\n", isDSiMode() ? "DSi" : "DS", isDSiMode() ? "133 MHz, 16 MB" : "67 MHz, 4 MB");
    if (!nitroFSInit(NULL)) {
        printf("NitroFS init failed\n");
        for (;;) swiWaitForVBlank();
    }
    if (isDSiMode())
        setCpuClock(true);

    GdsiScene *s = gdsi_load(GDSI_SCENE);
    if (!s) {
        printf("cannot load %s\n", GDSI_SCENE);
        for (;;) swiWaitForVBlank();
    }
    printf("%d nodes, %d anims, %d textures\n", s->nodeCount, s->animCount, s->texCount);
    if (s->hasUi)
        gdsi_ui_init();
    int fpsLabel = gdsi_find_node(s, "Fps"), click = gdsi_find_node(s, "Click");

    int cam = s->camera;
    bool orbit = false;
    int yaw = 0, pitch = -degreesToAngle(20), anim = 0;
    int32_t dist = 6 * 4096;
    u32 last = vblanks, fpsFrames = 0, fpsStart = vblanks, fps = 0;

    for (;;) {
        scanKeys();
        u32 down = keysDown(), held = keysHeld();
        bool viewer = !s->vm;   // with scripts the game is in charge of the keys and the buttons
        if (!viewer)
            held = down = 0;
        if (held & (KEY_LEFT | KEY_RIGHT | KEY_UP | KEY_DOWN | KEY_L | KEY_R))
            orbit = cam >= 0;
        if (held & KEY_LEFT) yaw -= degreesToAngle(2);
        if (held & KEY_RIGHT) yaw += degreesToAngle(2);
        if (held & KEY_UP) pitch -= degreesToAngle(2);
        if (held & KEY_DOWN) pitch += degreesToAngle(2);
        if (held & KEY_L) dist += 4096 / 16;
        if (held & KEY_R && dist > 4096) dist -= 4096 / 16;
        if (down & KEY_START && orbit) {
            orbit = false;
            gdsi_free(s);
            s = gdsi_load(GDSI_SCENE);
        }
        gdsi_ui_update(s);
        int clicked = viewer ? gdsi_ui_clicked(s) : -1;
        if (clicked >= 0) {
            const GscUi *u = &s->ui[s->nodes[clicked].extra[0]];
            if (u->text != 0xFFFFFFFFu && gdsi_play(s, (const char *)s->blob + u->text))
                anim = gdsi_find_anim(s, (const char *)s->blob + u->text);
            gdsi_sound_play(s, click);
        }
        if ((down & KEY_SELECT) && s->animCount && viewer) {
            anim = (anim + 1) % s->animCount;
            gdsi_play(s, (const char *)s->blob + s->anims[anim].name);
        }

        u32 now = vblanks;
        int32_t dt = (int32_t)(now - last) * 4096 / 60;
        last = now;
        gdsi_update(s, dt);

        if (orbit) {
            // camera on a sphere around the origin, looking at it
            int32_t cp = cosLerp(pitch), sp = sinLerp(pitch);
            int32_t x = mulf32(mulf32(sinLerp(yaw), cp), dist);
            int32_t y = mulf32(-sp, dist);
            int32_t z = mulf32(mulf32(cosLerp(yaw), cp), dist);
            gdsi_set_position(s, cam, x, y, z);
            gdsi_set_rotation_euler(s, cam, pitch, yaw, 0);
            gdsi_update(s, 0);
        }

        gdsi_render(s);
        glFlush(0);
        swiWaitForVBlank();

        fpsFrames++;
        if (vblanks - fpsStart >= 60) {
            fps = fpsFrames * 60 / (vblanks - fpsStart);
            fpsFrames = 0;
            fpsStart = vblanks;
        }
        if (s->hasUi) {
            char buf[24];
            snprintf(buf, sizeof(buf), "%lu fps", fps);
            gdsi_ui_set_text(s, fpsLabel, buf);
            continue;
        }
        printf("\x1b[6;0Hfps %2lu   tris %4d/2048\n", fps, s->trianglesDrawn);
        int playing = s->play[0].anim;
        printf("anim: %-26s\n", playing >= 0 ? (const char *)s->blob + s->anims[playing].name : "-");
        printf("camera: %-10s\n", orbit ? "orbit" : "scene");
        printf("stream: %-3s lag %d underruns %d\n", s->stream ? "on" : "off", s->streamStartLag, s->streamUnderruns);
    }
}
