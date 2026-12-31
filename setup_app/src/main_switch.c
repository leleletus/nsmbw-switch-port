/* NSMBWnx Setup on Switch 1 (libnx) and Switch 2 (libounce): window, buttons, fonts and starting the game. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <sys/stat.h>

#include "app.h"
#include "lnx_ui.h"

#define PORT_DIR "sdmc:/switch/NSMBWnx"
#ifndef API_BASE
#define API_BASE NULL /* GitHub; test builds use a server on the PC: make API=http://... */
#endif
#define SKIP_FILE "sdmc:/switch/NSMBWnx-Setup.cfg"

/* Without a heap given by the homebrew menu (emulators), libnx would take all the memory. */
size_t __nx_heap_size = 64u << 20;

static int spanish(void) {
    u64 code = 0;
    SetLanguage l = SetLanguage_ENUS;
    if (R_SUCCEEDED(setInitialize())) {
        if (R_SUCCEEDED(setGetSystemLanguage(&code))) setMakeLanguage(code, &l);
        setExit();
    }
    return l == SetLanguage_ES || l == SetLanguage_ES419;
}

static int online(void) {
    NifmInternetConnectionType type;
    NifmInternetConnectionStatus status;
    u32 strength;
    int r = 0;
    if (R_FAILED(nifmInitialize(NifmServiceType_User))) return 0;
    if (R_SUCCEEDED(nifmGetInternetConnectionStatus(&type, &strength, &status))) r = status == NifmInternetConnectionStatus_Connected;
    nifmExit();
    return r;
}

int main(int argc, char **argv) {
    static char self[512];
    PlFontData font;
    PadState pad;
    Framebuffer fb;
    int result = APP_RUN;

    if (argc > 0 && argv[0] && strstr(argv[0], ".nro")) snprintf(self, sizeof(self), "%s%s", argv[0][0] == '/' ? "sdmc:" : "", argv[0]);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    plInitialize(PlServiceType_User);
    if (R_FAILED(plGetSharedFontByType(&font, PlSharedFontType_Standard)) || lnx_ui_font(font.address) != 0) {
        plExit();
        return 1;
    }
    uint32_t *canvas = malloc(LNX_SCREEN_W * LNX_SCREEN_H * 4);
    if (!canvas) {
        plExit();
        return 1;
    }
    lnx_ui_target(canvas, LNX_SCREEN_W);
    framebufferCreate(&fb, nwindowGetDefault(), LNX_SCREEN_W, LNX_SCREEN_H, PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&fb);

    int net = online();
    if (net) net = R_SUCCEEDED(socketInitializeDefault());
    app_config cfg = {PORT_DIR, self, SKIP_FILE, APP_VERSION, API_BASE, spanish(), net, 0};
    /* L held while opening: the panel, instead of going straight into the game */
    padUpdate(&pad);
    cfg.panel = (padGetButtons(&pad) & HidNpadButton_L) != 0;
    app_start(&cfg);

    while (appletMainLoop() && result == APP_RUN) {
        padUpdate(&pad);
        u64 d = padGetButtonsDown(&pad);
        result = app_keys((d & HidNpadButton_A ? KEY_A : 0) | (d & HidNpadButton_B ? KEY_B : 0) | (d & HidNpadButton_X ? KEY_X : 0) |
                          (d & HidNpadButton_Y ? KEY_Y : 0) | (d & HidNpadButton_Plus ? KEY_PLUS : 0));
        appletSetAutoSleepDisabled(app_busy());
        if (app_tick()) app_draw();
        if (result == APP_RUN) result = app_auto();
#ifdef SETUP_TEST /* emulator runs: saves the finished screen, then presses a button (make TEST=KEY_A) */
        static int quiet;
        quiet = app_busy() ? 0 : quiet + 1;
        if (quiet == 30) {
            FILE *f = fopen("sdmc:/switch/setup_test.rgba", "wb");
            if (f) fwrite(canvas, 4, LNX_SCREEN_W * LNX_SCREEN_H, f), fclose(f);
        }
        if (quiet == 60) result = app_keys(SETUP_TEST);
#endif
        u32 stride;
        u8 *out = framebufferBegin(&fb, &stride);
        for (int y = 0; y < LNX_SCREEN_H; y++) memcpy(out + (size_t)y * stride, canvas + y * LNX_SCREEN_W, LNX_SCREEN_W * 4);
        framebufferEnd(&fb); /* waits for the screen */
    }
    appletSetAutoSleepDisabled(false);
    app_stop();
    if (net) socketExit();
    framebufferClose(&fb);
    free(canvas);
    plExit();
    if (result == APP_LAUNCH && envHasNextLoad()) {
        static char args[600];
        snprintf(args, sizeof(args), "%s%s", app_port_nro(), app_port_knows_checked() ? " --checked" : "");
        envSetNextLoad(app_port_nro(), args);
    }
    return 0;
}
