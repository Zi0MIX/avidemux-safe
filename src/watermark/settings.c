/* Native, per-profile configuration. Rendering is done once on the caller's
 * thread, before workers start. They only see immutable, straight-alpha RGBA. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <wincodec.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "dialog.h"
#include "settings.h"

typedef struct {
    bool image, outline;
    unsigned opacity, height, right;
    wchar_t text[129], path[1024];
} Options;

typedef struct {
    Options options;
    WMLogo preview;
    bool ready;
} Dialog;

static const wchar_t *section = L"Watermark";
static const unsigned heights[] = {16, 24, 32, 48, 64};
extern IMAGE_DOS_HEADER __ImageBase;

static bool settings_path(wchar_t *path, size_t count) {
    const char *profile = wm_profile_directory();
    if (!profile || !*profile || !count || count > INT_MAX)
        return false;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, profile, -1, path, (int)count);
    if (n < 2)
        return false;
    const wchar_t *suffix = path[n - 2] == L'\\' || path[n - 2] == L'/'
                                ? L"watermark.ini"
                                : L"\\watermark.ini";
    return wcslen(suffix) <= count - (size_t)n && wcscat_s(path, count, suffix) == 0;
}

static bool load_options(Options *o) {
    wchar_t path[2048], mode[16];
    if (!settings_path(path, ARRAYSIZE(path)))
        return false;
    GetPrivateProfileStringW(section, L"Mode", L"Text", mode, ARRAYSIZE(mode), path);
    if (_wcsicmp(mode, L"Text") && _wcsicmp(mode, L"PNG"))
        return false;
    o->image = !_wcsicmp(mode, L"PNG");
    o->outline = GetPrivateProfileIntW(section, L"Outline", 1, path) != 0;
    o->height = GetPrivateProfileIntW(section, L"Height", 16, path);
    o->right = GetPrivateProfileIntW(section, L"RightMargin", 0, path);
    o->opacity = GetPrivateProfileIntW(section, L"Opacity", 10, path);
    GetPrivateProfileStringW(section, L"Text", L"", o->text, ARRAYSIZE(o->text), path);
    GetPrivateProfileStringW(section, L"PNG", L"", o->path, ARRAYSIZE(o->path), path);
    return true;
}

/* Write UTF-16LE with a BOM. Replace the old settings only on a complete write. */
static bool save_options(const Options *o) {
    wchar_t path[2048], staging[2100], contents[1400];
    if (!settings_path(path, ARRAYSIZE(path)))
        return false;
    int n = swprintf(contents, ARRAYSIZE(contents),
                     L"\xfeff[Watermark]\r\nMode=%ls\r\nText=%ls\r\nPNG=%ls\r\nHeight=%"
                     L"u\r\nOpacity=%u\r\nRightMargin=%u\r\nOutline=%u\r\n",
                     o->image ? L"PNG" : L"Text", o->text, o->path, o->height, o->opacity, o->right,
                     (unsigned)o->outline);
    if (n <= 0 ||
        swprintf(staging, ARRAYSIZE(staging), L"%ls.%lu.tmp", path, GetCurrentProcessId()) <= 0)
        return false;
    HANDLE h =
        CreateFileW(staging, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD size = n * sizeof(wchar_t), written = 0;
    bool ok = WriteFile(h, contents, size, &written, NULL) && written == size;
    if (!CloseHandle(h))
        ok = false;
    if (ok && MoveFileExW(staging, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    DeleteFileW(staging);
    return false;
}

static BITMAPINFO dib(int width, int height) {
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return info;
}

/* White on white vanishes. Dilate the antialiased glyph coverage to add
 * a dark rim, keeping the maximum combined opacity at the selected value. */
static void outline_text(WMLogo *l) {
    int w = l->width, h = l->height, r = (h + 15) / 16;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t *p = l->rgba + 4 * (y * w + x);
            unsigned a = p[3];
            for (int j = -r; j <= r; j++) {
                if (y + j < 0 || y + j >= h)
                    continue;
                for (int i = -r; i <= r; i++) {
                    if (x + i < 0 || x + i >= w || i * i + j * j > r * r + 1)
                        continue;
                    unsigned edge = l->rgba[4 * ((y + j) * w + x + i) + 3];
                    if (edge > a)
                        a = edge;
                }
            }
            p[0] = a ? (255 * p[3] + a / 2) / a : 0;
            p[1] = a; /* retain the source alpha for subsequent pixels */
        }
    }
    for (int i = 0; i < w * h; i++) {
        uint8_t *p = l->rgba + 4 * i;
        p[3] = p[1];
        p[2] = p[1] = p[0];
    }
}

static const char *draw_text(const Options *o, WMLogo *l) {
    if (!o->text[0])
        return "Enter the text to stamp on the video.";
    int h = l->height;
    /* Supersample with grayscale antialiasing. Never capture subpixel RGB. */
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontW(-4 * (h - 2), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    const char *error = "Cannot draw the watermark text.";
    HGDIOBJ old_font = NULL, old_bitmap = NULL;
    HBITMAP bitmap = NULL;
    if (!dc || !font)
        goto done;
    old_font = SelectObject(dc, font);
    SIZE size;
    int length = wcslen(o->text);
    if (!GetTextExtentPoint32W(dc, o->text, length, &size) || size.cx <= 0 || size.cy <= 0)
        goto done;
    int pad = h / 16 + 1;
    int w = ((size.cx + 3) / 4 + 2 * pad + 3) & ~1;
    if (w > 1024) {
        error = "Use shorter text or a smaller height.";
        goto done;
    }
    int stride = w * 4, rows = (size.cy + 3) & ~3;
    BITMAPINFO info = dib(stride, rows);
    uint32_t *pixels = NULL;
    bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    if (!bitmap || !pixels)
        goto done;
    old_bitmap = SelectObject(dc, bitmap);
    memset(pixels, 0, stride * rows * sizeof(*pixels));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    if (!TextOutW(dc, 4 * pad, 0, o->text, length))
        goto done;
    GdiFlush();
    int top = rows, bottom = -1;
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < stride; ++x)
            if (pixels[y * stride + x] & 255) {
                if (y < top)
                    top = y;
                if (y > bottom)
                    bottom = y;
                break;
            }
    if (bottom < top) {
        error = "The text did not produce visible characters.";
        goto done;
    }
    l->width = w;
    l->rgba = malloc(w * h * 4);
    if (!l->rgba)
        goto done;
    int y0 = (top + bottom + 1 - 4 * h) / 2;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int sum = 0;
            for (int j = 0; j < 4; j++) {
                int row = y0 + 4 * y + j;
                if (row < 0 || row >= rows)
                    continue;
                for (int i = 0; i < 4; i++)
                    sum += pixels[row * stride + 4 * x + i] & 255;
            }
            uint8_t *p = l->rgba + 4 * (y * w + x);
            p[0] = p[1] = p[2] = 255;
            p[3] = (sum + 8) / 16;
        }
    }
    if (o->outline)
        outline_text(l);
    error = NULL;
