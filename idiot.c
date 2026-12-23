/*
 * idiot.c - "You are an idiot!" in native C on the Win32 API.
 *
 * A rewrite of orangegrouptech/YouAreAnIdiot-UnFlash (C#), itself a Flash-free
 * remake of the old prank. The pictures and sounds in assets/ come from there.
 *
 * Closing a bouncing window opens five more.
 */
#define UNICODE
#define _UNICODE
#define COBJMACROS

#include <windows.h>
#include <commctrl.h>
#include <mmsystem.h>
#include <shlwapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wincodec.h>
#include <stdlib.h>
#include <string.h>

#include "resource.h"

#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "winmm")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "ole32")
#pragma comment(lib, "shlwapi")
#pragma comment(lib, "windowscodecs")
#pragma comment(lib, "mfplat")
#pragma comment(lib, "mfreadwrite")
#pragma comment(lib, "mfuuid")
#pragma comment(linker, "\"/manifestdependency:type='win32' " \
    "name='Microsoft.Windows.Common-Controls' version='6.0.0.0' " \
    "processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

#define MAX_FRAMES 8
#define SPAWN      5

enum { ID_NO = 10, ID_DUNNO, ID_YES };
enum { TIMER_ID = 1 };

typedef struct {
    HBITMAP frame[MAX_FRAMES];
    DWORD   delay[MAX_FRAMES];      /* milliseconds */
    DWORD   total;
    int     count, w, h;
} Picture;

typedef struct {
    BYTE        *pcm;
    DWORD        len;
    WAVEFORMATEX fmt;
    HWAVEOUT     out;               /* non-NULL while playing */
    WAVEHDR      hdr;
} Sound;

typedef struct {
    int   x, y, dx, dy;
    int   frame;
    DWORD born;
} Idiot;

static HINSTANCE g_inst;
static int       g_dpi = 96;
static HWND      g_owner;           /* hidden; keeps the question off the taskbar */
static HWND      g_question;
static HFONT     g_bigFont, g_buttonFont;
static int       g_idiots;
static int       g_colour = -1;
static Picture   g_still, g_anim;
static Sound     g_short, g_long;

/* All layout numbers are the original's, which were drawn at 144 DPI. */
static int px(int v) { return MulDiv(v, g_dpi, 144); }

static const void *resource(int id, DWORD *size)
{
    HRSRC r = FindResourceW(g_inst, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return NULL;
    *size = SizeofResource(g_inst, r);
    return LockResource(LoadResource(g_inst, r));
}

/* ---- pictures (Windows Imaging Component) ------------------------------ */

static UINT metadata(IWICBitmapFrameDecode *frame, const wchar_t *name)
{
    IWICMetadataQueryReader *reader = NULL;
    PROPVARIANT v;
    UINT value = 0;

    if (FAILED(IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &reader)))
        return 0;
    PropVariantInit(&v);
    if (SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(reader, name, &v))) {
        if (v.vt == VT_UI2) value = v.uiVal;
        else if (v.vt == VT_UI1) value = v.bVal;
        PropVariantClear(&v);
    }
    IWICMetadataQueryReader_Release(reader);
    return value;
}

/* Scale a 32-bit BGRA canvas into a new top-down bitmap. */
static HBITMAP scaled(IWICImagingFactory *wic, BYTE *canvas, UINT cw, UINT ch,
                      int w, int h)
{
    IWICBitmap *source = NULL;
    IWICBitmapScaler *scaler = NULL;
    BITMAPINFO bi = {0};
    HBITMAP bitmap = NULL;
    void *bits = NULL;

    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;

    if (SUCCEEDED(IWICImagingFactory_CreateBitmapFromMemory(wic, cw, ch,
            &GUID_WICPixelFormat32bppBGRA, cw * 4, cw * ch * 4, canvas, &source)) &&
        SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(wic, &scaler)) &&
        SUCCEEDED(IWICBitmapScaler_Initialize(scaler, (IWICBitmapSource *)source,
            (UINT)w, (UINT)h, WICBitmapInterpolationModeFant))) {
        bitmap = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (bitmap && FAILED(IWICBitmapScaler_CopyPixels(scaler, NULL, (UINT)w * 4,
                (UINT)w * (UINT)h * 4, bits))) {
            DeleteObject(bitmap);
            bitmap = NULL;
        }
    }
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (source) IWICBitmap_Release(source);
    return bitmap;
}

