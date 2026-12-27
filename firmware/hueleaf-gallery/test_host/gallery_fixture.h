#pragma once
#ifndef GALLERY_SOURCE
#error "GALLERY_SOURCE must point to gallery.c"
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <stdbool.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>

#include "gallery.h"
#include "gallery_hardware.h"

static int directory_opens, frame_stats, index_opens, selection_opens;
static int directory_error_at = -1;
static const char *card_names[GALLERY_MAX + 1], *index_text, *selection_text;
static int card_count, dir_pos;
static uint8_t frame_byte = 0x55;
static const uint8_t *frame_data;
static size_t frame_size = 172800;

static FILE *fake_open(const char *path, const char *mode) {
    (void)mode;
#ifdef GALLERY_LABEL_IO
    if (strstr(path, "/.labels/")) return label_open(path);
#endif
#ifdef GALLERY_SELECTION_IO
    if (!strcmp(path, GALLERY_SELECTION_PATH) || !strcmp(path, GALLERY_INDEX) ||
        !strcmp(path, GALLERY_DIR "/.slideshow.tmp") || !strcmp(path, GALLERY_DIR "/.index.tmp"))
        return selection_open(path,mode);
#endif
    if (strstr(path, "/slideshow.txt")) {
        selection_opens++;
        if (!selection_text) { errno=ENOENT; return NULL; }
        FILE *f=tmpfile(); assert(f); fputs(selection_text,f); rewind(f); return f;
    }
    if (strstr(path, "/index.txt")) {
        index_opens++;
        if (!index_text) { errno=ENOENT; return NULL; }
        FILE *f = tmpfile(); assert(f); fputs(index_text,f); rewind(f); return f;
    }
    bool found = strstr(path, "/one.bin") != NULL;
    for (int i=0; i<card_count; i++) if (strstr(path,card_names[i])) found=true;
    if (!found) return NULL;
    FILE *f = tmpfile(); assert(f);
    for (size_t i = 0; i < frame_size; ++i) fputc(frame_data ? frame_data[i] : frame_byte, f);
    rewind(f); return f;
}
static DIR *fake_opendir(const char *path) { (void)path; directory_opens++; dir_pos=0; return (DIR *)1; }
static struct dirent *fake_readdir(DIR *d) {
    (void)d; static struct dirent entry;
    if (dir_pos==directory_error_at) { errno=EIO; return NULL; }
    if (dir_pos==card_count) return NULL;
    strcpy(entry.d_name,card_names[dir_pos++]); return &entry;
}
static int fake_closedir(DIR *d) { (void)d; return 0; }
static int fake_stat(const char *path,struct stat *st) {
    frame_stats++;
    const char *name=strrchr(path,'/'); if (!name) return -1;
    for (int i=0; i<card_count; i++) if (!strcmp(name+1,card_names[i])) { st->st_size=172800; return 0; }
    return -1;
}
static int fake_mkdir(const char *path,mode_t mode) { (void)path;(void)mode; return 0; }
#define fopen fake_open
#define opendir fake_opendir
#define readdir fake_readdir
#define closedir fake_closedir
#define stat(path, st) fake_stat(path, st)
#define mkdir fake_mkdir
#include GALLERY_SOURCE
#include "../main/gallery_catalog.c"
#include "../main/gallery_selection.c"
#include "../main/gallery_persistence.c"
#include "../main/gallery_render.c"
#include "../main/gallery_picker.c"
#undef fopen
#undef opendir
#undef readdir
#undef closedir
#undef stat
#undef mkdir

#ifndef GALLERY_SELECTION_IO
bool file_store_recover(const char *path) { (void)path; return true; }
bool file_store_replace(const char *tmp, const char *path) { (void)tmp; (void)path; return false; }
#endif
#if !defined(GALLERY_STARTUP_TEST) && !defined(GALLERY_NO_WORKER_HELPERS)
static uint8_t shown_byte(void)
{
    return last_card_byte;
}

static void run_gallery_once(void)
{
    permit_wakes=1;
    if (!setjmp(escape)) gallery_task(NULL);
}
#endif