done:
    if (old_font)
        SelectObject(dc, old_font);
    if (old_bitmap)
        SelectObject(dc, old_bitmap);
    if (bitmap)
        DeleteObject(bitmap);
    if (font)
        DeleteObject(font);
    if (dc)
        DeleteDC(dc);
    return error;
}

static const char *load_png(const Options *o, WMLogo *l) {
    if (!o->path[0])
        return "Choose a PNG file.";
    HRESULT initialized = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE)
        return "Cannot initialize Windows imaging.";
    IWICImagingFactory *factory = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *convert = NULL;
    IWICBitmapScaler *scale = NULL;
    const char *error = "Cannot load the PNG. Check the file and path.";
    GUID format;
    UINT width, height;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory)) ||
        FAILED(IWICImagingFactory_CreateDecoderFromFilename(
            factory, o->path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(IWICBitmapDecoder_GetContainerFormat(decoder, &format)) ||
        !IsEqualGUID(&format, &GUID_ContainerFormatPng) ||
        FAILED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) ||
        FAILED(IWICBitmapFrameDecode_GetSize(frame, &width, &height)))
        goto done;
    if (!height || !width || width > 8192 || height > 8192 || (uint64_t)width * height > 32000000 ||
        (uint64_t)width * l->height > 1024u * height) {
        error = "PNG is too large or too wide at this height.";
        goto done;
    }
    int w = ((width * l->height + height / 2) / height + 1) & ~1;
    l->width = w < 2 ? 2 : w;
    l->rgba = malloc(4 * l->width * l->height);
    if (!l->rgba || FAILED(IWICImagingFactory_CreateFormatConverter(factory, &convert)) ||
        FAILED(IWICFormatConverter_Initialize(
            convert, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(IWICImagingFactory_CreateBitmapScaler(factory, &scale)) ||
        FAILED(IWICBitmapScaler_Initialize(scale, (IWICBitmapSource *)convert, l->width, l->height,
                                           WICBitmapInterpolationModeFant)) ||
        FAILED(IWICBitmapScaler_GetPixelFormat(scale, &format)) ||
        !IsEqualGUID(&format, &GUID_WICPixelFormat32bppPBGRA) ||
        FAILED(IWICBitmapScaler_CopyPixels(scale, NULL, 4 * l->width, 4 * l->width * l->height,
                                           l->rgba)))
        goto done;
    /* WIC's scaler uses premultiplied BGRA. Blend in straight RGBA. */
    for (int i = 0; i < l->width * l->height; i++) {
        uint8_t *p = l->rgba + 4 * i;
        uint8_t blue = p[0];
        p[0] = p[2];
        p[2] = blue;
        if (p[3])
            for (int k = 0; k < 3; k++) {
                unsigned v = (p[k] * 255 + p[3] / 2) / p[3];
                p[k] = v > 255 ? 255 : v;
            }
    }
    error = NULL;
done:
    if (scale)
        IWICBitmapScaler_Release(scale);
    if (convert)
        IWICFormatConverter_Release(convert);
    if (frame)
        IWICBitmapFrameDecode_Release(frame);
    if (decoder)
        IWICBitmapDecoder_Release(decoder);
    if (factory)
        IWICImagingFactory_Release(factory);
    if (SUCCEEDED(initialized))
        CoUninitialize();
    return error;
}

static bool supported_height(unsigned value) {
    for (unsigned i = 0; i < ARRAYSIZE(heights); i++)
        if (heights[i] == value)
            return true;
    return false;
}

static const char *rasterize(const Options *o, WMLogo *l) {
    if (!supported_height(o->height) || !o->opacity || o->opacity > 100)
        return "Choose 1 to 100 percent opacity and a valid height.";
    l->height = o->height;
    l->opacity = o->opacity;
    if (o->right > 2048)
        return "Right margin must be between 0 and 2048 pixels.";
    l->right = (o->right + 1) & ~1;
    const char *error = o->image ? load_png(o, l) : draw_text(o, l);
    if (!error) {
        for (int i = 0; i < l->width * l->height; i++)
            if (l->rgba[4 * i + 3] * o->opacity >= 50)
                return NULL;
        error = "The watermark is completely transparent.";
    }
    free(l->rgba);
    l->rgba = NULL;
    return error;
}

const char *wm_load_logo(WMLogo *l) {
    Options o = {0};
    if (!load_options(&o))
        return "Invalid watermark settings. Open Configure.";
    return rasterize(&o, l);
}

static void preview(const DRAWITEMSTRUCT *item, const WMLogo *l) {
    int w = item->rcItem.right, h = item->rcItem.bottom;
    if (w <= 0 || h <= 0)
        return;
    uint8_t *buf = malloc((size_t)w * h * 4);
    if (!buf)
        return;
    /* Show the same raster on light and dark when it fits. A wide logo gets
     * the whole control and scales down for the preview only. */
    bool pair = l->width + 12 <= w / 2;
    int panel = pair ? w / 2 : w;
    int pw = l->width, ph = l->height;
    if (pw > panel) {
        ph = MulDiv(ph, panel, pw);
        pw = panel;
    }
    if (ph > h) {
        pw = MulDiv(pw, h, ph);
        ph = h;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int bg = pair ? (x < panel ? 30 : 225) : 30 + x * 195 / w;
            uint8_t *dst = buf + 4 * (y * w + x);
            int i = (pair && x >= panel ? x - panel : x) - (panel - pw) / 2;
            int j = y - (h - ph) / 2;
            if (l->rgba && i >= 0 && j >= 0 && i < pw && j < ph) {
                i = i * l->width / pw;
                j = j * l->height / ph;
                const uint8_t *p = l->rgba + 4 * (j * l->width + i);
                int a = p[3] * l->opacity;
                for (int k = 0; k < 3; k++)
                    dst[k] = ((25500 - a) * bg + a * p[2 - k]) / 25500;
            } else
                dst[0] = dst[1] = dst[2] = bg;
            dst[3] = 0;
        }
    }
    BITMAPINFO info = dib(w, h);
    SetDIBitsToDevice(item->hDC, 0, 0, w, h, 0, 0, 0, h, buf, &info, DIB_RGB_COLORS);
    free(buf);
}

