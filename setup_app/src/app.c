#include "app.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define LNX_USE_CURL
#define LNX_UI_IMPLEMENTATION
#include "lnx_ui.h"
#include "lnx_updater.h"

#include "checks.h"

#ifndef REPO /* test builds: make TESTREPO=... TESTASSET=... */
#define REPO "leleletus/nsmbw-switch-port"
#define ASSET_S1 "NSMBWnx-Switch1.nro"
#define ASSET_S2 "NSMBWnx-Switch2.nro"
#endif
#define T(en, es) (C.spanish ? (es) : (en))

enum { HOME, PC_HELP, OFFER, DOWNLOADING, FAILED, RESTART };
enum { NET_OFF, NET_RUNNING, NET_OK, NET_FAILED };

static app_config C;
static lnx_theme theme;
static int screen, dirty, last_step;
static int stay, dismissed;   /* the player held L or looked at the help; the player answered the update offer */
static char game_file[512], data_dir[512], skip_game[520], skip_files[520], files_key[200], user_agent[64], app_name[64];

/* Written by one worker each, read by the UI after its *_done / net flag is set. */
static pthread_t check_thread, net_thread, dl_thread;
static int check_started, net_started, dl_started;
static volatile int check_done, check_cancel, net, seen_check, seen_net;
static int nro_state;
static char nro_version[32];
static data_report data;
static lnx_update_offer release;   /* .available: a newer version of this program */
static lnx_dl_progress dl;
static char dl_path[520];

static int start(pthread_t *t, void *(*f)(void *)) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 512 * 1024);
    int ok = pthread_create(t, &a, f, NULL) == 0;
    pthread_attr_destroy(&a);
    return ok;
}

static void *check_run(void *u) {
    struct stat st;
    (void)u;
    nro_state = check_nro(game_file, nro_version, sizeof(nro_version));
    if (nro_state == -1) { /* until 1.0.7 the game was NSMBWnx.nro, the name this app has now: tell them apart by the size */
        char old[512];
        snprintf(old, sizeof(old), "%s/NSMBWnx.nro", C.port_dir);
        if (stat(old, &st) == 0 && st.st_size > 20 << 20) {
            snprintf(game_file, sizeof(game_file), "%s", old);
            nro_state = check_nro(game_file, nro_version, sizeof(nro_version));
        }
    }
    snprintf(data_dir, sizeof(data_dir), "%s/data", C.port_dir);
    if (stat(data_dir, &st) != 0) { /* folder name of the first versions of the port */
        char old[512];
        snprintf(old, sizeof(old), "%s/SMNE01", C.port_dir);
        if (stat(old, &st) == 0) snprintf(data_dir, sizeof(data_dir), "%s", old);
    }
    check_data(data_dir, &data, &check_cancel);
    snprintf(files_key, sizeof(files_key), "%d %s", data.files_bad, data.first_bad);
    __sync_synchronize();
    check_done = 1;
    return NULL;
}

static void *net_run(void *u) {
    lnx_updater_cfg g = {0};
    long status = 0;
    (void)u;
    g.repo = REPO;
    g.current_version = C.version;
    g.asset_switch1 = ASSET_S1;
    g.asset_switch2 = ASSET_S2;
    g.user_agent = user_agent;
    g.update_cfg_path = C.skip_file;
    g.api_base = C.api_base;
    g.timeout_s = 4; /* the game waits for this */
    int ok = lnx_check_latest_release(&g, &release, &status) == 0;
    __sync_synchronize();
    net = ok ? NET_OK : NET_FAILED;
    return NULL;
}

static void *dl_run(void *u) {
    (void)u;
    lnx_download_offer(&release, dl_path, user_agent, &dl);
    return NULL;
}

static void go(int s) {
    screen = s;
    dirty = 1;
}

void app_start(const app_config *cfg) {
    char old[520];
    C = *cfg;
    theme = lnx_theme_nsmbw();
    snprintf(game_file, sizeof(game_file), "%s/NSMBWnx.game", C.port_dir);
    snprintf(skip_game, sizeof(skip_game), "%s.game", C.skip_file);
    snprintf(skip_files, sizeof(skip_files), "%s.files", C.skip_file);
    snprintf(user_agent, sizeof(user_agent), "NSMBWnx/%s", C.version);
    snprintf(app_name, sizeof(app_name), "NSMBWnx %s", C.version);
    if (C.self_nro[0]) { /* left by the previous update */
        snprintf(old, sizeof(old), "%s.old", C.self_nro);
        remove(old);
        snprintf(dl_path, sizeof(dl_path), "%s.new", C.self_nro);
        remove(dl_path);
    }
    go(HOME);
    check_started = start(&check_thread, check_run);
    if (C.online) {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        net = NET_RUNNING;
        net_started = start(&net_thread, net_run);
        if (!net_started) net = NET_FAILED;
    }
}

