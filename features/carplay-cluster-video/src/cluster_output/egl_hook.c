/*
 * egl_hook.c — the LD_PRELOAD part of the cluster output component.
 *
 * It interposes a small number of EGL entry points in the navigation
 * process. The only one that changes behaviour is eglSwapBuffers: when the
 * override is active and the swap being made targets the instrument cluster,
 * it draws the latest CarPlay frame over the cluster back-buffer (the GL
 * context is current at that point, because the stock navigation has just
 * finished drawing its own frame) and then performs the real swap. Every
 * other swap, and every swap while the override is off, is an untouched
 * pass-through.
 *
 * eglGetDisplay / eglInitialize are interposed only to learn which EGLDisplay
 * is the cluster's, so eglSwapBuffers can tell a cluster swap from a
 * main-screen one WITHOUT reaching into the navigation app's C++ objects.
 *
 * Status: written from analysis of the stock render path; NOT run on
 * hardware. The cluster-vs-main discriminator is the main open point — see
 * docs/DESIGN_NOTES.md and `cluster_is_target` below.
 */

#define _GNU_SOURCE
#include "cluster_overlay.h"
#include "frames_client.h"
#include "gles_nv12.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>

/* ---- real EGL entry points, resolved once via RTLD_NEXT ---- */

typedef EGLBoolean (*pfn_eglSwapBuffers)(EGLDisplay, EGLSurface);
typedef EGLDisplay (*pfn_eglGetDisplay)(EGLNativeDisplayType);
typedef EGLBoolean (*pfn_eglInitialize)(EGLDisplay, EGLint *, EGLint *);
typedef EGLBoolean (*pfn_eglQuerySurface)(EGLDisplay, EGLSurface, EGLint, EGLint *);

static pfn_eglSwapBuffers real_eglSwapBuffers;
static pfn_eglGetDisplay real_eglGetDisplay;
static pfn_eglInitialize real_eglInitialize;
static pfn_eglQuerySurface real_eglQuerySurface;

static void resolve_real(void)
{
    if (!real_eglSwapBuffers) {
        real_eglSwapBuffers = (pfn_eglSwapBuffers)dlsym(RTLD_NEXT, "eglSwapBuffers");
    }
    if (!real_eglGetDisplay) {
        real_eglGetDisplay = (pfn_eglGetDisplay)dlsym(RTLD_NEXT, "eglGetDisplay");
    }
    if (!real_eglInitialize) {
        real_eglInitialize = (pfn_eglInitialize)dlsym(RTLD_NEXT, "eglInitialize");
    }
    if (!real_eglQuerySurface) {
        real_eglQuerySurface = (pfn_eglQuerySurface)dlsym(RTLD_NEXT, "eglQuerySurface");
    }
}

/* ---- override state + staged CarPlay frame ---- */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_active;

static unsigned char *g_frame;   /* staged NV12 (Y then CbCr), stride*height*3/2 */
static int g_frame_w, g_frame_h, g_frame_stride;
static int g_frame_present;

/*
 * The EGLDisplay that belongs to the cluster. On this platform the main
 * screen is driven through a wayland EGLDisplay and the cluster through the
 * i.MX6 framebuffer EGLDisplay (fbGetDisplayByIndex). They are different
 * EGLDisplay handles, so once we know the cluster's we can match it exactly.
 *
 * How we decide which one is the cluster is the open question (see
 * cluster_is_target). Until that's settled, g_cluster_dpy may be EGL_NO_DISPLAY
 * and we fall back to the env-selected strategy.
 */
static EGLDisplay g_cluster_dpy = EGL_NO_DISPLAY;

/* The non-wayland eglGetDisplay(EGL_DEFAULT_DISPLAY) result is the fb path on
 * this platform; remember it as the cluster candidate. */
static EGLDisplay g_default_dpy = EGL_NO_DISPLAY;

static GlesNv12 *g_renderer; /* created lazily in the cluster context */

__attribute__((constructor))
static void nwr_cluster_output_init(void)
{
    cluster_frames_client_start();
}

/* ---- public control API ---- */

void cluster_overlay_set_active(int active)
{
    pthread_mutex_lock(&g_lock);
    g_active = active ? 1 : 0;
    pthread_mutex_unlock(&g_lock);
}

int cluster_overlay_is_active(void)
{
    pthread_mutex_lock(&g_lock);
    int a = g_active;
    pthread_mutex_unlock(&g_lock);
    return a;
}