static void refresh(HWND dlg, Dialog *d) {
    Options *o = &d->options;
    o->image = IsDlgButtonChecked(dlg, ID_IMAGE) == BST_CHECKED;
    o->outline = IsDlgButtonChecked(dlg, ID_OUTLINE) == BST_CHECKED;
    EnableWindow(GetDlgItem(dlg, ID_PATH), o->image);
    EnableWindow(GetDlgItem(dlg, ID_BROWSE), o->image);
    EnableWindow(GetDlgItem(dlg, ID_CAPTION), !o->image);
    EnableWindow(GetDlgItem(dlg, ID_OUTLINE), !o->image);
    GetDlgItemTextW(dlg, ID_PATH, o->path, ARRAYSIZE(o->path));
    GetDlgItemTextW(dlg, ID_CAPTION, o->text, ARRAYSIZE(o->text));
    o->opacity = GetDlgItemInt(dlg, ID_OPACITY, NULL, FALSE);
    o->right = GetDlgItemInt(dlg, ID_MARGIN, NULL, FALSE);
    unsigned idx = (unsigned)SendDlgItemMessageW(dlg, ID_HEIGHT, CB_GETCURSEL, 0, 0);
    o->height = idx < ARRAYSIZE(heights) ? heights[idx] : 0;
    free(d->preview.rgba);
    d->preview = (WMLogo){0};
    const char *error = rasterize(o, &d->preview);
    EnableWindow(GetDlgItem(dlg, IDOK), !error);
    SetDlgItemTextA(
        dlg, ID_NOTICE,
        error ? error
        : o->height == 16
            ? "16 px keeps file growth low on 720p. The mark appears in saved files only."
            : "Taller marks re-encode full rows across the picture and can substantially increase "
              "file size.");
    InvalidateRect(GetDlgItem(dlg, ID_PREVIEW), NULL, FALSE);
}

