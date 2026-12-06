/*
 * libzerospot-hide-key.so: preloaded into Spotify Soloist when it plays
 * through PipeWire (the system libpulse, without the ALSA shim).
 *
 * Soloist only takes its API key as a command-line argument, which every
 * local program can read in /proc/PID/cmdline. The ALSA shim overwrote it
 * two seconds after start; this does the same when the shim isn't used.
 * It must not run in the constructor itself: Soloist reads its arguments
 * in main(), after constructors. The real key is never logged.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DECOY "hidden-by-zerospot"

/* arg_start / arg_end of this process (fields 48 and 49 of /proc/self/stat). */
static int arg_range(unsigned long *start, unsigned long *end) {
    char buf[4096];
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f) return -1;
    const int ok = fgets(buf, sizeof buf, f) != NULL;
    fclose(f);
    if (!ok) return -1;
    char *p = strrchr(buf, ')'); /* the command name may contain spaces */
    if (!p || p[1] != ' ') return -1;
    p += 2; /* now at field 3 */
    unsigned long field[50];
    int n = 0;
    char *save = NULL;
    for (char *tok = strtok_r(p, " ", &save); tok && n < 50; tok = strtok_r(NULL, " ", &save)) {
        field[n++] = strtoul(tok, NULL, 10);
    }
    if (n < 47) return -1;
    *start = field[45];
    *end = field[46];
    return 0;
}

static void hide_key(void) {
    unsigned long start = 0, end = 0;
    unsetenv("API_KEY");
    if (arg_range(&start, &end) != 0 || end <= start) return;
    char *p = (char *)(uintptr_t)start;
    char *const stop = (char *)(uintptr_t)end;
    while (p < stop) {
        char *next = p + strlen(p) + 1;
        if (strcmp(p, "--api-key") == 0 || strcmp(p, "-k") == 0) {
            if (next < stop && *next) {
                const size_t n = strlen(next);
                const size_t d = strlen(DECOY);
                memset(next, 0, n);
                memcpy(next, DECOY, d < n ? d : n);
            }
            return;
        }
        p = next;
    }
}

static void *later(void *unused) {
    (void)unused;
    usleep(2000000);
    hide_key();
    return NULL;
}

__attribute__((constructor)) static void start(void) {
    pthread_t t;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return;
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &attr, later, NULL);
    pthread_attr_destroy(&attr);
}
