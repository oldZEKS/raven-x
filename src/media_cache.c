#include "media_cache.h"

#ifdef _WIN32
static bool make_rounded_photo_png(const char *src_path, const char *dst_png);
#else
static bool make_rounded_photo_png(const char *src_path, const char *dst_png) { (void)src_path; (void)dst_png; return false; }
#endif

#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint64_t fnv1a_64(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ULL; }
    return h;
}

static const char *guess_ext(const char *url) {
    if (strstr(url, ".mp4")) return "mp4";
    if (strstr(url, ".png")) return "png";
    if (strstr(url, ".gif")) return "gif";
    return "jpg";
}

#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <wincodec.h>

/* Minimal self-contained uncompressed RGBA PNG writer (zero external libs) */
static uint32_t crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc ^= buf[i];
        for (int b = 0; b < 8; ++b) crc = (crc >> 1) ^ (0xEDB88320U & (-(int)(crc & 1)));
    }
    return ~crc;
}

static void write_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v);
}

static void write_png_chunk(FILE *fp, const char type[4], const uint8_t *data, uint32_t len) {
    uint8_t hdr[8];
    write_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    fwrite(hdr, 1, 8, fp);
    if (len) fwrite(data, 1, len, fp);
    uint32_t c = crc32_update(0, (const uint8_t *)type, 4);
    if (len) c = crc32_update(c, data, len);
    uint8_t cb[4];
    write_be32(cb, c);
    fwrite(cb, 1, 4, fp);
}

static bool write_rgba_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    static const uint8_t SIG[8] = {137,80,78,71,13,10,26,10};
    fwrite(SIG, 1, 8, fp);

    uint8_t ihdr[13];
    write_be32(ihdr, w); write_be32(ihdr + 4, h);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    write_png_chunk(fp, "IHDR", ihdr, 13);

    /* Uncompressed zlib stream (stored blocks <= 65535 bytes) */
    size_t raw_len = (size_t)h * (1 + (size_t)w * 4);
    uint8_t *raw = (uint8_t *)malloc(raw_len);
    if (!raw) { fclose(fp); return false; }
    for (uint32_t y = 0; y < h; ++y) {
        raw[y * (1 + w * 4)] = 0; /* filter: None */
        memcpy(raw + y * (1 + w * 4) + 1, rgba + (size_t)y * w * 4, (size_t)w * 4);
    }

    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < raw_len; ++i) {
        s1 = (s1 + raw[i]) % 65521;
        s2 = (s2 + s1) % 65521;
    }
    uint32_t adler = (s2 << 16) | s1;

    size_t max_blocks = (raw_len / 65535) + 1;
    uint8_t *zbuf = (uint8_t *)malloc(2 + raw_len + max_blocks * 5 + 4);
    if (!zbuf) { free(raw); fclose(fp); return false; }

    size_t zp = 0;
    zbuf[zp++] = 0x78; zbuf[zp++] = 0x01;
    size_t off = 0;
    while (off < raw_len) {
        size_t chunk = raw_len - off;
        if (chunk > 65535) chunk = 65535;
        uint8_t bfinal = (off + chunk >= raw_len) ? 1 : 0;
        zbuf[zp++] = bfinal;
        zbuf[zp++] = (uint8_t)(chunk & 0xFF);
        zbuf[zp++] = (uint8_t)((chunk >> 8) & 0xFF);
        uint16_t nlen = (uint16_t)(~chunk);
        zbuf[zp++] = (uint8_t)(nlen & 0xFF);
        zbuf[zp++] = (uint8_t)((nlen >> 8) & 0xFF);
        memcpy(zbuf + zp, raw + off, chunk);
        zp += chunk;
        off += chunk;
    }
    write_be32(zbuf + zp, adler);
    zp += 4;

    write_png_chunk(fp, "IDAT", zbuf, (uint32_t)zp);
    write_png_chunk(fp, "IEND", NULL, 0);
    free(zbuf);
    free(raw);
    fclose(fp);
    return true;
}