static INT_PTR CALLBACK procedure(HWND dlg, UINT msg, WPARAM w, LPARAM l) {
    Dialog *d = (Dialog *)GetWindowLongPtrW(dlg, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        d = (Dialog *)l;
        SetWindowLongPtrW(dlg, DWLP_USER, l);
        Options *o = &d->options;
        SetDlgItemTextW(dlg, ID_CAPTION, o->text);
        SetDlgItemTextW(dlg, ID_PATH, o->path);
        SetDlgItemInt(dlg, ID_OPACITY, o->opacity, FALSE);
        SetDlgItemInt(dlg, ID_MARGIN, o->right, FALSE);
        SendDlgItemMessageW(dlg, ID_MARGIN, EM_SETLIMITTEXT, 4, 0);
        SendDlgItemMessageW(dlg, ID_CAPTION, EM_SETLIMITTEXT, ARRAYSIZE(o->text) - 1, 0);
        SendDlgItemMessageW(dlg, ID_PATH, EM_SETLIMITTEXT, ARRAYSIZE(o->path) - 1, 0);
        SendDlgItemMessageW(dlg, ID_OPACITY, EM_SETLIMITTEXT, 3, 0);
        CheckRadioButton(dlg, ID_TEXT, ID_IMAGE, o->image ? ID_IMAGE : ID_TEXT);
        CheckDlgButton(dlg, ID_OUTLINE, o->outline ? BST_CHECKED : BST_UNCHECKED);
        unsigned selected = 0;
        for (unsigned i = 0; i < ARRAYSIZE(heights); i++) {
            wchar_t label[32];
            swprintf(label, ARRAYSIZE(label), L"%u px", heights[i]);
            SendDlgItemMessageW(dlg, ID_HEIGHT, CB_ADDSTRING, 0, (LPARAM)label);
            if (o->height == heights[i])
                selected = i;
        }
        SendDlgItemMessageW(dlg, ID_HEIGHT, CB_SETCURSEL, selected, 0);
        d->ready = true;
        refresh(dlg, d);
        return TRUE;
    }
    if (!d || !d->ready)
        return FALSE;
    if (msg == WM_DRAWITEM && w == ID_PREVIEW) {
        preview((const DRAWITEMSTRUCT *)l, &d->preview);
        SetWindowLongPtrW(dlg, DWLP_MSGRESULT, TRUE);
        return TRUE;
    }
    if (msg == WM_COMMAND) {
        unsigned id = LOWORD(w), event = HIWORD(w);
        if (id == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        if (id == IDOK) {
            refresh(dlg, d);
            if (d->preview.rgba) {
                if (save_options(&d->options))
                    EndDialog(dlg, IDOK);
                else
                    MessageBoxW(dlg, L"Cannot save watermark.ini in the Avidemux profile.",
                                L"Watermark", MB_ICONERROR);
            }
            return TRUE;
        }
        if (id == ID_BROWSE) {
            wchar_t file[1024] = {0};
            OPENFILENAMEW ofn = {0};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = dlg;
            ofn.lpstrFilter = L"PNG images\0*.png\0\0";
            ofn.lpstrFile = file;
            ofn.nMaxFile = ARRAYSIZE(file);
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameW(&ofn))
                SetDlgItemTextW(dlg, ID_PATH, file);
            return TRUE;
        }
        if (id == ID_TEXT || id == ID_IMAGE || id == ID_OUTLINE || event == EN_CHANGE ||
            (id == ID_HEIGHT && event == CBN_SELCHANGE)) {
            refresh(dlg, d);
            return TRUE;
        }
    }
    return FALSE;
}

bool wm_configure(void) {
    Dialog d = {0};
    if (!load_options(&d.options)) {
        d.options.opacity = 10;
        d.options.height = 16;
    }
    INT_PTR result = DialogBoxParamW((HINSTANCE)&__ImageBase, MAKEINTRESOURCEW(ID_MARK_DIALOG),
                                     GetActiveWindow(), procedure, (LPARAM)&d);
    free(d.preview.rgba);
    return result == IDOK;
}
