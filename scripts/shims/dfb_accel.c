#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <arm_neon.h>

/*
 * DirectFB 1.4.6 ARM32 (soft-float EABI5) layout constants verified against
 * /usr/lib/libdirectfb-1.4.so.0 in the XDJ-RX3 rootfs:
 *   IDirectFB::CreateSurface            +0x20
 *   IDirectFB::GetDisplayLayer          +0x34
 *   IDirectFBDisplayLayer::GetSurface   +0x20
 *   IDirectFBSurface::Lock              +0x34
 *   IDirectFBSurface::Unlock            +0x3c
 *   IDirectFBSurface::Blit              +0x7c
 *   IDirectFBSurface::GetSubSurface     +0xc8
 *   priv = *(void **)surf:
 *     width            +0x1c
 *     height           +0x20
 *     core_surface     +0x68  (pixelformat at +0xc0, DSPF_RGB16 = 0x00200801)
 *     blittingflags    +0xd4  (DSBLIT_SRC_COLORKEY = 0x8)
 *     src_colorkey     +0x290 (16-bit pixel value for RGB16)
 */

#define DFB_OFF_CREATE_SURFACE    0x20
#define DFB_OFF_GET_DISPLAY_LAYER 0x34
#define LAYER_OFF_GET_SURFACE     0x20
#define SURF_OFF_LOCK             0x34
#define SURF_OFF_UNLOCK           0x3c
#define SURF_OFF_BLIT             0x7c
#define SURF_OFF_GET_SUBSURFACE   0xc8

#define PRIV_OFF_W                0x1c
#define PRIV_OFF_H                0x20
#define PRIV_OFF_CORE_SURFACE     0x68
#define CORE_OFF_PIXELFORMAT      0xc0
#define PRIV_OFF_BLITTING_FLAGS   0xd4
#define PRIV_OFF_SRC_COLORKEY     0x290

#define DSPF_RGB16                0x00200801U
#define DSPF_RGB32                0x00300c02U
#define DSPF_ARGB                 0x00400c03U
#define DSBLIT_SRC_COLORKEY       0x00000008U
#define DSLF_READ                 0x00000001
#define DSLF_WRITE                0x00000002

typedef struct {
    int x;
    int y;
    int w;
    int h;
} dfb_rect_t;

typedef int (*fn_DirectFBCreate_t)(void **dfb);
typedef int (*fn_CreateSurface_t)(void *dfb, const void *desc, void **surf);
typedef int (*fn_GetDisplayLayer_t)(void *dfb, unsigned int id, void **layer);
typedef int (*fn_GetSurface_t)(void *layer, void **surf);
typedef int (*fn_GetSubSurface_t)(void *surf, const dfb_rect_t *rect, void **sub);
typedef int (*fn_Lock_t)(void *surf, int flags, void **ptr, int *pitch);
typedef int (*fn_Unlock_t)(void *surf);
typedef int (*fn_Blit_t)(void *thiz, void *src, const dfb_rect_t *sr, int dx, int dy);

static fn_CreateSurface_t   g_real_CreateSurface   = NULL;
static fn_GetDisplayLayer_t g_real_GetDisplayLayer = NULL;
static fn_GetSurface_t      g_real_GetSurface      = NULL;
static fn_GetSubSurface_t   g_real_GetSubSurface   = NULL;
static fn_Blit_t            g_real_Blit            = NULL;
static int                  g_neon_enabled         = 1;

static inline void **slot_at(void *obj, size_t off)
{
    return (void **)((char *)obj + off);
}

static int encode_arm_imm12(uint32_t val, uint32_t *out_imm12)
{
    for (uint32_t rot = 0; rot < 16; rot++) {
        uint32_t shift = rot * 2;
        uint32_t rotated = (shift == 0)
            ? val
            : ((val << shift) | (val >> (32 - shift)));
        if (rotated <= 0xffU) {
            *out_imm12 = (rot << 8) | rotated;
            return 1;
        }
    }
    return 0;
}