/* Decodes downloaded avatar via Windows WIC, scales to 40x40, applies anti-aliased circle mask */
static bool make_circular_avatar_png(const char *src_path, const char *dst_png, UINT S) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool did_init = SUCCEEDED(hr);

    IWICImagingFactory *factory = NULL;
    hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IWICImagingFactory, (void **)&factory);
    if (FAILED(hr) || !factory) { if (did_init) CoUninitialize(); return false; }

    wchar_t wsrc[512] = {0};
    MultiByteToWideChar(CP_UTF8, 0, src_path, -1, wsrc, 511);

    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *conv = NULL;
    bool ok = false;

    if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(factory, wsrc, NULL, GENERIC_READ,
                                                               WICDecodeMetadataCacheOnLoad, &decoder)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) &&
        SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(factory, &scaler)) &&
        SUCCEEDED(IWICBitmapScaler_Initialize(scaler, (IWICBitmapSource *)frame, S, S, WICBitmapInterpolationModeFant)) &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory, &conv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)scaler,
                                                 &GUID_WICPixelFormat32bppRGBA,
                                                 WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) {
        uint8_t *pixels = (uint8_t *)malloc((size_t)S * S * 4);
        if (pixels && SUCCEEDED(IWICFormatConverter_CopyPixels(conv, NULL, S * 4, S * S * 4, pixels))) {
            const float cx = (S - 1) * 0.5f;
            const float cy = (S - 1) * 0.5f;
            const float r  = S * 0.5f - 0.5f;
            for (UINT y = 0; y < S; ++y) {
                for (UINT x = 0; x < S; ++x) {
                    float dx = (float)x - cx;
                    float dy = (float)y - cy;
                    float d = sqrtf(dx * dx + dy * dy);
                    uint8_t *px = pixels + (y * S + x) * 4;
                    if (d >= r + 0.5f) {
                        px[3] = 0;
                    } else if (d > r - 0.5f) {
                        float a = (r + 0.5f) - d;
                        px[3] = (uint8_t)((float)px[3] * a);
                    }
                }
            }
            ok = write_rgba_png(dst_png, pixels, S, S);
        }
        free(pixels);
    }

    if (conv)    IWICFormatConverter_Release(conv);
    if (scaler)  IWICBitmapScaler_Release(scaler);
    if (frame)   IWICBitmapFrameDecode_Release(frame);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    IWICImagingFactory_Release(factory);
    if (did_init) CoUninitialize();
    return ok;
}
#else
static bool make_circular_avatar_png(const char *s, const char *d, unsigned S) { (void)s;(void)d;(void)S; return false; }
#endif

bool x_media_cache_resolve(XStore *store, XHttpClient *http, const char *media_dir,
                           const char *url, int avatar_px,
                           char *out_local_path, size_t out_sz) {
    if (!store || !media_dir || !url || !url[0] || !out_local_path) return false;

    char cache_key[540];
    if (avatar_px > 0) snprintf(cache_key, sizeof(cache_key), "circ%d:%s", avatar_px, url);
    else               snprintf(cache_key, sizeof(cache_key), "%s", url);

    if (x_store_media_lookup(store, cache_key, out_local_path, out_sz)) {
        FILE *probe = fopen(out_local_path, "rb");
        if (probe) { fclose(probe); return true; }
    }
    if (!http) return false;

    uint64_t h = fnv1a_64(url);
    char raw_path[512];
#ifdef _WIN32
    snprintf(raw_path, sizeof(raw_path), "%s\\%016llx.%s", media_dir, (unsigned long long)h, guess_ext(url));
    if (avatar_px > 0)
        snprintf(out_local_path, out_sz, "%s\\%016llx_c%d.png", media_dir, (unsigned long long)h, avatar_px);
    else
        snprintf(out_local_path, out_sz, "%s\\%016llx.%s", media_dir, (unsigned long long)h, guess_ext(url));
#else
    snprintf(raw_path, sizeof(raw_path), "%s/%016llx.%s", media_dir, (unsigned long long)h, guess_ext(url));
    if (avatar_px > 0)
        snprintf(out_local_path, out_sz, "%s/%016llx_c%d.png", media_dir, (unsigned long long)h, avatar_px);
    else
        snprintf(out_local_path, out_sz, "%s/%016llx.%s", media_dir, (unsigned long long)h, guess_ext(url));
#endif

    bool have_raw = false;
    {
        FILE *chk = fopen(raw_path, "rb");
        if (chk) { fseek(chk, 0, SEEK_END); have_raw = (ftell(chk) > 0); fclose(chk); }
    }
    if (!have_raw && !x_http_download_file(http, url, raw_path)) return false;

    if (avatar_px > 0) {
        if (!make_circular_avatar_png(raw_path, out_local_path, (unsigned)avatar_px)) {
            snprintf(out_local_path, out_sz, "%s", raw_path);
        }
    } else {
        snprintf(out_local_path, out_sz, "%s", raw_path);
    }

    long fsize = 0;
    FILE *fp = fopen(out_local_path, "rb");
    if (fp) { fseek(fp, 0, SEEK_END); fsize = ftell(fp); fclose(fp); }
    x_store_media_touch(store, cache_key, out_local_path, (int64_t)fsize);
    return true;
}


