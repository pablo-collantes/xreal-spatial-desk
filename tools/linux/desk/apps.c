#define _GNU_SOURCE
#include "apps.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "hypr.h"

/** How well desktop entry [path] (file [file]) names class [cls]: 3 its StartupWMClass, 2 its file
 * name, 1 the last part of a dotted file name (org.gnome.Nautilus for Nautilus); 0 not, or hidden. */
static int score(const char *path, const char *file, const char *cls) {
    char stem[256];
    snprintf(stem, sizeof stem, "%.*s", (int)(strlen(file) - 8), file);
    const char *dot = strrchr(stem, '.');
    int s = !strcasecmp(stem, cls) ? 2 : dot && !strcasecmp(dot + 1, cls) ? 1 : 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[512];
    int in_entry = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') {
            in_entry = !strcmp(line, "[Desktop Entry]");
            continue;
        }
        if (!in_entry) continue;
        if (!strncmp(line, "StartupWMClass=", 15) && !strcasecmp(line + 15, cls)) s = 3;
        if (!strcmp(line, "Hidden=true") || !strcmp(line, "Type=Link")) {
            s = 0;
            break;
        }
    }
    fclose(f);
    return s;
}

/** The best entry for [cls] in [dir]/applications into [best], if better than [*best_score]. */
static void search(const char *dir, const char *cls, char *best, size_t size, int *best_score) {
    char apps[512];
    snprintf(apps, sizeof apps, "%s/applications", dir);
    DIR *d = opendir(apps);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n <= 8 || strcmp(e->d_name + n - 8, ".desktop")) continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", apps, e->d_name);
        int s = score(path, e->d_name, cls);
        if (s > *best_score) *best_score = s, snprintf(best, size, "%s", path);
    }
    closedir(d);
}

int apps_launch(const char *cls) {
    char best[1024] = "", dir[512];
    int best_score = 0;
    // The user's own entries first: they win a tie with the system's.
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME"), *dirs = getenv("XDG_DATA_DIRS");
    if (data) snprintf(dir, sizeof dir, "%s", data);
    else snprintf(dir, sizeof dir, "%s/.local/share", home ? home : ".");
    search(dir, cls, best, sizeof best, &best_score);
    char list[2048];
    snprintf(list, sizeof list, "%s", dirs && dirs[0] ? dirs : "/usr/local/share:/usr/share");
    for (char *save = NULL, *p = strtok_r(list, ":", &save); p; p = strtok_r(NULL, ":", &save)) search(p, cls, best, sizeof best, &best_score);
    if (!best_score) {
        printf("apps: no desktop entry names windows of class %s\n", cls);
        return 0;
    }
    if (strchr(best, '\'') || strstr(best, "]]")) return 0; // it goes into the shell and Lua quoted
    if (getenv("XDESK_TEST")) {
        printf("apps: would start %s for %s\n", best, cls);
        return 1;
    }
    char lua[1200];
    snprintf(lua, sizeof lua, "hl.dsp.exec_cmd([[gio launch '%s']])", best);
    int ok = hypr_dispatch(lua) == 0;
    printf("apps: %s %s for %s\n", ok ? "started" : "couldn't start", best, cls);
    return ok;
}