static int files_warning(void) { return data.state == DATA_INCOMPLETE && !lnx_is_version_skipped(skip_files, files_key); }
static int playable(void) { return check_done && nro_state == 0 && (data.state == DATA_OK || (data.state == DATA_INCOMPLETE && data.playable)); }
static int ready(void) { return playable() && !files_warning(); }
/* The game part is older than the last improvements to it. This app cannot download them: it is built on the PC. */
static int game_outdated(void) { return check_done && nro_state == 0 && lnx_compare_versions(C.game_version, nro_version) > 0; }
static int game_notice(void) { return game_outdated() && !lnx_is_version_skipped(skip_game, C.game_version); }
static int can_update(void) { return net == NET_OK && release.available && C.self_nro[0]; }

static void download(void) {
    if (dl_started) pthread_join(dl_thread, NULL);
    memset(&dl, 0, sizeof(dl));
    dl.state = LNX_STATE_RUNNING;
    dl.bytes_total = release.size;
    last_step = -1;
    dl_started = start(&dl_thread, dl_run);
    if (!dl_started) {
        snprintf(dl.error, sizeof(dl.error), "pthread_create");
        dl.state = LNX_STATE_FAILED;
    }
    go(DOWNLOADING);
}

int app_keys(unsigned k) {
    if (k & KEY_L) stay = 1;
    if (!k) return APP_RUN;
    switch (screen) {
    case HOME:
        if (k & KEY_PLUS) return APP_EXIT;
        if ((k & KEY_A) && playable()) return APP_LAUNCH;
        if ((k & KEY_X) && can_update()) go(OFFER);
        else if ((k & KEY_X) && playable() && (files_warning() || game_notice())) {
            if (files_warning()) lnx_write_skip_version(skip_files, files_key);
            else lnx_write_skip_version(skip_game, C.game_version);
            go(HOME);
        } else if (k & KEY_Y) stay = 1, go(PC_HELP);
        break;
    case PC_HELP:
        if (k & KEY_PLUS) return APP_EXIT;
        if (k & KEY_B) go(HOME);
        break;
    case OFFER:
        if (k & KEY_A) download();
        else if (k & KEY_B) dismissed = 1, go(HOME);
        else if (k & KEY_X) {
            lnx_write_skip_version(C.skip_file, release.version);
            release.available = 0;
            go(HOME);
        }
        break;
    case DOWNLOADING:
        if (k & KEY_B) dl.cancel = 1, dirty = 1;
        break;
    case FAILED:
        if (k & KEY_A) download();
        else if (k & KEY_B) dismissed = 1, go(HOME);
        break;
    case RESTART:
        if (k & KEY_PLUS) return APP_EXIT;
        if (k & KEY_A) return APP_LAUNCH;
        break;
    }
    return APP_RUN;
}

int app_tick(void) {
    if (check_done != seen_check || net != seen_net) {
        seen_check = check_done;
        seen_net = net;
        dirty = 1;
        if (screen == HOME && can_update()) go(OFFER);
    }
    if (screen == DOWNLOADING) {
        int step = dl.bytes_total ? (int)(dl.bytes_done * 200 / dl.bytes_total) : 0;
        if (step != last_step) last_step = step, dirty = 1;
        if (dl.state == LNX_STATE_DONE) {
            if (lnx_atomic_swap(C.self_nro, dl_path) == 0) go(RESTART);
            else {
                snprintf(dl.error, sizeof(dl.error), "%s", T("The program could not replace its own file on the SD card",
                                                             "El programa no pudo reemplazar su propio archivo en la SD"));
                dl.state = LNX_STATE_FAILED;
                remove(dl_path);
                go(FAILED);
            }
        } else if (dl.state == LNX_STATE_CANCELLED || dl.state == LNX_STATE_FAILED) go(FAILED);
    }
    int d = dirty;
    dirty = 0;
    return d;
}

int app_auto(void) {
    if (stay || screen != HOME || !ready() || net == NET_RUNNING) return APP_RUN;
    if ((can_update() && !dismissed) || game_notice()) return APP_RUN;
    return APP_LAUNCH;
}