#ifdef _WIN32
static void box_blur_rgba(uint8_t *img, uint32_t w, uint32_t h, int passes) {
    uint8_t *tmp = (uint8_t *)malloc((size_t)w * h * 4);
    if (!tmp) return;
    for (int p = 0; p < passes; ++p) {
        /* Horizontal 5-tap */
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t r = 0, g = 0, b = 0;
                for (int dx = -2; dx <= 2; ++dx) {
                    int sx = (int)x + dx;
                    if (sx < 0) sx = 0;
                    if (sx >= (int)w) sx = (int)w - 1;
                    const uint8_t *s = img + ((size_t)y * w + (size_t)sx) * 4;
                    r += s[0]; g += s[1]; b += s[2];
                }
                uint8_t *d = tmp + ((size_t)y * w + x) * 4;
                d[0] = (uint8_t)(r / 5); d[1] = (uint8_t)(g / 5); d[2] = (uint8_t)(b / 5); d[3] = 255;
            }
        }
        /* Vertical 5-tap */
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t r = 0, g = 0, b = 0;
                for (int dy = -2; dy <= 2; ++dy) {
                    int sy = (int)y + dy;
                    if (sy < 0) sy = 0;
                    if (sy >= (int)h) sy = (int)h - 1;
                    const uint8_t *s = tmp + ((size_t)sy * w + x) * 4;
                    r += s[0]; g += s[1]; b += s[2];
                }
                uint8_t *d = img + ((size_t)y * w + x) * 4;
                d[0] = (uint8_t)(r / 5); d[1] = (uint8_t)(g / 5); d[2] = (uint8_t)(b / 5); d[3] = 255;
            }
        }
    }
    free(tmp);
}


#ifdef _WIN32
static void apply_rounded_corners_rgba(uint8_t *px, uint32_t w, uint32_t h, float radius) {
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            float dx = 0.0f, dy = 0.0f;
            if ((float)x < radius) dx = radius - (float)x;
            else if ((float)x > (float)(w - 1) - radius) dx = (float)x - ((float)(w - 1) - radius);
            if ((float)y < radius) dy = radius - (float)y;
            else if ((float)y > (float)(h - 1) - radius) dy = (float)y - ((float)(h - 1) - radius);
            if (dx > 0.0f && dy > 0.0f) {
                float d = sqrtf(dx * dx + dy * dy);
                uint8_t *p = px + ((size_t)y * w + x) * 4;
                if (d >= radius + 0.5f) p[3] = 0;
                else if (d > radius - 0.5f) p[3] = (uint8_t)((float)p[3] * (radius + 0.5f - d));
            }
        }
    }
}

static bool make_rounded_photo_png(const char *src_path, const char *dst_png) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool did_init = SUCCEEDED(hr);
    IWICImagingFactory *factory = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory)) || !factory) {
        if (did_init) CoUninitialize();
        return false;
    }

    wchar_t wsrc[512] = {0};
    MultiByteToWideChar(CP_UTF8, 0, src_path, -1, wsrc, 511);

    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *frm = NULL;
    IWICBitmapScaler *scl = NULL;
    IWICFormatConverter *cnv = NULL;
    bool ok = false;

    if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(factory, wsrc, NULL, GENERIC_READ,
                                                               WICDecodeMetadataCacheOnLoad, &dec)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &frm))) {
        UINT ow = 0, oh = 0;
        IWICBitmapFrameDecode_GetSize(frm, &ow, &oh);
        if (ow > 0 && oh > 0) {
            UINT tw = ow > 350 ? 350 : ow;
            UINT th = (UINT)((double)oh * (double)tw / (double)ow);
            if (th > 420) { th = 420; tw = (UINT)((double)ow * (double)th / (double)oh); }
            if (tw < 32) tw = 32;
            if (th < 32) th = 32;

            uint8_t *pixels = (uint8_t *)malloc((size_t)tw * th * 4);
            if (pixels &&
                SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(factory, &scl)) &&
                SUCCEEDED(IWICBitmapScaler_Initialize(scl, (IWICBitmapSource *)frm, tw, th, WICBitmapInterpolationModeFant)) &&
                SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory, &cnv)) &&
                SUCCEEDED(IWICFormatConverter_Initialize(cnv, (IWICBitmapSource *)scl,
                                                         &GUID_WICPixelFormat32bppRGBA,
                                                         WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom)) &&
                SUCCEEDED(IWICFormatConverter_CopyPixels(cnv, NULL, tw * 4, tw * th * 4, pixels))) {
                apply_rounded_corners_rgba(pixels, tw, th, 12.0f);
                ok = write_rgba_png(dst_png, pixels, tw, th);
            }
            free(pixels);
        }
    }

    if (cnv) IWICFormatConverter_Release(cnv);
    if (scl) IWICBitmapScaler_Release(scl);
    if (frm) IWICBitmapFrameDecode_Release(frm);
    if (dec) IWICBitmapDecoder_Release(dec);
    IWICImagingFactory_Release(factory);
    if (did_init) CoUninitialize();
    return ok;
}
#else
static void apply_rounded_corners_rgba(uint8_t *px, uint32_t w, uint32_t h, float r) { (void)px;(void)w;(void)h;(void)r; }
static bool make_rounded_photo_png(const char *s, const char *d) { (void)s;(void)d; return false; }
#endif

