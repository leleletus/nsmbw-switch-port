/* Runs the program on a PC without a console: setup_pc <port_dir> <self.nro> <cfg> <version> <game_version> <api_base|-> <es|en> <font.ttf> <script>
   Script, comma separated: A B X Y + press a button, w waits until nothing is running, sNAME saves NAME.ppm, mN waits N ms,
   a waits up to 7 s for the program to start the game by itself. PANEL=1: opened with L held. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "lnx_ui.h"

static uint32_t px[LNX_SCREEN_W * LNX_SCREEN_H];

static void save(const char *name) {
    char path[256];
    snprintf(path, sizeof(path), "%s.ppm", name);
    FILE *f = fopen(path, "wb");
    if (!f) exit(3);
    fprintf(f, "P6 %d %d 255\n", LNX_SCREEN_W, LNX_SCREEN_H);
    for (int i = 0; i < LNX_SCREEN_W * LNX_SCREEN_H; i++) fwrite(&px[i], 1, 3, f);
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc != 10) return 2;
    static unsigned char font[32 << 20];
    FILE *f = fopen(argv[8], "rb");
    if (!f || !fread(font, 1, sizeof(font), f) || lnx_ui_font(font)) return 2;
    fclose(f);
    lnx_ui_target(px, LNX_SCREEN_W);
    app_config c = {argv[1], argv[2], argv[3], argv[4], argv[5], argv[6][0] == '-' ? NULL : argv[6], !strcmp(argv[7], "es"), strcmp(argv[6], "-offline") != 0};
    app_start(&c);
    int r = app_keys(getenv("PANEL") ? KEY_L : 0);
    for (char *t = strtok(argv[9], ","); t && r == APP_RUN; t = strtok(NULL, ",")) {
        const char *keys = "ABXY+L", *k = strchr(keys, t[0]);
        if (k) r = app_keys(1u << (k - keys));
        else if (t[0] == 'm') usleep((useconds_t)atoi(t + 1) * 1000);
        else if (t[0] == 'w') for (int i = 0; i < 6000 && app_busy(); i++) { app_tick(); usleep(10000); }
        else if (t[0] == 'a') for (int i = 0; i < 700 && r == APP_RUN; i++) { app_tick(); r = app_auto(); usleep(10000); }
        if (app_tick()) app_draw();
        if (t[0] == 's') { app_draw(); save(t + 1); }
    }
    app_stop();
    printf("result %d %s\n", r, r == APP_LAUNCH ? app_next() : "");
    return 0;
}