/* Decode every frame of a PNG or GIF, composited over white and pre-scaled. */
static BOOL loadPicture(IWICImagingFactory *wic, int id, Picture *p, int w, int h)
{
    DWORD size = 0;
    const void *data = resource(id, &size);
    IStream *stream;
    IWICBitmapDecoder *decoder = NULL;
    BYTE *canvas = NULL;
    UINT frames = 0, cw = 0, ch = 0, i;

    if (!data || !(stream = SHCreateMemStream(data, size))) return FALSE;
    p->w = w;
    p->h = h;
    if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(wic, stream, NULL,
            WICDecodeMetadataCacheOnDemand, &decoder)))
        IWICBitmapDecoder_GetFrameCount(decoder, &frames);

    for (i = 0; i < frames && i < MAX_FRAMES; i++) {
        IWICBitmapFrameDecode *frame = NULL;
        IWICFormatConverter *conv = NULL;
        BYTE *pixels = NULL;
        UINT fw = 0, fh = 0, left, top, x, y;

        if (FAILED(IWICBitmapDecoder_GetFrame(decoder, i, &frame))) break;
        IWICBitmapFrameDecode_GetSize(frame, &fw, &fh);
        left = metadata(frame, L"/imgdesc/Left");
        top = metadata(frame, L"/imgdesc/Top");

        if (!canvas) {
            cw = fw;
            ch = fh;
            canvas = malloc((size_t)cw * ch * 4);
            if (canvas) memset(canvas, 0xFF, (size_t)cw * ch * 4);
        }
        pixels = malloc((size_t)fw * fh * 4);

        if (canvas && pixels &&
            SUCCEEDED(IWICImagingFactory_CreateFormatConverter(wic, &conv)) &&
            SUCCEEDED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame,
                &GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0.0,
                WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(IWICFormatConverter_CopyPixels(conv, NULL, fw * 4,
                fw * fh * 4, pixels))) {
            for (y = 0; y < fh && y + top < ch; y++) {
                for (x = 0; x < fw && x + left < cw; x++) {
                    const BYTE *s = pixels + ((size_t)y * fw + x) * 4;
                    BYTE *d = canvas + ((size_t)(y + top) * cw + x + left) * 4;
                    UINT a = s[3], c;
                    for (c = 0; c < 3; c++)
                        d[c] = (BYTE)((s[c] * a + d[c] * (255 - a)) / 255);
                }
            }
            p->frame[p->count] = scaled(wic, canvas, cw, ch, w, h);
            p->delay[p->count] = metadata(frame, L"/grctlext/Delay") * 10;
            if (!p->delay[p->count]) p->delay[p->count] = 100;
            p->total += p->delay[p->count];
            if (p->frame[p->count]) p->count++;

            /* GIF disposal 2: clear this frame's area before the next one. */
            if (metadata(frame, L"/grctlext/Disposal") == 2)
                for (y = top; y < top + fh && y < ch; y++)
                    if (left < cw)
                        memset(canvas + ((size_t)y * cw + left) * 4, 0xFF,
                               (size_t)(fw < cw - left ? fw : cw - left) * 4);
        }
        free(pixels);
        if (conv) IWICFormatConverter_Release(conv);
        IWICBitmapFrameDecode_Release(frame);
    }

    free(canvas);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    IStream_Release(stream);
    return p->count > 0;
}

static int currentFrame(const Picture *p, DWORD born)
{
    DWORD t = (GetTickCount() - born) % p->total;
    int i;
    for (i = 0; i < p->count - 1; i++) {
        if (t < p->delay[i]) break;
        t -= p->delay[i];
    }
    return i;
}