static bool make_blurred_preview_png(const char *src_path, const char *dst_png) {
    const UINT W = 170, H = 95;
    uint8_t *pixels = (uint8_t *)malloc((size_t)W * H * 4);
    if (!pixels) return false;

    bool decoded = false;
    if (src_path && src_path[0]) {
        HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
        bool did_init = SUCCEEDED(hr);
        IWICImagingFactory *factory = NULL;
        if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                       &IID_IWICImagingFactory, (void **)&factory)) && factory) {
            wchar_t wsrc[512] = {0};
            MultiByteToWideChar(CP_UTF8, 0, src_path, -1, wsrc, 511);
            IWICBitmapDecoder *dec = NULL;
            IWICBitmapFrameDecode *frm = NULL;
            IWICBitmapScaler *scl = NULL;
            IWICFormatConverter *cnv = NULL;
            if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(factory, wsrc, NULL, GENERIC_READ,
                                                                       WICDecodeMetadataCacheOnLoad, &dec)) &&
                SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &frm)) &&
                SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(factory, &scl)) &&
                SUCCEEDED(IWICBitmapScaler_Initialize(scl, (IWICBitmapSource *)frm, W, H, WICBitmapInterpolationModeLinear)) &&
                SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory, &cnv)) &&
                SUCCEEDED(IWICFormatConverter_Initialize(cnv, (IWICBitmapSource *)scl,
                                                         &GUID_WICPixelFormat32bppRGBA,
                                                         WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom)) &&
                SUCCEEDED(IWICFormatConverter_CopyPixels(cnv, NULL, W * 4, W * H * 4, pixels))) {
                decoded = true;
            }
            if (cnv) IWICFormatConverter_Release(cnv);
            if (scl) IWICBitmapScaler_Release(scl);
            if (frm) IWICBitmapFrameDecode_Release(frm);
            if (dec) IWICBitmapDecoder_Release(dec);
            IWICImagingFactory_Release(factory);
        }
        if (did_init) CoUninitialize();
    }

    if (!decoded) {
        /* Frosted dark slate gradient for videos without downloading the MP4 */
        for (UINT y = 0; y < H; ++y) {
            for (UINT x = 0; x < W; ++x) {
                uint8_t *p = pixels + ((size_t)y * W + x) * 4;
                p[0] = (uint8_t)(20 + (x * 16) / W);
                p[1] = (uint8_t)(26 + (y * 18) / H);
                p[2] = (uint8_t)(34 + (x * 20) / W);
                p[3] = 255;
            }
        }
    } else {
        /* Heavy blur + slight dark scrim so centered "Load image" button pops */
        box_blur_rgba(pixels, W, H, 4);
        for (size_t i = 0; i < (size_t)W * H; ++i) {
            pixels[i * 4 + 0] = (uint8_t)(pixels[i * 4 + 0] * 0.72f);
            pixels[i * 4 + 1] = (uint8_t)(pixels[i * 4 + 1] * 0.72f);
            pixels[i * 4 + 2] = (uint8_t)(pixels[i * 4 + 2] * 0.72f);
        }
    }

    /* Fast 2x bilinear upscale from 170x95 -> 340x190 so unloaded previews fill full card width cleanly */
    const UINT OW = W * 2, OH = H * 2;
    uint8_t *out_px = (uint8_t *)malloc((size_t)OW * OH * 4);
    if (!out_px) { free(pixels); return false; }
    for (UINT y = 0; y < OH; ++y) {
        float sy = ((float)y + 0.5f) * 0.5f - 0.5f;
        if (sy < 0.0f) sy = 0.0f;
        UINT y0 = (UINT)sy;
        UINT y1 = (y0 + 1 < H) ? y0 + 1 : H - 1;
        float fy = sy - (float)y0;
        for (UINT x = 0; x < OW; ++x) {
            float sx = ((float)x + 0.5f) * 0.5f - 0.5f;
            if (sx < 0.0f) sx = 0.0f;
            UINT x0 = (UINT)sx;
            UINT x1 = (x0 + 1 < W) ? x0 + 1 : W - 1;
            float fx = sx - (float)x0;
            const uint8_t *p00 = pixels + ((size_t)y0 * W + x0) * 4;
            const uint8_t *p10 = pixels + ((size_t)y0 * W + x1) * 4;
            const uint8_t *p01 = pixels + ((size_t)y1 * W + x0) * 4;
            const uint8_t *p11 = pixels + ((size_t)y1 * W + x1) * 4;
            uint8_t *d = out_px + ((size_t)y * OW + x) * 4;
            for (int c = 0; c < 3; ++c) {
                float top = p00[c] * (1.0f - fx) + p10[c] * fx;
                float bot = p01[c] * (1.0f - fx) + p11[c] * fx;
                d[c] = (uint8_t)(top * (1.0f - fy) + bot * fy);
            }
            d[3] = 255;
        }
    }
    free(pixels);
    apply_rounded_corners_rgba(out_px, OW, OH, 12.0f);
    bool ok = write_rgba_png(dst_png, out_px, OW, OH);
    free(out_px);
    return ok;
}
#else
static bool make_blurred_preview_png(const char *s, const char *d) { (void)s; (void)d; return false; }
#endif

