/* Stage in the destination directory. Publish only after successful native
 * save, close, watermark processing and avc3 tagging. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "export.h"

/* Detect an open destination before starting a long save. A second check
 * prevents replacing a new or edited file that appeared during the export. */
static bool destination(WMExport *job, bool initial) {
    HANDLE h = CreateFileW(job->target, FILE_READ_ATTRIBUTES | DELETE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        job->replace = false;
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    }
    BY_HANDLE_FILE_INFORMATION file;
    bool ok = GetFileInformationByHandle(h, &file);
    CloseHandle(h);
    if (!ok || (file.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_DIRECTORY)))
        return false;
    if (initial) {
        job->replace = true;
        job->previous = file;
        return true;
    }
    const BY_HANDLE_FILE_INFORMATION *p = &job->previous;
    return job->replace && file.dwVolumeSerialNumber == p->dwVolumeSerialNumber &&
           file.nFileIndexHigh == p->nFileIndexHigh && file.nFileIndexLow == p->nFileIndexLow &&
           file.nFileSizeHigh == p->nFileSizeHigh && file.nFileSizeLow == p->nFileSizeLow &&
           CompareFileTime(&file.ftLastWriteTime, &p->ftLastWriteTime) == 0;
}

static bool stage(WMExport *job, const char *name, char **utf8) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, NULL, 0);
    if (n <= 1 || n > 32767)
        return false;
    wchar_t *wide = malloc(n * sizeof(*wide));
    if (!wide)
        return false;
    DWORD count = 0;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wide, n))
        count = GetFullPathNameW(wide, 0, NULL, NULL);
    if (count && count <= 32767)
        job->target = malloc(count * sizeof(wchar_t));
    if (!job->target || !GetFullPathNameW(wide, count, job->target, NULL)) {
        free(wide);
        return false;
    }
    free(wide);
    const wchar_t *last = wcsrchr(job->target, L'\\');
    if (!last || !last[1] || wcspbrk(last + 1, L"<>:\"|?*") || !destination(job, true))
        return false;
    size_t dir = last + 1 - job->target;
    wchar_t *temp = malloc((dir + 96) * sizeof(wchar_t));
    if (!temp)
        return false;
    wmemcpy(temp, job->target, dir);
    swprintf(temp + dir, 96, L"MarkedMP4-%lu-%llu.partial.mp4", GetCurrentProcessId(),
             (unsigned long long)GetTickCount64());
    if (!_wcsicmp(temp, job->target)) {
        free(temp);
        return false;
    }
    HANDLE file =
        CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        free(temp);
        return false;
    }
    CloseHandle(file);
    job->staging = temp;
    n = WideCharToMultiByte(CP_UTF8, 0, temp, -1, NULL, 0, NULL, NULL);
    if (!n)
        return false;
    *utf8 = malloc(n);
    return *utf8 && WideCharToMultiByte(CP_UTF8, 0, temp, -1, *utf8, n, NULL, NULL);
}

const char *wm_begin(WMExport *job, const char *target, char **staging, unsigned width,
                     unsigned height) {
    const char *error = wm_load_logo(&job->logo);
    if (error)
        return error;
    if (width > 4096 || height > 2304 || width < (unsigned)(job->logo.width + job->logo.right) ||
        height < (unsigned)job->logo.height)
        return "Video dimensions are unsupported or smaller than the watermark.";
    if (!stage(job, target, staging))
        return "Check the output name, folder permissions and open files. The destination must be "
               "writable.";
    /* Limit the number of simultaneous reference-picture buffers at larger
     * resolutions. Each lane retains only its own bounded packet window. */
    unsigned limit = (1280u * 720 * 16) / (width * height);
    SYSTEM_INFO sys;
    GetSystemInfo(&sys);
    if (limit > sys.dwNumberOfProcessors)
        limit = sys.dwNumberOfProcessors;
    job->queue = wm_queue_create(&job->logo, limit ? limit : 1);
    if (!job->queue)
        return "Cannot initialize watermark workers.";
    printf("[MarkedMP4] logo=%dx%d opacity=%d%% right=%d video=%ux%u\n", job->logo.width,
           job->logo.height, job->logo.opacity, job->logo.right, width, height);
    return NULL;
}

bool wm_commit(WMExport *job) {
    if (!job->saved || !job->staging || !job->target)
        return false;
    if (!destination(job, false) ||
        !MoveFileExW(job->staging, job->target,
                     MOVEFILE_WRITE_THROUGH | (job->replace ? MOVEFILE_REPLACE_EXISTING : 0))) {
        job->keep = true;
        return false;
    }
    free(job->staging);
    job->staging = NULL;
    return true;
}

void wm_release(WMExport *job) {
    wm_queue_destroy(job->queue);
    free(job->logo.rgba);
    if (job->staging && !job->keep && !DeleteFileW(job->staging) &&
        GetLastError() != ERROR_FILE_NOT_FOUND)
        fprintf(stderr, "[MarkedMP4] Could not remove incomplete staging file (%lu).\n",
                GetLastError());
    free(job->target);
    free(job->staging);
    *job = (WMExport){0};
}