static void drawBitmap(HDC dc, HBITMAP bitmap, int x, int y, int w, int h)
{
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(mem, bitmap);
    BitBlt(dc, x, y, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
}

/* ---- sound (Media Foundation decodes the MP3, waveOut plays it) -------- */

static BOOL decodeMp3(int id, Sound *s)
{
    DWORD size = 0, capacity = 0;
    const void *data = resource(id, &size);
    IStream *stream = NULL;
    IMFByteStream *bytes = NULL;
    IMFSourceReader *reader = NULL;
    IMFMediaType *want = NULL, *got = NULL;
    WAVEFORMATEX *fmt = NULL;
    UINT32 fmtSize = 0;
    const DWORD audio = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;

    if (!data || !(stream = SHCreateMemStream(data, size))) return FALSE;

    if (SUCCEEDED(MFCreateMFByteStreamOnStream(stream, &bytes)) &&
        SUCCEEDED(MFCreateSourceReaderFromByteStream(bytes, NULL, &reader)) &&
        SUCCEEDED(MFCreateMediaType(&want)) &&
        SUCCEEDED(IMFMediaType_SetGUID(want, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio)) &&
        SUCCEEDED(IMFMediaType_SetGUID(want, &MF_MT_SUBTYPE, &MFAudioFormat_PCM)) &&
        SUCCEEDED(IMFSourceReader_SetCurrentMediaType(reader, audio, NULL, want)) &&
        SUCCEEDED(IMFSourceReader_GetCurrentMediaType(reader, audio, &got)) &&
        SUCCEEDED(MFCreateWaveFormatExFromMFMediaType(got, &fmt, &fmtSize, 0))) {
        s->fmt = *fmt;
        s->fmt.cbSize = 0;
        CoTaskMemFree(fmt);

        for (;;) {
            IMFSample *sample = NULL;
            IMFMediaBuffer *buffer = NULL;
            DWORD flags = 0, len = 0;
            BYTE *p = NULL;

            if (FAILED(IMFSourceReader_ReadSample(reader, audio, 0, NULL, &flags,
                    NULL, &sample)))
                break;
            if (sample &&
                SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buffer)) &&
                SUCCEEDED(IMFMediaBuffer_Lock(buffer, &p, NULL, &len))) {
                if (s->len + len > capacity) {
                    DWORD bigger = (s->len + len) * 2;
                    BYTE *grown = realloc(s->pcm, bigger);
                    if (grown) {
                        s->pcm = grown;
                        capacity = bigger;
                    }
                }
                if (s->len + len <= capacity) {
                    memcpy(s->pcm + s->len, p, len);
                    s->len += len;
                }
                IMFMediaBuffer_Unlock(buffer);
            }
            if (buffer) IMFMediaBuffer_Release(buffer);
            if (sample) IMFSample_Release(sample);
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        }
    }

    if (got) IMFMediaType_Release(got);
    if (want) IMFMediaType_Release(want);
    if (reader) IMFSourceReader_Release(reader);
    if (bytes) IMFByteStream_Release(bytes);
    IStream_Release(stream);
    return s->len > 0;
}

static void play(Sound *s, DWORD loops)
{
    if (!s->len || s->out) return;
    if (waveOutOpen(&s->out, WAVE_MAPPER, &s->fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        s->out = NULL;              /* no audio device: stay silent */
        return;
    }
    memset(&s->hdr, 0, sizeof s->hdr);
    s->hdr.lpData = (LPSTR)s->pcm;
    s->hdr.dwBufferLength = s->len;
    waveOutPrepareHeader(s->out, &s->hdr, sizeof s->hdr);
    if (loops) {
        s->hdr.dwFlags |= WHDR_BEGINLOOP | WHDR_ENDLOOP;
        s->hdr.dwLoops = loops;
    }
    waveOutWrite(s->out, &s->hdr, sizeof s->hdr);
}

static void stop(Sound *s)
{
    if (!s->out) return;
    waveOutReset(s->out);
    waveOutUnprepareHeader(s->out, &s->hdr, sizeof s->hdr);
    waveOutClose(s->out);
    s->out = NULL;
}

/* Swap the short jingle for the long song, on repeat. */
static void startSong(void)
{
    stop(&g_short);
    play(&g_long, 0xFFFFFFFF);
}

/* ---- the bouncing windows ---------------------------------------------- */

static int speed(int mult) { return (1 + rand() % 35) * mult; }

/* As in the original: move by the old velocity, pick a new one at the edges. */
static void step(Idiot *s, int w, int h)
{
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int mult = screenH >= 1440 ? 2 : 1;
    int dx = s->dx, dy = s->dy;

    if (s->x >= screenW - w) {
        s->dx = -speed(mult);
        if (s->dy) s->dy = s->dy < 0 ? -speed(mult) : speed(mult);
    }
    if (s->y >= screenH - h) {
        s->dy = -speed(mult);
        if (s->dx) s->dx = s->dx < 0 ? -speed(mult) : speed(mult);
    }
    if (s->x <= 0) {
        s->dx = speed(mult);
        if (s->dy) s->dy = s->dy < 0 ? -speed(mult) : speed(mult);
    }
    if (s->y <= 0)
        s->dy = speed(mult);

    s->x += dx;
    s->y += dy;
}

static void spawnIdiot(void)
{
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT r = { 0, 0, 0, 0 };
    Idiot *s = calloc(1, sizeof *s);
    HWND h;

    if (!s) return;
    r.right = px(426);
    r.bottom = px(310);
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_TOPMOST);
    h = CreateWindowExW(WS_EX_TOPMOST, L"Idiot", L"", style,
                        CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                        NULL, NULL, g_inst, NULL);
    if (!h) {
        free(s);
        return;
    }
    s->born = GetTickCount();
    SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)s);
    g_idiots++;
    SetTimer(h, TIMER_ID, 1, NULL);
    ShowWindow(h, SW_SHOW);
}

