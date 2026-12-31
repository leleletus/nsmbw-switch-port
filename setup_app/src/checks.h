/* Checks of the installed port. Only reads files; it contains nothing from the game except the SHA-256 of its main.dol. */
#ifndef CHECKS_H
#define CHECKS_H
#include <stddef.h>
#include <stdint.h>

enum { DATA_OK, DATA_NONE, DATA_WRONG_GAME, DATA_INCOMPLETE };

typedef struct {
    int state;          /* DATA_* */
    int files_total;    /* listed in fst.bin */
    int files_bad;      /* missing or with another size */
    char first_bad[160];
    int playable;       /* only files the game may never ask for are bad, or files changed on purpose */
} data_report;

/* Version written in the .nro (NACP). 0 = ok, -1 = no file, -2 = not a complete .nro. */
int check_nro(const char *path, char *version, size_t cap);
/* `data` holds sys/ and files/. *cancel stops it early. */
void check_data(const char *data, data_report *r, volatile int *cancel);
#endif
