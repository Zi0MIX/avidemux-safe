#ifndef WATERMARK_EXPORT_H
#define WATERMARK_EXPORT_H

#include "queue.h"
#include "settings.h"
#include <windows.h>

typedef struct {
    WMLogo logo;
    WMQueue *queue;
    wchar_t *target, *staging;
    BY_HANDLE_FILE_INFORMATION previous;
    bool saved, replace, keep;
} WMExport;

const char *wm_begin(WMExport *job, const char *target, char **staging, unsigned width,
                     unsigned height);
bool wm_commit(WMExport *job);
void wm_release(WMExport *job);

#endif