static void spawnIdiots(void)
{
    int i;
    for (i = 0; i < SPAWN; i++)
        spawnIdiot();
}

static LRESULT CALLBACK idiotProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    Idiot *s = (Idiot *)GetWindowLongPtrW(h, GWLP_USERDATA);

    if (!s) return DefWindowProcW(h, msg, wp, lp);

    switch (msg) {
    case WM_TIMER: {
        RECT r;
        int frame;
        GetWindowRect(h, &r);
        step(s, r.right - r.left, r.bottom - r.top);
        SetWindowPos(h, NULL, s->x, s->y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        frame = currentFrame(&g_anim, s->born);
        if (frame != s->frame) {
            s->frame = frame;
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        drawBitmap(dc, g_anim.frame[s->frame], px(-2), px(-5), g_anim.w, g_anim.h);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        drawBitmap((HDC)wp, g_anim.frame[s->frame], px(-2), px(-5), g_anim.w, g_anim.h);
        return 0;
    case WM_CLOSE:
        spawnIdiots();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        KillTimer(h, TIMER_ID);
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        free(s);
        if (--g_idiots == 0) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* ---- the question ------------------------------------------------------ */

static void paintQuestion(HDC dc)
{
    static const COLORREF colours[] = {
        RGB(255, 255, 240), RGB(255, 182, 193), RGB(135, 206, 250),
        RGB(0, 255, 0),     RGB(147, 112, 219), RGB(0, 250, 154),
        RGB(255, 192, 203), RGB(255, 0, 0),     RGB(255, 250, 250)
    };
    RECT label = { 0, 0, 0, 0 };
    HGDIOBJ old;

    label.top = px(786);
    label.right = px(928);
    label.bottom = px(834);

    drawBitmap(dc, g_still.frame[0], 0, 0, g_still.w, g_still.h);
    FillRect(dc, &label, (HBRUSH)GetStockObject(WHITE_BRUSH));
    old = SelectObject(dc, g_bigFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, g_colour < 0 ? RGB(0, 0, 0) : colours[g_colour % ARRAYSIZE(colours)]);
    DrawTextW(dc, L"Are You An Idiot ?", -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old);
}

/* Resting the mouse on any answer starts the song. */
static LRESULT CALLBACK buttonProc(HWND h, UINT msg, WPARAM wp, LPARAM lp,
                                   UINT_PTR id, DWORD_PTR data)
{
    (void)id;
    (void)data;
    if (msg == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT track = { sizeof track, TME_HOVER, 0, HOVER_DEFAULT };
        track.hwndTrack = h;
        TrackMouseEvent(&track);
    } else if (msg == WM_MOUSEHOVER) {
        startSong();
    }
    return DefSubclassProc(h, msg, wp, lp);
}

static LRESULT CALLBACK questionProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_TIMER: {
        RECT label = { 0, 0, 0, 0 };
        label.top = px(786);
        label.right = px(928);
        label.bottom = px(834);
        g_colour = (g_colour + 1) % 9;
        InvalidateRect(h, &label, FALSE);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paintQuestion(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        paintQuestion((HDC)wp);
        return 0;
    case WM_COMMAND:
        if (HIWORD(wp) != BN_CLICKED || LOWORD(wp) < ID_NO || LOWORD(wp) > ID_YES)
            break;
        if (LOWORD(wp) == ID_YES)
            MessageBoxW(h, L"Are you sure?", L"YouAreAnIdiot", MB_YESNO);
        else
            MessageBoxW(h, L"Oh... I think you are an idiot. XD", L"YouAreAnIdiot", MB_OK);
        SendMessageW(h, WM_CLOSE, 0, 0);    /* the answer never mattered */
        return 0;
    case WM_CLOSE:
        startSong();
        KillTimer(h, TIMER_ID);
        spawnIdiots();
        ShowWindow(h, SW_HIDE);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* Hidden window: parent of the question, kept off the taskbar. */
static LRESULT CALLBACK ownerProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CLOSE) return 0;
    return DefWindowProcW(h, msg, wp, lp);
}

/* ---- start-up ---------------------------------------------------------- */

static void registerClass(const wchar_t *name, WNDPROC proc)
{
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = proc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_WINDOW));
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = name;
    RegisterClassExW(&wc);
}

static HFONT verdana(int points)
{
    return CreateFontW(-MulDiv(points, g_dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Verdana");
}

static void createQuestion(void)
{
    static const struct { const wchar_t *text; int id, x, w; } answers[] = {
        { L"No, I'm not.",    ID_NO,    28,  262 },
        { L"I don't know =[", ID_DUNNO, 298, 354 },
        { L"Yes, I am.",      ID_YES,   660, 244 },
    };
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT r = { 0, 0, 0, 0 };
    int w, h, i;

    r.right = px(928);
    r.bottom = px(929);
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_TOPMOST);
    w = r.right - r.left;
    h = r.bottom - r.top;
    g_question = CreateWindowExW(WS_EX_TOPMOST, L"Question", L"Are You An Idiot?", style,
                                 (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                                 (GetSystemMetrics(SM_CYSCREEN) - h) / 2,
                                 w, h, g_owner, NULL, g_inst, NULL);

    for (i = 0; i < (int)ARRAYSIZE(answers); i++) {
        HWND b = CreateWindowExW(0, L"BUTTON", answers[i].text,
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                 px(answers[i].x), px(860), px(answers[i].w), px(57),
                                 g_question, (HMENU)(INT_PTR)answers[i].id, g_inst, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)g_buttonFont, TRUE);
        SetWindowSubclass(b, buttonProc, 0, 0);
    }
    SetTimer(g_question, TIMER_ID, 55, NULL);
}

static BOOL setup(void)
{
    IWICImagingFactory *wic = NULL;
    HDC screen;
    BOOL ok;

    SetProcessDPIAware();
    screen = GetDC(NULL);
    g_dpi = GetDeviceCaps(screen, LOGPIXELSY);
    ReleaseDC(NULL, screen);
    srand(GetTickCount());
    InitCommonControls();

    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED)) ||
        FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE)) ||
        FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&wic)))
        return FALSE;

    ok = loadPicture(wic, IDR_QUESTION_PNG, &g_still, px(928), px(711)) &&
         loadPicture(wic, IDR_IDIOT_GIF, &g_anim, px(431), px(318));
    IWICImagingFactory_Release(wic);
    if (!ok) return FALSE;

    /* A machine that cannot decode MP3 still gets the windows. */
    decodeMp3(IDR_SHORT_MP3, &g_short);
    decodeMp3(IDR_LONG_MP3, &g_long);

    g_bigFont = verdana(20);
    g_buttonFont = verdana(12);
    registerClass(L"Owner", ownerProc);
    registerClass(L"Question", questionProc);
    registerClass(L"Idiot", idiotProc);

    g_owner = CreateWindowExW(0, L"Owner", L"", WS_POPUP, 0, 0, 0, 0,
                              NULL, NULL, g_inst, NULL);
    if (!g_owner) return FALSE;
    createQuestion();
    return g_question != NULL;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    MSG msg;

    (void)prev;
    (void)cmd;
    (void)show;
    g_inst = inst;
    if (!setup()) {
        MessageBoxW(NULL, L"Could not start.", L"YouAreAnIdiot", MB_ICONERROR);
        return 1;
    }
    ShowWindow(g_question, SW_SHOW);
    play(&g_short, 0);

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