int app_busy(void) { return !check_done || net == NET_RUNNING || screen == DOWNLOADING; }

void app_stop(void) {
    check_cancel = 1;
    dl.cancel = 1;
    if (check_started) pthread_join(check_thread, NULL);
    if (net_started) pthread_join(net_thread, NULL);
    if (dl_started) pthread_join(dl_thread, NULL);
    if (C.online) curl_global_cleanup();
}

const char *app_next(void) { return screen == RESTART ? C.self_nro : game_file; }

/* ---------------------------------------------------------------- screens */

static void row(int y, int mark, const char *title, const char *text) {
    lnx_ui_round(60, y, 740, 146, 14, theme.card_bg);
    y += (146 - 38 - lnx_ui_text(0, 0, 630, 20, 0, text, 3, 0)) / 2;
    lnx_ui_mark(84, y, 40, mark, &theme);
    lnx_ui_text(146, y, 630, 25, theme.text_main, title, 1, 1);
    lnx_ui_text(146, y + 38, 630, 20, theme.text_body, text, 3, 1);
}

static void qr_card(int y, const char *caption) {
    lnx_ui_round(824, y, 396, 470, 14, theme.card_bg);
    lnx_ui_qr(872, y + 24, 300, TOOL_URL);
    int h = lnx_ui_text(0, 0, 356, 19, 0, caption, 0, 0);
    lnx_ui_text(844, y + 340 + (110 - h) / 2, 356, 19, theme.text_body, caption, 0, 1);
}

static void draw_home(void) {
    char a[256], b[400], c[256];
    int ma, mb, mc;
    if (!check_done) {
        ma = mb = LNX_MARK_WAIT;
        snprintf(a, sizeof(a), "%s", T("Checking...", "Comprobando..."));
        snprintf(b, sizeof(b), "%s", a);
    } else {
        ma = nro_state == 0 ? LNX_MARK_OK : LNX_MARK_BAD;
        /* until 1.0.6 every build said 0.3 */
        if (nro_state == 0 && lnx_compare_versions(nro_version, "1.0.0") < 0)
            snprintf(a, sizeof(a), "%s", T("Installed, a version older than 1.0.7.", "Instalado, una versión anterior a la 1.0.7."));
        else if (nro_state == 0) snprintf(a, sizeof(a), T("Installed, version %s.", "Instalado, versión %s."), nro_version);
        else if (nro_state == -1) snprintf(a, sizeof(a), "%s", T("The game part is missing (NSMBWnx.game). You build it on a PC from your own copy of the game: see the code on the right.",
                                                                  "Falta la parte del juego (NSMBWnx.game). Se construye en un PC con tu propia copia: mira el código de la derecha."));
        else snprintf(a, sizeof(a), "%s", T("NSMBWnx.game is damaged or was not copied completely. Copy it again.",
                                           "NSMBWnx.game está dañado o no se copió completo. Cópialo otra vez."));
        mb = data.state == DATA_OK ? LNX_MARK_OK : playable() ? LNX_MARK_WARN : LNX_MARK_BAD;
        if (data.state == DATA_OK) snprintf(b, sizeof(b), T("Complete: %d files checked.", "Completos: %d archivos comprobados."), data.files_total);
        else if (data.state == DATA_NONE) snprintf(b, sizeof(b), T("Not found. They go in\n%s", "No están. Van en\n%s"), data_dir);
        else if (data.state == DATA_WRONG_GAME) snprintf(b, sizeof(b), "%s", T("These are from another version. Only the USA disc works (SMNE01, revision 1).",
                                                                            "Son de otra versión. Solo sirve el disco de EE. UU. (SMNE01, revisión 1)."));
        else snprintf(b, sizeof(b), T("%d files are missing or incomplete. Copy the data folder again. The first one is\n%.90s",
                                      "Faltan o están incompletos %d archivos. Copia otra vez la carpeta data. El primero es\n%.90s"), data.files_bad, data.first_bad);
    }
    if (game_outdated()) mc = LNX_MARK_WARN, snprintf(c, sizeof(c), T("There are improvements to the game: %s (yours is %s). Build it again on the PC and copy the folder. Your saves are kept.",
                                                                      "Hay mejoras del juego: %s (tienes la %s). Constrúyelo otra vez en el PC y copia la carpeta. Tus partidas se conservan."), C.game_version, nro_version);
    else if (net == NET_RUNNING) mc = LNX_MARK_WAIT, snprintf(c, sizeof(c), "%s", T("Checking...", "Comprobando..."));
    else if (net == NET_OFF) mc = LNX_MARK_NONE, snprintf(c, sizeof(c), "%s", T("No internet connection: not checked. You can play without it.", "Sin internet: no se comprobó. Puedes jugar sin conexión."));
    else if (net == NET_FAILED) mc = LNX_MARK_WARN, snprintf(c, sizeof(c), "%s", T("GitHub did not answer: not checked. You can play anyway.", "GitHub no respondió: no se comprobó. Puedes jugar igual."));
    else if (lnx_compare_versions(release.version, C.version) > 0) mc = LNX_MARK_WARN, snprintf(c, sizeof(c), T("Version %s of this app is out.", "Salió la versión %s de esta app."), release.version);
    else mc = LNX_MARK_OK, snprintf(c, sizeof(c), "%s", T("You have the latest version.", "Tienes la última versión."));

    lnx_ui_frame(&theme, ready() ? game_notice() ? T("There are improvements to the game", "Hay mejoras del juego") : T("Ready to play", "Listo para jugar") : check_done ? T("Something is missing", "Falta algo para jugar") : T("Checking...", "Comprobando..."), app_name);
    row(124, ma, T("The game", "El juego"), a);
    row(286, mb, T("Game files", "Archivos del juego"), b);
    row(448, mc, T("Updates", "Actualizaciones"), c);
    qr_card(124, T("PC tool and instructions. Scan it with your phone, or press Y to see the steps.",
                   "Herramienta para PC e instrucciones. Escanéalo con el móvil o pulsa Y para ver los pasos."));
    char keys[160];
    snprintf(keys, sizeof(keys), "%s%s%s%s", ready() ? T("[A] Play ", "[A] Jugar ") : playable() ? T("[A] Play anyway ", "[A] Jugar de todos modos ") : "",
             can_update() ? T("[X] Update this app ", "[X] Actualizar esta app ") : !playable() ? "" : files_warning() || game_notice() ? T("[X] Do not tell me again ", "[X] No volver a avisar ") : "", T("[Y] PC steps ", "[Y] Pasos en el PC "), T("[+] Exit", "[+] Salir"));
    lnx_ui_buttons(&theme, keys);
}