__attribute__((constructor))
static void dfb_accel_init(void)
{
    const char *neon_env = getenv("DFB_NEON_BLIT");
    if (neon_env && neon_env[0] == '0')
        g_neon_enabled = 0;

    /*
     * Patch rbp's own 16 ms (16000 us) frame limiter in DS_HW_UpdateScreen:
     *   0x001a6844: e3530dfa  cmp r3, #16000
     *   0x001a6918: e2630dfa  rsb r0, r3, #16000
     * Controlled via RBP_FRAME_US (default 1000 us so vsync paces at 60 Hz).
     */
    long target_us = 1000;
    const char *fus = getenv("RBP_FRAME_US");
    if (fus && *fus) {
        char *end = NULL;
        long v = strtol(fus, &end, 10);
        if (end != fus && v >= 0 && v <= 16000)
            target_us = v;
    }
    if (target_us == 16000)
        return;

    volatile uint32_t *p_cmp = (volatile uint32_t *)0x001a6844;
    volatile uint32_t *p_rsb = (volatile uint32_t *)0x001a6918;
    if (*p_cmp != 0xe3530dfaU || *p_rsb != 0xe2630dfaU)
        return;

    uint32_t imm12 = 0;
    uint32_t u = (uint32_t)target_us;
    while (u > 0 && !encode_arm_imm12(u, &imm12))
        u--;
    if (u == 0)
        imm12 = 0;

    long pgsz = sysconf(_SC_PAGESIZE);
    if (pgsz <= 0)
        pgsz = 4096;
    uintptr_t pg_start = (uintptr_t)p_cmp & ~((uintptr_t)pgsz - 1);
    uintptr_t pg_end   = ((uintptr_t)p_rsb + 4 + (uintptr_t)pgsz - 1) & ~((uintptr_t)pgsz - 1);
    if (mprotect((void *)pg_start, pg_end - pg_start, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return;

    *p_cmp = 0xe3530000U | imm12; /* cmp r3, #u */
    *p_rsb = (u == 0) ? 0xe3a00000U : (0xe2630000U | imm12); /* mov r0, #0 / rsb r0, r3, #u */
    __builtin___clear_cache((char *)p_cmp, (char *)p_rsb + 4);
    mprotect((void *)pg_start, pg_end - pg_start, PROT_READ | PROT_EXEC);
}

static void blit_rgb16_colorkey_neon(uint16_t *dst, int dst_stride_px,
                                     const uint16_t *src, int src_stride_px,
                                     int w, int h, uint16_t key)
{
    uint16x8_t vkey = vdupq_n_u16(key);
    for (int y = 0; y < h; y++) {
        const uint16_t *s = src + y * src_stride_px;
        uint16_t *d = dst + y * dst_stride_px;
        int x = 0;
        for (; x + 8 <= w; x += 8) {
            uint16x8_t vs = vld1q_u16(s + x);
            uint16x8_t vd = vld1q_u16(d + x);
            uint16x8_t mask = vceqq_u16(vs, vkey);
            uint16x8_t out = vbslq_u16(mask, vd, vs);
            vst1q_u16(d + x, out);
        }
        for (; x < w; x++) {
            uint16_t px = s[x];
            if (px != key)
                d[x] = px;
        }
    }
}

static void blit_rgb16_copy(uint16_t *dst, int dst_stride_px,
                            const uint16_t *src, int src_stride_px,
                            int w, int h)
{
    size_t row_bytes = (size_t)w * 2;
    for (int y = 0; y < h; y++) {
        memcpy(dst + y * dst_stride_px, src + y * src_stride_px, row_bytes);
    }
}

static inline uint32_t rgb565_to_argb8888_scalar(uint16_t px)
{
    uint32_t r = (px >> 11) & 0x1fU;
    uint32_t g = (px >> 5)  & 0x3fU;
    uint32_t b = px & 0x1fU;
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    return 0xff000000U | (r << 16) | (g << 8) | b;
}

static void blit_rgb16_to_rgb32_neon(uint32_t *dst, int dst_stride_px,
                                     const uint16_t *src, int src_stride_px,
                                     int w, int h, int use_key, uint16_t key)
{
    uint16x8_t vkey  = vdupq_n_u16(key);
    uint16x8_t vmask6 = vdupq_n_u16(0x3f);
    uint16x8_t vmask5 = vdupq_n_u16(0x1f);
    uint8x8_t  va8    = vdup_n_u8(0xff);

    for (int y = 0; y < h; y++) {
        const uint16_t *s = src + y * src_stride_px;
        uint32_t       *d = dst + y * dst_stride_px;
        int x = 0;
        if (use_key) {
            for (; x + 8 <= w; x += 8) {
                uint16x8_t vs = vld1q_u16(s + x);
                uint16x8_t r5 = vshrq_n_u16(vs, 11);
                uint16x8_t g6 = vandq_u16(vshrq_n_u16(vs, 5), vmask6);
                uint16x8_t b5 = vandq_u16(vs, vmask5);
                uint8x8_t r8  = vmovn_u16(vorrq_u16(vshlq_n_u16(r5, 3), vshrq_n_u16(r5, 2)));
                uint8x8_t g8  = vmovn_u16(vorrq_u16(vshlq_n_u16(g6, 2), vshrq_n_u16(g6, 4)));
                uint8x8_t b8  = vmovn_u16(vorrq_u16(vshlq_n_u16(b5, 3), vshrq_n_u16(b5, 2)));

                uint8x8_t m8  = vmovn_u16(vceqq_u16(vs, vkey));
                uint8x8x4_t cur = vld4_u8((const uint8_t *)(d + x));
                uint8x8x4_t out;
                out.val[0] = vbsl_u8(m8, cur.val[0], b8);
                out.val[1] = vbsl_u8(m8, cur.val[1], g8);
                out.val[2] = vbsl_u8(m8, cur.val[2], r8);
                out.val[3] = vbsl_u8(m8, cur.val[3], va8);
                vst4_u8((uint8_t *)(d + x), out);
            }
            for (; x < w; x++) {
                uint16_t px = s[x];
                if (px != key)
                    d[x] = rgb565_to_argb8888_scalar(px);
            }
        } else {
            for (; x + 8 <= w; x += 8) {
                uint16x8_t vs = vld1q_u16(s + x);
                uint16x8_t r5 = vshrq_n_u16(vs, 11);
                uint16x8_t g6 = vandq_u16(vshrq_n_u16(vs, 5), vmask6);
                uint16x8_t b5 = vandq_u16(vs, vmask5);
                uint8x8_t r8  = vmovn_u16(vorrq_u16(vshlq_n_u16(r5, 3), vshrq_n_u16(r5, 2)));
                uint8x8_t g8  = vmovn_u16(vorrq_u16(vshlq_n_u16(g6, 2), vshrq_n_u16(g6, 4)));
                uint8x8_t b8  = vmovn_u16(vorrq_u16(vshlq_n_u16(b5, 3), vshrq_n_u16(b5, 2)));
                uint8x8x4_t out = {{ b8, g8, r8, va8 }};
                vst4_u8((uint8_t *)(d + x), out);
            }
            for (; x < w; x++) {
                d[x] = rgb565_to_argb8888_scalar(s[x]);
            }
        }
    }
}

static int my_Blit(void *thiz, void *src, const dfb_rect_t *sr, int dx, int dy);
static int my_GetSubSurface(void *surf, const dfb_rect_t *rect, void **sub);

static void patch_surface(void *surf)
{
    if (!surf)
        return;
    void **blit_slot = slot_at(surf, SURF_OFF_BLIT);
    if (*blit_slot && *blit_slot != (void *)my_Blit) {
        if (!g_real_Blit)
            g_real_Blit = (fn_Blit_t)*blit_slot;
        *blit_slot = (void *)my_Blit;
    }
    void **sub_slot = slot_at(surf, SURF_OFF_GET_SUBSURFACE);
    if (*sub_slot && *sub_slot != (void *)my_GetSubSurface) {
        if (!g_real_GetSubSurface)
            g_real_GetSubSurface = (fn_GetSubSurface_t)*sub_slot;
        *sub_slot = (void *)my_GetSubSurface;
    }
}

static int my_Blit(void *thiz, void *src, const dfb_rect_t *sr, int dx, int dy)
{
    if (!g_neon_enabled || !thiz || !src || thiz == src)
        return g_real_Blit(thiz, src, sr, dx, dy);

    const uint8_t *priv_dst = *(const uint8_t **)thiz;
    const uint8_t *priv_src = *(const uint8_t **)src;
    if (!priv_dst || !priv_src)
        return g_real_Blit(thiz, src, sr, dx, dy);

    uint32_t flags = *(const uint32_t *)(priv_dst + PRIV_OFF_BLITTING_FLAGS);
    if (flags != 0 && flags != DSBLIT_SRC_COLORKEY)
        return g_real_Blit(thiz, src, sr, dx, dy);

    const uint8_t *core_dst = *(const uint8_t **)(priv_dst + PRIV_OFF_CORE_SURFACE);
    const uint8_t *core_src = *(const uint8_t **)(priv_src + PRIV_OFF_CORE_SURFACE);
    if (!core_dst || !core_src)
        return g_real_Blit(thiz, src, sr, dx, dy);

    uint32_t dfmt = *(const uint32_t *)(core_dst + CORE_OFF_PIXELFORMAT);
    uint32_t sfmt = *(const uint32_t *)(core_src + CORE_OFF_PIXELFORMAT);
    if (sfmt != DSPF_RGB16 ||
        (dfmt != DSPF_RGB16 && dfmt != DSPF_RGB32 && dfmt != DSPF_ARGB))
        return g_real_Blit(thiz, src, sr, dx, dy);

    int dw = *(const int *)(priv_dst + PRIV_OFF_W);
    int dh = *(const int *)(priv_dst + PRIV_OFF_H);
    int sw = *(const int *)(priv_src + PRIV_OFF_W);
    int sh = *(const int *)(priv_src + PRIV_OFF_H);

    int sx = 0, sy = 0, w = sw, h = sh;
    if (sr) {
        sx = sr->x;
        sy = sr->y;
        w  = sr->w;
        h  = sr->h;
    }

    if (sx < 0) { w += sx; dx -= sx; sx = 0; }
    if (sy < 0) { h += sy; dy -= sy; sy = 0; }
    if (dx < 0) { w += dx; sx -= dx; dx = 0; }
    if (dy < 0) { h += dy; sy -= dy; dy = 0; }
    if (sx + w > sw) w = sw - sx;
    if (sy + h > sh) h = sh - sy;
    if (dx + w > dw) w = dw - dx;
    if (dy + h > dh) h = dh - dy;
    if (w <= 0 || h <= 0)
        return 0;

    fn_Lock_t   lock_src   = (fn_Lock_t)*slot_at(src, SURF_OFF_LOCK);
    fn_Unlock_t unlock_src = (fn_Unlock_t)*slot_at(src, SURF_OFF_UNLOCK);
    fn_Lock_t   lock_dst   = (fn_Lock_t)*slot_at(thiz, SURF_OFF_LOCK);
    fn_Unlock_t unlock_dst = (fn_Unlock_t)*slot_at(thiz, SURF_OFF_UNLOCK);

    void *sptr = NULL, *dptr = NULL;
    int spitch = 0, dpitch = 0;
    if (lock_src(src, DSLF_READ, &sptr, &spitch) != 0)
        return g_real_Blit(thiz, src, sr, dx, dy);

    int dflags = (flags == 0) ? DSLF_WRITE : (DSLF_READ | DSLF_WRITE);
    if (lock_dst(thiz, dflags, &dptr, &dpitch) != 0) {
        unlock_src(src);
        return g_real_Blit(thiz, src, sr, dx, dy);
    }

    const uint16_t *sbase = (const uint16_t *)((const uint8_t *)sptr + sy * spitch) + sx;
    uint16_t key = (flags == DSBLIT_SRC_COLORKEY)
        ? (uint16_t)*(const uint32_t *)(priv_src + PRIV_OFF_SRC_COLORKEY)
        : 0;

    if (dfmt == DSPF_RGB16) {
        uint16_t *dbase = (uint16_t *)((uint8_t *)dptr + dy * dpitch) + dx;
        if (flags == 0) {
            blit_rgb16_copy(dbase, dpitch >> 1, sbase, spitch >> 1, w, h);
        } else {
            blit_rgb16_colorkey_neon(dbase, dpitch >> 1, sbase, spitch >> 1, w, h, key);
        }
    } else {
        uint32_t *dbase = (uint32_t *)((uint8_t *)dptr + dy * dpitch) + dx;
        blit_rgb16_to_rgb32_neon(dbase, dpitch >> 2, sbase, spitch >> 1, w, h,
                                 flags == DSBLIT_SRC_COLORKEY, key);
    }

    unlock_dst(thiz);
    unlock_src(src);
    return 0;
}

static int my_GetSubSurface(void *surf, const dfb_rect_t *rect, void **sub)
{
    int res = g_real_GetSubSurface(surf, rect, sub);
    if (res == 0 && sub && *sub)
        patch_surface(*sub);
    return res;
}

static int my_CreateSurface(void *dfb, const void *desc, void **surf)
{
    int res = g_real_CreateSurface(dfb, desc, surf);
    if (res == 0 && surf && *surf)
        patch_surface(*surf);
    return res;
}

static int my_GetSurface(void *layer, void **surf)
{
    int res = g_real_GetSurface(layer, surf);
    if (res == 0 && surf && *surf)
        patch_surface(*surf);
    return res;
}

static int my_GetDisplayLayer(void *dfb, unsigned int id, void **layer)
{
    int res = g_real_GetDisplayLayer(dfb, id, layer);
    if (res == 0 && layer && *layer) {
        void **gs_slot = slot_at(*layer, LAYER_OFF_GET_SURFACE);
        if (*gs_slot && *gs_slot != (void *)my_GetSurface) {
            if (!g_real_GetSurface)
                g_real_GetSurface = (fn_GetSurface_t)*gs_slot;
            *gs_slot = (void *)my_GetSurface;
        }
    }
    return res;
}

int DirectFBCreate(void **dfb_out)
{
    static fn_DirectFBCreate_t real_DirectFBCreate = NULL;
    if (!real_DirectFBCreate)
        real_DirectFBCreate = (fn_DirectFBCreate_t)dlsym(RTLD_NEXT, "DirectFBCreate");
    if (!real_DirectFBCreate)
        return -1;

    int res = real_DirectFBCreate(dfb_out);
    if (res == 0 && dfb_out && *dfb_out) {
        void *dfb = *dfb_out;
        void **cs_slot = slot_at(dfb, DFB_OFF_CREATE_SURFACE);
        if (*cs_slot && *cs_slot != (void *)my_CreateSurface) {
            if (!g_real_CreateSurface)
                g_real_CreateSurface = (fn_CreateSurface_t)*cs_slot;
            *cs_slot = (void *)my_CreateSurface;
        }
        void **dl_slot = slot_at(dfb, DFB_OFF_GET_DISPLAY_LAYER);
        if (*dl_slot && *dl_slot != (void *)my_GetDisplayLayer) {
            if (!g_real_GetDisplayLayer)
                g_real_GetDisplayLayer = (fn_GetDisplayLayer_t)*dl_slot;
            *dl_slot = (void *)my_GetDisplayLayer;
        }
    }
    return res;
}