bool x_media_cache_blurred_preview(XStore *store, XHttpClient *http, const char *media_dir,
                                   const char *url, bool is_video,
                                   char *out_preview_path, size_t out_sz,
                                   int64_t *out_full_bytes) {
    if (!store || !media_dir || !url || !url[0] || !out_preview_path) return false;
    if (out_full_bytes) *out_full_bytes = -1;

    char cache_key[540];
    snprintf(cache_key, sizeof(cache_key), "blur2:%s", url);
    int64_t cached_bytes = -1;
    if (x_store_media_lookup_ex(store, cache_key, out_preview_path, out_sz, &cached_bytes)) {
        FILE *probe = fopen(out_preview_path, "rb");
        if (probe) {
            fclose(probe);
            if (out_full_bytes) *out_full_bytes = cached_bytes;
            return true;
        }
    }

    int64_t full_bytes = -1;
    if (http && out_full_bytes) {
        full_bytes = x_http_head_size(http, url);
        *out_full_bytes = full_bytes;
    }

    uint64_t h = fnv1a_64(url);
#ifdef _WIN32
    snprintf(out_preview_path, out_sz, "%s\\%016llx_blur2.png", media_dir, (unsigned long long)h);
#else
    snprintf(out_preview_path, out_sz, "%s/%016llx_blur2.png", media_dir, (unsigned long long)h);
#endif

    char thumb_path[512] = {0};
    if (!is_video && http) {
        /* Fetch X's tiny ~2-4KB thumb variant instead of full image */
        char thumb_url[600];
        snprintf(thumb_url, sizeof(thumb_url), "%s%sname=thumb",
                 url, strchr(url, '?') ? "&" : "?");
#ifdef _WIN32
        snprintf(thumb_path, sizeof(thumb_path), "%s\\%016llx_thumb.jpg", media_dir, (unsigned long long)h);
#else
        snprintf(thumb_path, sizeof(thumb_path), "%s/%016llx_thumb.jpg", media_dir, (unsigned long long)h);
#endif
        if (!x_http_download_file(http, thumb_url, thumb_path)) {
            thumb_path[0] = '\0';
        }
    }

    if (!make_blurred_preview_png(thumb_path, out_preview_path)) return false;
    x_store_media_touch(store, cache_key, out_preview_path, full_bytes > 0 ? full_bytes : 0);
    return true;
}