static void draw_help(void) {
    static const char *en[] = {"On your PC, open the address of the code (also written below it).",
                               "Follow \"How it is built\". You need your own copy of New Super Mario Bros. Wii, USA (SMNE01).",
                               "The tool makes a folder named switch. Copy it to the root of the SD card.",
                               "Open NSMBWnx again: it checks that everything arrived."};
    static const char *es[] = {"En tu PC, abre la dirección del código (también está escrita debajo).",
                               "Sigue el apartado de compilación. Necesitas tu propia copia de New Super Mario Bros. Wii de EE. UU. (SMNE01).",
                               "La herramienta crea una carpeta llamada switch. Cópiala a la raíz de la SD.",
                               "Abre otra vez NSMBWnx: comprueba que llegó todo."};
    lnx_ui_frame(&theme, T("Prepare the game on a PC", "Preparar el juego en un PC"), app_name);
    for (int i = 0; i < 4; i++) {
        char n[2] = {(char)('1' + i), 0};
        int y = 124 + i * 120;
        lnx_ui_round(60, y, 740, 106, 14, theme.card_bg);
        lnx_ui_round(84, y + 31, 44, 44, 22, theme.accent_top);
        lnx_ui_text(106 - lnx_ui_width(n, 24) / 2, y + 36, 40, 24, theme.text_main, n, 1, 1);
        const char *s = C.spanish ? es[i] : en[i];
        int h = lnx_ui_text(0, 0, 620, 21, 0, s, 3, 0);
        lnx_ui_text(152, y + (106 - h) / 2, 620, 21, theme.text_body, s, 3, 1);
    }
    qr_card(124, "github.com/leleletus/\nnsmbw-switch-port");
    lnx_ui_buttons(&theme, T("[B] Back [+] Exit", "[B] Volver [+] Salir"));
}