int cluster_overlay_submit_nv12(const unsigned char *y, const unsigned char *uv,
                                int width, int height, int stride)
{
    if (!y || !uv || width <= 0 || height <= 0 || stride < width) {
        return 1;
    }
    size_t luma = (size_t)stride * height;
    size_t chroma = (size_t)stride * (height / 2);
    size_t total = luma + chroma;

    pthread_mutex_lock(&g_lock);
    int rc = 1;
    if (g_active) {
        unsigned char *buf = g_frame;
        if (!buf || g_frame_stride != stride || g_frame_h != height) {
            free(g_frame);
            buf = malloc(total);
            g_frame = buf;
        }
        if (buf) {
            memcpy(buf, y, luma);
            memcpy(buf + luma, uv, chroma);
            g_frame_w = width;
            g_frame_h = height;
            g_frame_stride = stride;
            g_frame_present = 1;
            rc = 0;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

/*
 * Decide whether this swap targets the cluster. This is deliberately the one
 * place the policy lives, so it can be refined once confirmed on device.
 *
 * Strategy, in order:
 *   1. If we have positively identified the cluster EGLDisplay, match it.
 *   2. Otherwise, if CLUSTER_OUTPUT_DPY_IS_DEFAULT is set, treat the
 *      eglGetDisplay(EGL_DEFAULT_DISPLAY) (fb) handle as the cluster.
 *   3. Otherwise, match by surface geometry against CLUSTER_OUTPUT_W/H if set.
 * Returns 1 if the swap is the cluster's.
 *
 * TODO(device): collapse this to the single correct discriminator once the
 * cluster EGLDisplay/surface is confirmed on real hardware.
 */
static int cluster_is_target(EGLDisplay dpy, EGLSurface surf)
{
    if (g_cluster_dpy != EGL_NO_DISPLAY) {
        return dpy == g_cluster_dpy;
    }
    if (getenv("CLUSTER_OUTPUT_DPY_IS_DEFAULT") && dpy == g_default_dpy &&
        g_default_dpy != EGL_NO_DISPLAY) {
        return 1;
    }
    const char *ws = getenv("CLUSTER_OUTPUT_W");
    const char *hs = getenv("CLUSTER_OUTPUT_H");
    if (ws && hs && real_eglQuerySurface) {
        EGLint w = 0, h = 0;
        real_eglQuerySurface(dpy, surf, EGL_WIDTH, &w);
        real_eglQuerySurface(dpy, surf, EGL_HEIGHT, &h);
        if (w == atoi(ws) && h == atoi(hs)) {
            return 1;
        }
    }
    return 0;
}

/* ---- interposed EGL entry points ---- */

EGLDisplay eglGetDisplay(EGLNativeDisplayType native)
{
    resolve_real();
    EGLDisplay d = real_eglGetDisplay(native);
    /* On i.MX6 the framebuffer (cluster) path uses EGL_DEFAULT_DISPLAY. */
    if (native == EGL_DEFAULT_DISPLAY) {
        g_default_dpy = d;
    }
    return d;
}

EGLBoolean eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor)
{
    resolve_real();
    return real_eglInitialize(dpy, major, minor);
}

EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface)
{
    resolve_real();

    pthread_mutex_lock(&g_lock);
    int do_overlay = g_active && g_frame_present && cluster_is_target(dpy, surface);
    pthread_mutex_unlock(&g_lock);

    if (do_overlay) {
        if (!g_renderer) {
            /* Current context is the cluster's, set up by the stock nav. */
            g_renderer = gles_nv12_create();
        }
        if (g_renderer) {
            EGLint vw = g_frame_w, vh = g_frame_h;
            if (real_eglQuerySurface) {
                EGLint w = 0, h = 0;
                if (real_eglQuerySurface(dpy, surface, EGL_WIDTH, &w) && w > 0) vw = w;
                if (real_eglQuerySurface(dpy, surface, EGL_HEIGHT, &h) && h > 0) vh = h;
            }
            pthread_mutex_lock(&g_lock);
            gles_nv12_draw(g_renderer, g_frame, g_frame + (size_t)g_frame_stride * g_frame_h,
                           g_frame_w, g_frame_h, g_frame_stride, vw, vh);
            pthread_mutex_unlock(&g_lock);
        }
    }

    return real_eglSwapBuffers(dpy, surface);
}
