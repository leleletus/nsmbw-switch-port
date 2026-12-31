/* NSMBWnx Setup: what the program does, without anything specific to a console. main_switch.c and tests/main_pc.c run it. */
#ifndef APP_H
#define APP_H
#include <stdint.h>

#define TOOL_URL "https://github.com/leleletus/nsmbw-switch-port"

enum { KEY_A = 1, KEY_B = 2, KEY_X = 4, KEY_Y = 8, KEY_PLUS = 16 };
enum { APP_RUN, APP_EXIT, APP_LAUNCH };

typedef struct {
    const char *port_dir;   /* folder of the port: NSMBWnx.nro and data/ */
    const char *self_nro;   /* this program's own file, "" if unknown (then it never offers to update itself) */
    const char *skip_file;  /* update.cfg of this program */
    const char *version;    /* version of this program */
    const char *api_base;   /* NULL = GitHub */
    int spanish;
    int online;
    int panel;              /* stay in the panel instead of starting the game when nothing needs attention */
} app_config;

void app_start(const app_config *cfg);   /* starts the checks on worker threads */
int app_keys(unsigned down);             /* APP_* */
int app_tick(void);                      /* 1 when the picture changed */
void app_draw(void);                     /* into the lnx_ui target */
int app_auto(void);                      /* APP_LAUNCH once everything is ready and there is nothing to tell, else APP_RUN */
int app_busy(void);                      /* a check or a download is running */
void app_stop(void);                     /* cancels and waits for the threads */
const char *app_port_nro(void);          /* what APP_LAUNCH starts */
int app_port_knows_checked(void);        /* that version accepts --checked: it does not ask GitHub again */
#endif