static void draw_offer(void) {
    char s[600], size[32], notes[3000];
    lnx_format_bytes((double)release.size, size, sizeof(size));
    snprintf(s, sizeof(s), T("Update available: %s", "Actualización disponible: %s"), release.version);
    lnx_ui_frame(&theme, s, app_name);
    snprintf(s, sizeof(s), T("You have NSMBWnx %s. This downloads %s (%s) from the port's GitHub releases, checks its SHA-256 and replaces this app. The game, its files and your saves are not touched. If there are also improvements to the game, you will be told next.",
                             "Tienes NSMBWnx %s. Se descarga %s (%s) de las versiones publicadas en GitHub, se comprueba su SHA-256 y se reemplaza esta app. No se tocan el juego, sus archivos ni tus partidas. Si también hay mejoras del juego, te avisará después."),
             C.version, release.asset_name, size);
    int y = 120 + lnx_ui_text(60, 120, 1160, 21, theme.text_body, s, 0, 1) + 18;
    lnx_format_notes(release.body, notes, sizeof(notes));
    int lines = (LNX_FOOTER_Y - 24 - y) / 28;
    if (lnx_ui_text(0, 0, 1160, 20, 0, notes, 0, 0) > lines * 28) {
        lines -= 1;
        lnx_ui_text(60, y + lines * 28, 1160, 20, theme.text_muted, T("More in the release notes on GitHub.", "El resto está en las notas de la versión en GitHub."), 1, 1);
    }
    lnx_ui_text(60, y, 1160, 20, theme.text_muted, notes, lines, 1);
    lnx_ui_buttons(&theme, T("[A] Update now [B] Later [X] Skip this version", "[A] Actualizar [B] Más tarde [X] Saltar esta versión"));
}

static void draw_download(void) {
    char s[160], a[32], b[32];
    double f = dl.bytes_total ? (double)dl.bytes_done / (double)dl.bytes_total : 0;
    snprintf(s, sizeof(s), T("Downloading the update (%s)", "Descargando la actualización (%s)"), release.version);
    lnx_ui_frame(&theme, s, app_name);
    lnx_format_bytes((double)dl.bytes_done, a, sizeof(a));
    lnx_format_bytes((double)dl.bytes_total, b, sizeof(b));
    snprintf(s, sizeof(s), T("%s of %s", "%s de %s"), a, b);
    lnx_ui_text(60, 250, 1160, 24, theme.text_body, s, 1, 1);
    snprintf(s, sizeof(s), "%d %%", (int)(f * 100));
    lnx_ui_text(60, 300, 1160, 64, theme.text_main, s, 1, 1);
    lnx_ui_bar(&theme, 60, 410, 1160, 22, f);
    lnx_ui_buttons(&theme, dl.cancel ? T("[B] Stopping...", "[B] Deteniendo...") : T("[B] Cancel", "[B] Cancelar"));
}

static void message(const char *title, int mark, const char *text, const char *keys) {
    lnx_ui_frame(&theme, title, app_name);
    lnx_ui_round(60, 210, 1160, 260, 14, theme.card_bg);
    lnx_ui_mark(110, 300, 80, mark, &theme);
    int h = lnx_ui_text(0, 0, 940, 24, 0, text, 6, 0);
    lnx_ui_text(240, 340 - h / 2, 940, 24, theme.text_body, text, 6, 1);
    lnx_ui_buttons(&theme, keys);
}

void app_draw(void) {
    char s[600];
    switch (screen) {
    case HOME: draw_home(); break;
    case PC_HELP: draw_help(); break;
    case OFFER: draw_offer(); break;
    case DOWNLOADING: draw_download(); break;
    case FAILED:
        if (dl.state == LNX_STATE_CANCELLED) snprintf(s, sizeof(s), "%s", T("Nothing was changed.", "No se cambió nada."));
        else if (dl.mismatch) snprintf(s, sizeof(s), "%s", T("Nothing was changed. The downloaded file does not match the SHA-256 published on GitHub, so it was deleted.",
                                                             "No se cambió nada. El archivo descargado no coincide con el SHA-256 publicado en GitHub, así que se borró."));
        else snprintf(s, sizeof(s), "%s\n%s", T("Nothing was changed. Check the internet connection and try again.", "No se cambió nada. Comprueba la conexión a internet y prueba otra vez."), dl.error);
        message(dl.state == LNX_STATE_CANCELLED ? T("Update cancelled", "Actualización cancelada") : T("The update stopped", "La actualización se detuvo"),
                LNX_MARK_WARN, s, T("[A] Try again [B] Continue without updating", "[A] Probar otra vez [B] Seguir sin actualizar"));
        break;
    case RESTART:
        snprintf(s, sizeof(s), T("NSMBWnx %s is installed.", "NSMBWnx %s está instalado."), release.version);
        message(T("Updated", "Actualizado"), LNX_MARK_OK, s, T("[A] Continue [+] Exit", "[A] Continuar [+] Salir"));
        break;
    }
}
