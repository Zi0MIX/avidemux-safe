/* Native tests run beside an isolated settings directory. The dialog template
 * is exercised without opening a visible window or touching a live app. */
#include "../src/watermark/settings.c"
#include "../src/watermark/export.h"

static const char *test_profile;

const char *wm_profile_directory(void) { return test_profile; }

#define CHECK(test)                                                                                \
    do {                                                                                           \
        if (!(test)) {                                                                             \
            fprintf(stderr, "Line %d failed: %s\n", __LINE__, #test);                              \
            return false;                                                                          \
        }                                                                                          \
    } while (0)

static bool packet_tests(void) {
    WMSlice slice;
    uint8_t sample[] = {0, 0, 0, 1,    0x67, 0, 0, 0, 1, 0x68, 0,
                        0, 0, 2, 0x65, 0xaa, 0, 0, 0, 1, 0x41};
    for (unsigned n = 0; n < 16; ++n)
        CHECK(wm_scan(sample, n, &slice));
    CHECK(!wm_scan(sample, 16, &slice));
    CHECK(slice.has_headers && slice.idr && slice.offset == 10 && slice.length == 2);
    CHECK(wm_scan(sample, sizeof(sample), &slice)); /* Two slices cannot be rewritten. */
    sample[14] |= 128;
    CHECK(wm_scan(sample, 16, &slice));
    sample[14] = 0x41;
    CHECK(!wm_scan(sample + 10, 6, &slice));
    CHECK(!slice.has_headers && !slice.idr);
    sample[10] = 255;
    CHECK(wm_scan(sample, 16, &slice));
    return true;
}

static bool preview_tests(HWND dlg) {
    HDC dc = CreateCompatibleDC(NULL);
    CHECK(dc);
    BITMAPINFO info = dib(400, 64);
    uint32_t *pixels = NULL;
    HBITMAP image = CreateDIBSection(dc, &info, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    CHECK(image && pixels);
    HGDIOBJ old = SelectObject(dc, image);
    DRAWITEMSTRUCT item = {.hDC = dc, .rcItem = {0, 0, 400, 64}};
    CHECK(SendMessageW(dlg, WM_DRAWITEM, ID_PREVIEW, (LPARAM)&item));
    GdiFlush();
    int bright = 0, dark = 0;
    for (int y = 0; y < 64; y++) {
        for (int x = 0; x < 200; x++) {
            bright += (pixels[y * 400 + x] & 255) > 40;
            dark += (pixels[y * 400 + x + 200] & 255) < 215;
        }
    }
    CHECK(bright && dark);
    SelectObject(dc, old);
    DeleteObject(image);
    DeleteDC(dc);
    return true;
}

static bool settings_tests(void) {
    wchar_t file[2048], directory[2048];
    static char profile[8192];
    CHECK(!settings_path(file, ARRAYSIZE(file)));
    test_profile = "C:\\test-\xc5\x81/";
    CHECK(settings_path(file, ARRAYSIZE(file)));
    CHECK(!wcscmp(file, L"C:\\test-\x0141/watermark.ini"));
    CHECK(!settings_path(file, wcslen(file)));
    DWORD len = GetFullPathNameW(L"settings", ARRAYSIZE(directory), directory, NULL);
    CHECK(len && len < ARRAYSIZE(directory));
    CHECK(WideCharToMultiByte(CP_UTF8, 0, directory, -1, profile, sizeof(profile), NULL, NULL));
    test_profile = profile;
    CHECK(settings_path(file, ARRAYSIZE(file)));
    CHECK(!wcscmp(file + len, L"\\watermark.ini"));
    CHECK(GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES);
    Options o = {.height = 16, .opacity = 10, .outline = true, .right = 159};
    WMLogo l = {0};
    CHECK(rasterize(&o, &l)); /* Blank */
    wcscpy(o.text, L"TEST \x0141");
    CHECK(!rasterize(&o, &l));
    CHECK(l.width >= 16 && !(l.width & 1) && l.height == 16 && l.right == 160);
    int white = 0, black = 0;
    for (int i = 0; i < l.width * l.height; i++) {
        uint8_t *p = l.rgba + 4 * i;
        if (p[3] > 128) {
            white += p[0] > 200;
            black += p[0] < 55;
        }
    }
    CHECK(white > 0 && black > 0);
    free(l.rgba);
    l = (WMLogo){0};
    o.height = 20;
    CHECK(rasterize(&o, &l) && !l.rgba);
    o.height = 16;
    CHECK(save_options(&o));
    Dialog d = {0};
    CHECK(load_options(&d.options));
    CHECK(wcscmp(o.text, d.options.text) == 0 && d.options.opacity == 10 && d.options.outline);
    HWND dlg = CreateDialogParamW((HINSTANCE)&__ImageBase, MAKEINTRESOURCEW(ID_MARK_DIALOG), NULL,
                                  procedure, (LPARAM)&d);
    CHECK(dlg && d.ready && d.preview.rgba && !IsWindowVisible(dlg));
    CHECK(preview_tests(dlg));
    CHECK(IsWindowEnabled(GetDlgItem(dlg, IDOK)));
    CHECK(!IsWindowEnabled(GetDlgItem(dlg, ID_BROWSE)));
    SetDlgItemInt(dlg, ID_OPACITY, 0, FALSE);
    CHECK(!d.preview.rgba && !IsWindowEnabled(GetDlgItem(dlg, IDOK)));
    SetDlgItemInt(dlg, ID_OPACITY, 12, FALSE);
    SetDlgItemInt(dlg, ID_MARGIN, 2050, FALSE);
    CHECK(!d.preview.rgba);
    SetDlgItemInt(dlg, ID_MARGIN, 14, FALSE);
    CHECK(d.preview.rgba && d.preview.right == 14 && d.preview.opacity == 12);
    SendDlgItemMessageW(dlg, ID_HEIGHT, CB_SETCURSEL, 1, 0);
    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(ID_HEIGHT, CBN_SELCHANGE), 0);
    CHECK(d.preview.rgba && d.preview.height == 24);
    CHECK(preview_tests(dlg));
    SendDlgItemMessageW(dlg, ID_HEIGHT, CB_SETCURSEL, 2, 0);
    SendMessageW(dlg, WM_COMMAND, MAKEWPARAM(ID_HEIGHT, CBN_SELCHANGE), 0);
    CHECK(d.preview.rgba && d.preview.height == 32);
    CheckRadioButton(dlg, ID_TEXT, ID_IMAGE, ID_IMAGE);
    SendMessageW(dlg, WM_COMMAND, ID_IMAGE, 0);
    CHECK(!d.preview.rgba && !IsWindowEnabled(GetDlgItem(dlg, ID_CAPTION)));
    CHECK(!IsWindowEnabled(GetDlgItem(dlg, ID_OUTLINE)));
    CHECK(IsWindowEnabled(GetDlgItem(dlg, ID_BROWSE)));
    CHECK(GetFullPathNameW(L"empty.png", ARRAYSIZE(file), file, NULL));
    SetDlgItemTextW(dlg, ID_PATH, file);
    CHECK(!d.preview.rgba);
    CHECK(GetFullPathNameW(L"test.png", ARRAYSIZE(file), file, NULL));
    SetDlgItemTextW(dlg, ID_PATH, file);
    CHECK(d.preview.rgba && d.preview.width == 64 && d.preview.height == 32);
    CHECK(d.preview.rgba[3] == 0);
    const uint8_t *last = d.preview.rgba + 4 * (64 * 32 - 1);
    CHECK(last[0] >= 250 && last[1] < 5 && last[2] < 5 && last[3] == 128);
    CHECK(save_options(&d.options));
    CHECK(DestroyWindow(dlg));
    free(d.preview.rgba);
    CHECK(!wm_load_logo(&l) && l.width == 64 && l.height == 32 && l.right == 14 && l.opacity == 12);
    free(l.rgba);
    return true;
}

static bool staging_tests(void) {
    WMExport job = {0};
    char *staging = NULL;
    const char *target = "untouched.mp4";
    CHECK(GetFileAttributesA(target) == INVALID_FILE_ATTRIBUTES);
    HANDLE previous =
        CreateFileA(target, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(previous != INVALID_HANDLE_VALUE);
    CHECK(wm_begin(&job, target, &staging, 640, 368));
    CHECK(!job.queue && !job.staging);
    wm_release(&job);
    CHECK(CloseHandle(previous));
    CHECK(!wm_begin(&job, target, &staging, 640, 368));
    CHECK(staging && job.target && job.staging && job.queue);
    CHECK(!wm_queue_complete(job.queue));
    CHECK(!wm_commit(&job)); /* No successful save. */
    wchar_t *temp = _wcsdup(job.staging);
    CHECK(temp);
    wm_release(&job);
    free(staging);
    CHECK(GetFileAttributesW(temp) == INVALID_FILE_ATTRIBUTES);
    free(temp);
    CHECK(!wm_begin(&job, target, &staging, 640, 368));
    previous =
        CreateFileA(target, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(previous != INVALID_HANDLE_VALUE);
    job.saved = true;
    CHECK(!wm_commit(&job) && job.keep); /* Destination became locked during export. */
    temp = _wcsdup(job.staging);
    CHECK(temp);
    wm_release(&job);
    free(staging);
    CHECK(GetFileAttributesW(temp) != INVALID_FILE_ATTRIBUTES);
    free(temp);
    CHECK(GetFileSize(previous, NULL) == 0);
    CHECK(CloseHandle(previous));
    return true;
}

int main(void) {
    if (!packet_tests() || !settings_tests() || !staging_tests())
        return 1;
    puts("Watermark packet, dialog, PNG, settings and cancellation checks passed.");
    return 0;
}
