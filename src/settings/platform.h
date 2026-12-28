#pragma once

/*
 * What the settings app asks of the console, behind one seam: the SD folder,
 * the running application, ending it, the installed titles with their icons,
 * and the home screen's icon cache.
 * platform_switch.c uses the system services; platform_desktop.c answers
 * from environment variables for the desktop build (screenshots).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The Ounce2NX folder: sdmc:/switch/ounce2nx on the console; $O2N_SD_ROOT
   on the desktop. */
const char *o2n_ui_root(void);

typedef struct {
    uint32_t rc;   /* pm:dmnt result; 0 when it answered */
    uint64_t pid;  /* 0: no application runs */
    uint64_t tid;  /* its program ID */
    bool self;     /* this app runs as the application (title takeover) */
} O2nUiApp;

void o2n_ui_running_app(O2nUiApp *out);
/* Ends a process (pm:shell). Returns the result code, 0 on success. */
uint32_t o2n_ui_end_app(uint64_t pid);

/* Whether a title is installed: 1 or 0, or -1 when the system does not say. */
int o2n_ui_title_installed(uint64_t tid);
/* The icon in an installed title, a JPEG picture, into buf (the HOME menu
   can still show an older one). Returns its size, or 0 when there is none or
   it does not fit. */
#define O2N_UI_TITLE_ICON_MAX 0x20000u
size_t o2n_ui_title_icon(uint64_t tid, uint8_t *buf, size_t cap);

typedef struct {
    uint32_t rc_cache, rc_storage; /* ns results of the two reads */
    uint64_t cache_bytes, storage_bytes; /* icon sizes, 0 when missing */
    bool same;                     /* both present and byte for byte equal */
} O2nUiIcon;

/* Compares the home screen's cached icon of a title with the installed one. */
uint32_t o2n_ui_icon_compare(uint64_t tid, O2nUiIcon *out);
/* Empties the home screen's icon and name cache (ns command 401). */
uint32_t o2n_ui_icon_cache_clear(void);

/* Opens a packed title's own files (its RomFS; o2n/packed.h). own: this app
   runs inside that title (opened from its start screen); else the
   installed title tid. root gets the folder that holds its packed.ini and
   game/ ("o2ntitle:/ounce2nx"; not romfs:, which is this app's own).
   Returns 0, or the fs result. o2n_ui_title_unmount closes it.
   The desktop build: $O2N_UI_TITLE_DIR stands in for the title's RomFS. */
uint32_t o2n_ui_title_mount(uint64_t tid, bool own, char *root, size_t rootsz);
void o2n_ui_title_unmount(void);

/* What the parts of games are made of in this version (scripts/o2n_parts.py),
   a file of the app's RomFS. The desktop build: $O2N_UI_PARTS, or none. */
const char *o2n_ui_parts(void);

/* Called by the file check at each file it starts. The desktop build waits
   $O2N_UI_CHECK_PAUSE milliseconds there (screenshots of a check while it
   runs); the console does nothing. */
void o2n_ui_check_pause(void);

/* The console's language code (set GetLanguageCode), such as "en-US";
   empty when the console does not answer. */
void o2n_ui_console_language(char out[8]);

#ifdef __cplusplus
}
#endif
