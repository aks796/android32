/* gl_dkgl.c -- the deko3d renderer: dkgl (OpenGL ES 3.x + EGL 1.4 on deko3d,
 * the Switch's own GPU API), built for AArch32 in ../dkgl32 (libdkgl.a,
 * libdeko3d.a, libuamcore.a). runtime.mk links it with PORT_GL = dkgl.
 *
 * Why: Mesa's nouveau driver spends most of a game's render thread on its
 * own state validation and buffer management; deko3d records command lists
 * directly (Asphalt 8 on Mesa needed the CPU at 1785 MHz for 60 fps races).
 * dkgl compiles shaders on the console with uam (a background thread) and
 * keeps them in <game folder>/dkgl/shadercache/dkgl.pack, so a scene's first
 * frames stall only on the first run.
 *
 * The same layer as gl_mesa.c for the engine and the port (gl_layer.h): the
 * b_egl* shims the import table names, dcr_gl_lookup for every gl* name
 * (dkgl_get_proc, then port_gl_wrap and the RT_GL_CHECK checks), the frame
 * count and hooks around eglSwapBuffers, captures and the self-test. What is
 * Mesa's alone is not here: glthread (rt_egl_start_glthread answers 0: dkgl
 * runs on the calling thread, and its draws cost little), the attribute
 * filter (dkgl takes and ignores Android's attributes), the EGL_WIDTH fix,
 * nouveau's buffer allocations.
 *
 * dkgl's settings are made before the first EGL call (dkgl_up): its folder,
 * its log into debug.log, ES 3.0, the window's size. MIT.
 */
#include "rt_settings.h"

#if DCR_GL_DKGL
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES3/gl3.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#include "dcr_boost.h"
#include "dcr_sched.h"
#include "dkgl_config.h"
#include "gl_layer.h"
#include "rt_saltynx.h"
#include "util.h"

/* 1: a frame ends at eglSwapBuffers (dcr_boost_frame_end, then _begin), as
 * in gl_mesa.c. */
#ifndef RT_GL_SWAP_ENDS_FRAME
#define RT_GL_SWAP_ENDS_FRAME 1
#endif
#ifndef RT_CAPTURE_TRIES
#define RT_CAPTURE_TRIES 30
#endif
/* 1: texture/framebuffer calls checked, as in gl_mesa.c. */
#ifndef RT_GL_CHECK
#define RT_GL_CHECK 0
#endif
/* dkgl's swapchain images: 3 keeps a heavy game's GPU busy, 2 saves a frame
 * of latency (dkgl_config.h). Values: a8r 3. */
#ifndef RT_DKGL_SWAP_IMAGES
#define RT_DKGL_SWAP_IMAGES 3
#endif
/* The GLES 3 minor version dkgl reports: 0 = "OpenGL ES 3.0" (dkgl_config.h). */
#ifndef RT_DKGL_ES_MINOR
#define RT_DKGL_ES_MINOR 0
#endif

void dcr_window_prepare(void);        /* rt_window.c */
void dcr_window_size(int *w, int *h); /* rt_window.c */
const char *dcr_game_root(void);      /* dcr_path.c */

__attribute__((weak)) uintptr_t port_gl_wrap(const char *name, uintptr_t real) { return 0; }
__attribute__((weak)) void port_gl_before_swap(void) {}
__attribute__((weak)) void port_gl_after_swap(uint32_t frame) {}

static uint32_t g_frames;
uint32_t dcr_gl_frames(void) { return g_frames; }

static int log_budget = 200; /* first calls are logged: the hardware bring-up trace */
#define TRACE(...)                   \
  do {                               \
    if (log_budget > 0) {            \
      log_budget--;                  \
      debugPrintf(__VA_ARGS__);      \
    }                                \
  } while (0)

/* dkgl's lines into debug.log */
static void dkgl_line(const char *line) { debugPrintf("%s\n", line); }

/* dkgl's shader compile thread: a link waits for it (and a draw of a shader
 * still compiling). libnx's pthread_create makes it at priority 59 -- the
 * engine's threads' own, time-sliced among a score of them -- with the ideal
 * core of whoever made it (the start screen's thread), and the whole
 * process's core mask, core 3 included. On hardware the engine's start then
 * linked one program per ~10 s (the link's timeout): a black screen. Here it
 * gets priority 57, above the engine's threads and its render thread (58),
 * on cores 0 and 2 (not the render thread's core 1, not the system's 3), as
 * Mesa's glthread worker had. It only runs while there is a shader to
 * compile. */
#ifndef RT_DKGL_WORKER_PRIO
#define RT_DKGL_WORKER_PRIO (DCR_GUEST_PRIO - 2)
#endif
static void dkgl_worker_started(void) {
  Result rp = svcSetThreadPriority(CUR_THREAD_HANDLE, RT_DKGL_WORKER_PRIO);
  Result rc = dcr_thread_set_cores(CUR_THREAD_HANDLE, 2, 0x5);
  s32 prio = -1;
  svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
  debugPrintf("[sched] dkgl shader compile thread: priority %d%s, cores 0x5 (home 2)%s\n", (int)prio,
              R_FAILED(rp) ? " (refused)" : "", R_FAILED(rc) ? " (refused)" : "");
}

/* Before dkgl's first EGL call: its folder (shader cache, debug switches),
 * its log, its version and the window's size. */
static void dkgl_up(void) {
  static int done;
  if (done++)
    return;
  char dir[300];
  snprintf(dir, sizeof dir, "%s/dkgl", dcr_game_root());
  dkgl_set_dir(dir);
  dkgl_set_log(dkgl_line, log_flush_ring);
  dkgl_worker_start_hook = dkgl_worker_started;
  dkgl_es_minor = RT_DKGL_ES_MINOR;
  dkgl_swap_images = RT_DKGL_SWAP_IMAGES;
  int w = 1280, h = 720;
  dcr_window_size(&w, &h);
  dkgl_window_width = w;
  dkgl_window_height = h;
  debugPrintf("[egl] dkgl (deko3d): folder %s, %dx%d window, %d swap images\n", dir, w, h, dkgl_swap_images);
}

EGLDisplay b_eglGetDisplay(EGLNativeDisplayType d) {
  dkgl_up();
  EGLDisplay r = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  TRACE("[egl] eglGetDisplay -> %p\n", r);
  return r;
}

EGLBoolean b_eglInitialize(EGLDisplay d, EGLint *maj, EGLint *min) {
  dkgl_up();
  EGLBoolean r = eglInitialize(d, maj, min);
  TRACE("[egl] eglInitialize -> %d (EGL %d.%d) err 0x%x\n", r, maj ? *maj : 0, min ? *min : 0,
        r ? 0 : eglGetError());
  return r;
}

EGLBoolean b_eglTerminate(EGLDisplay d) { return eglTerminate(d); }
EGLint b_eglGetError(void) { return eglGetError(); }
const char *b_eglQueryString(EGLDisplay d, EGLint name) { return eglQueryString(d, name); }

#define EGL_RECORDABLE_ANDROID 0x3142
#define EGL_FRAMEBUFFER_TARGET_ANDROID 0x3147

/* dkgl offers RGBA8888 configs without multisampling: a request for MSAA
 * that finds nothing is retried without it, as on Mesa. */
static const EGLint *drop_msaa(const EGLint *in, EGLint *out, int cap) {
  if (!in)
    return NULL;
  int n = 0;
  for (; in[0] != EGL_NONE && n + 3 < cap; in += 2)
    if (in[0] != EGL_SAMPLES && in[0] != EGL_SAMPLE_BUFFERS)
      out[n++] = in[0], out[n++] = in[1];
  out[n] = EGL_NONE;
  return out;
}

EGLBoolean b_eglChooseConfig(EGLDisplay d, const EGLint *attrs, EGLConfig *cfgs, EGLint cap, EGLint *num) {
  EGLBoolean r = eglChooseConfig(d, attrs, cfgs, cap, num);
  if (r && num && *num == 0) {
    EGLint buf[128];
    r = eglChooseConfig(d, drop_msaa(attrs, buf, 128), cfgs, cap, num);
    TRACE("[egl] no MSAA configs: retried without multisampling -> %d\n", num ? *num : -1);
  }
  TRACE("[egl] eglChooseConfig -> %d, %d config(s)\n", r, num ? *num : -1);
  return r;
}

EGLBoolean b_eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint a, EGLint *v) {
  if (a == EGL_RECORDABLE_ANDROID || a == EGL_FRAMEBUFFER_TARGET_ANDROID) {
    if (v) *v = EGL_FALSE;
    return EGL_TRUE;
  }
  return eglGetConfigAttrib(d, c, a, v);
}

/* What eglQueryContext answers (dkgl has no eglQueryContext): each
 * context's client version and config, as created. */
#define MAX_CONTEXTS 16
static struct {
  EGLContext ctx;
  EGLConfig cfg;
  EGLint ver;
} g_ctxs[MAX_CONTEXTS];

EGLContext b_eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *attrs) {
  EGLContext r = eglCreateContext(d, c, share, attrs);
  EGLint ver = 1;
  for (const EGLint *a = attrs; a && a[0] != EGL_NONE; a += 2)
    if (a[0] == EGL_CONTEXT_CLIENT_VERSION)
      ver = a[1];
  for (int i = 0; r && i < MAX_CONTEXTS; i++)
    if (!g_ctxs[i].ctx) {
      g_ctxs[i].ctx = r, g_ctxs[i].cfg = c, g_ctxs[i].ver = ver;
      break;
    }
  TRACE("[egl] eglCreateContext(GLES %d, share %p) -> %p err 0x%x\n", ver, share, r, r ? 0 : eglGetError());
  return r;
}

EGLBoolean b_eglDestroyContext(EGLDisplay d, EGLContext c) {
  for (int i = 0; i < MAX_CONTEXTS; i++)
    if (g_ctxs[i].ctx == c)
      g_ctxs[i].ctx = NULL;
  return eglDestroyContext(d, c);
}

/* Mesa's glthread has no counterpart: dkgl's calls are cheap on the calling
 * thread. */
int rt_egl_start_glthread(void *d, void *c) { return 0; }
int b_egl_start_glthread(void *d, void *c) { return 0; }

EGLSurface b_eglCreateWindowSurface(EGLDisplay d, EGLConfig c, EGLNativeWindowType w, const EGLint *attrs) {
  if (log_console_active())
    debugPrintf("[egl] handing the screen from the boot log to the game\n");
  log_console_close(); /* for good: see util.c */
  dcr_window_prepare();
  EGLSurface r = eglCreateWindowSurface(d, c, (EGLNativeWindowType)nwindowGetDefault(), attrs);
  TRACE("[egl] eglCreateWindowSurface -> %p err 0x%x\n", r, r ? 0 : eglGetError());
  return r;
}

EGLSurface b_eglCreatePbufferSurface(EGLDisplay d, EGLConfig c, const EGLint *attrs) {
  EGLSurface r = eglCreatePbufferSurface(d, c, attrs);
  TRACE("[egl] eglCreatePbufferSurface -> %p\n", r);
  return r;
}

EGLBoolean b_eglDestroySurface(EGLDisplay d, EGLSurface s) { return eglDestroySurface(d, s); }

EGLBoolean b_eglMakeCurrent(EGLDisplay d, EGLSurface dr, EGLSurface rd, EGLContext c) {
  EGLBoolean r = eglMakeCurrent(d, dr, rd, c);
  TRACE("[egl] eglMakeCurrent(%p, %p) -> %d err 0x%x\n", dr, c, r, r ? 0 : eglGetError());
  if (r && c != EGL_NO_CONTEXT) {
    static int once;
    if (!once++)
      debugPrintf("[gl] %s | %s | %s\n", (const char *)glGetString(GL_VENDOR),
                  (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
  }
  return r;
}

EGLContext b_eglGetCurrentContext(void) { return eglGetCurrentContext(); }
EGLSurface b_eglGetCurrentSurface(EGLint w) { return eglGetCurrentSurface(w); }
EGLBoolean b_eglQuerySurface(EGLDisplay d, EGLSurface s, EGLint a, EGLint *v) { return eglQuerySurface(d, s, a, v); }
EGLBoolean b_eglSwapInterval(EGLDisplay d, EGLint i) {
  static int logged;
  EGLBoolean r = eglSwapInterval(d, i);
  if (logged++ < 4)
    debugPrintf("[egl] eglSwapInterval(%d) -> %d\n", (int)i, (int)r);
  return r;
}

/* ------------------------------------------------------- frame capture
 * A button (Minus, in most ports) asks for the next frame the game presents:
 * it is read back just before the swap and saved as <root>/capture-NNN.bmp --
 * exactly what the game drew, before the display scales and composes it --
 * and the colours of its top rows and right-hand columns are logged. A test
 * script names its pictures: <root>/test/<name>.bmp. */
static volatile int g_capture_req;
static char g_capture_name[64];
void dcr_gl_request_capture(void) { g_capture_req = 1; }
void dcr_gl_request_capture_named(const char *name) {
  snprintf(g_capture_name, sizeof g_capture_name, "%s", name);
  g_capture_req = 1;
}
static int capture_frame(int skip_black);
/* the current back buffer, now (a port's own screen, on its GL thread) */
void dcr_gl_capture_now(void) { capture_frame(0); }

static void put_le(uint8_t *p, uint32_t v, int n) {
  for (int i = 0; i < n; i++)
    p[i] = (uint8_t)(v >> (8 * i));
}

/* 1 when saved; with skip_black, an all-black read (some frames read back
 * nothing in the emulator) is dropped and 0 returned, to try the next frame */
static int capture_frame(int skip_black) {
  int w, h;
  dcr_window_size(&w, &h);
  uint8_t *px = malloc((size_t)w * h * 4);
  if (!px)
    return 1;
  GLint read_fb = 0, pack_buf = 0, pack_align = 4, pack_row = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fb);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buf);
  glGetIntegerv(GL_PACK_ALIGNMENT, &pack_align);
  glGetIntegerv(GL_PACK_ROW_LENGTH, &pack_row);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glPixelStorei(GL_PACK_ROW_LENGTH, 0);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fb);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack_buf);
  glPixelStorei(GL_PACK_ALIGNMENT, pack_align);
  glPixelStorei(GL_PACK_ROW_LENGTH, pack_row);

  if (skip_black) {
    size_t lit = 0;
    for (size_t i = 0; i < (size_t)w * h * 4 && !lit; i += 4 * 97)
      lit = px[i] | px[i + 1] | px[i + 2];
    if (!lit) {
      free(px);
      return 0;
    }
  }
  /* GL rows run bottom-up, as a BMP's do: row h-1 is the top of the screen. */
  for (int k = 0; k < 12 && !g_capture_name[0]; k++) {
    const uint8_t *c = px + ((size_t)(h - 1 - k) * w + w / 2) * 4;
    const uint8_t *l = px + ((size_t)(h - 1 - k) * w + 8) * 4;
    debugPrintf("[capture] top row %2d: centre %02x%02x%02x, left %02x%02x%02x\n", k, c[0], c[1],
                c[2], l[0], l[1], l[2]);
  }
  for (int k = 0; k < 6 && !g_capture_name[0]; k++) {
    const uint8_t *c = px + ((size_t)(h * 3 / 4) * w + (w - 1 - k)) * 4;
    debugPrintf("[capture] right column %d (at 1/4 height): %02x%02x%02x\n", k, c[0], c[1], c[2]);
  }

  char path[300];
  FILE *f = NULL;
  if (g_capture_name[0]) {
    snprintf(path, sizeof path, "%s/test/%s.bmp", dcr_game_root(), g_capture_name);
    g_capture_name[0] = 0;
    f = fopen(path, "wb");
  }
  for (int n = 1; n < 1000 && !f; n++) {
    snprintf(path, sizeof path, "%s/capture-%03d.bmp", dcr_game_root(), n);
    FILE *probe = fopen(path, "rb");
    if (probe) {
      fclose(probe);
      continue;
    }
    f = fopen(path, "wb");
  }
  if (f) {
    const uint32_t row = (uint32_t)w * 3, size = 54 + row * (uint32_t)h;
    uint8_t hdr[54] = {'B', 'M'};
    put_le(hdr + 2, size, 4);
    put_le(hdr + 10, 54, 4);
    put_le(hdr + 14, 40, 4);
    put_le(hdr + 18, (uint32_t)w, 4);
    put_le(hdr + 22, (uint32_t)h, 4);
    put_le(hdr + 26, 1, 2);
    put_le(hdr + 28, 24, 2);
    put_le(hdr + 34, row * (uint32_t)h, 4);
    fwrite(hdr, 1, sizeof hdr, f);
    uint8_t *line = malloc(row);
    for (int y = 0; line && y < h; y++) {
      const uint8_t *s = px + (size_t)y * w * 4;
      for (int x = 0; x < w; x++) {
        line[x * 3 + 0] = s[x * 4 + 2];
        line[x * 3 + 1] = s[x * 4 + 1];
        line[x * 3 + 2] = s[x * 4 + 0];
      }
      fwrite(line, 1, row, f);
    }
    free(line);
    fclose(f);
    debugPrintf("[capture] frame saved to %s (%dx%d)\n", path, w, h);
  } else {
    debugPrintf("[capture] could not create a capture file in %s\n", dcr_game_root());
  }
  free(px);
  return 1;
}

void (*dcr_frame_hook)(void);
void (*dcr_present_hook)(void);

/* A presented frame is where the engine's frame ends (its render call, then
 * this), and the next one begins. */
EGLBoolean b_eglSwapBuffers(EGLDisplay d, EGLSurface s) {
  if (dcr_present_hook)
    dcr_present_hook();
  if (g_capture_req) { /* under the emulator: up to RT_CAPTURE_TRIES frames for one not all black */
    if (capture_frame(dcr_is_emulator() && g_capture_req < RT_CAPTURE_TRIES) ||
        ++g_capture_req > RT_CAPTURE_TRIES)
      g_capture_req = 0;
  }
  port_gl_before_swap();
  EGLBoolean r = eglSwapBuffers(d, s);
  g_frames++;
  if (g_frames == 1 || !r)
    debugPrintf("[egl] eglSwapBuffers #%lu -> %d\n", (unsigned long)g_frames, r);
  rt_saltynx_present(); /* Status Monitor's FPS / RES (rt_saltynx.c) */
  port_gl_after_swap(g_frames);
#if RT_GL_SWAP_ENDS_FRAME
  dcr_boost_frame_end(g_frames);
  dcr_boost_frame_begin();
#endif
  if (dcr_frame_hook)
    dcr_frame_hook();
  return r;
}

EGLDisplay b_eglGetCurrentDisplay(void) { return eglGetCurrentDisplay(); }
EGLBoolean b_eglQueryContext(EGLDisplay d, EGLContext c, EGLint a, EGLint *v) {
  for (int i = 0; i < MAX_CONTEXTS && v; i++) {
    if (!c || g_ctxs[i].ctx != c)
      continue;
    if (a == EGL_CONTEXT_CLIENT_VERSION)
      *v = g_ctxs[i].ver;
    else if (a == EGL_CONFIG_ID)
      return eglGetConfigAttrib(d, g_ctxs[i].cfg, EGL_CONFIG_ID, v);
    else if (a == EGL_CONTEXT_CLIENT_TYPE)
      *v = EGL_OPENGL_ES_API;
    else if (a == EGL_RENDER_BUFFER)
      *v = EGL_BACK_BUFFER;
    else
      return EGL_FALSE;
    return EGL_TRUE;
  }
  return EGL_FALSE;
}

__eglMustCastToProperFunctionPointerType b_eglGetProcAddress(const char *name) {
  return (__eglMustCastToProperFunctionPointerType)dcr_gl_lookup(name);
}

#define G(n) {#n, (uintptr_t)b_##n}
static const struct { const char *name; uintptr_t fn; } g_egl[] = {
    G(eglGetDisplay), G(eglInitialize), G(eglTerminate), G(eglGetError), G(eglQueryString),
    G(eglChooseConfig), G(eglGetConfigAttrib), G(eglCreateContext), G(eglDestroyContext),
    G(eglCreateWindowSurface), G(eglCreatePbufferSurface), G(eglDestroySurface),
    G(eglMakeCurrent), G(eglGetCurrentContext), G(eglGetCurrentSurface), G(eglQuerySurface),
    G(eglSwapInterval), G(eglSwapBuffers), G(eglGetProcAddress), G(eglGetCurrentDisplay),
    G(eglQueryContext),
};

#if RT_GL_CHECK
/* ------------------------------------------------------------ GL checks
 * The calls that make textures, renderbuffers and framebuffers, checked: one
 * that raises a GL error, or a framebuffer left incomplete, is logged with
 * its arguments and caller (the first 64). What the game asks of the GL that
 * Mesa cannot do shows up here instead of as a crash in a later draw. They
 * wrap the port's wrapper, if it has one (port_gl_wrap). */
static int g_glcheck_budget = 64;
static void (*r_glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
static void (*r_glCompressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
static void (*r_glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
static void (*r_glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
static void (*r_glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
static GLenum (*r_glCheckFramebufferStatus)(GLenum);

static void gl_check(const char *what, unsigned a, unsigned b, unsigned c, unsigned d, unsigned e, void *from) {
  GLenum err = glGetError();
  if (err != GL_NO_ERROR && g_glcheck_budget > 0) {
    g_glcheck_budget--;
    debugPrintf("[gl] %s(0x%x, 0x%x, %u, %u, 0x%x) -> error 0x%x (from %p)\n", what, a, b, c, d, e,
                err, from);
  }
}

static void w_glTexImage2D(GLenum t, GLint lvl, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum fmt,
                           GLenum type, const void *px) {
  r_glTexImage2D(t, lvl, ifmt, w, h, border, fmt, type, px);
  gl_check("glTexImage2D", (unsigned)ifmt, fmt, (unsigned)w, (unsigned)h, type, __builtin_return_address(0));
}

/* Test aid: with a file ".dump_textures" in the game folder, compressed
 * uploads of 1024 x 1024 or more are written there as tex-NNN-WxH-FMT.bin
 * (the first 64). */
static void dump_texture(GLenum ifmt, GLsizei w, GLsizei h, GLsizei size, const void *d) {
  static int state, n;
  if (!state) {
    char p[300];
    snprintf(p, sizeof p, "%s/.dump_textures", dcr_game_root());
    FILE *f = fopen(p, "r");
    state = f ? 1 : -1;
    if (f)
      fclose(f);
  }
  if (state < 0 || w * h < 1024 * 1024 || n >= 64 || !d)
    return;
  char p[320];
  snprintf(p, sizeof p, "%s/tex-%03d-%dx%d-%x.bin", dcr_game_root(), n++, (int)w, (int)h, (unsigned)ifmt);
  FILE *f = fopen(p, "wb");
  if (f) {
    fwrite(d, 1, (size_t)size, f);
    fclose(f);
  }
}

static void w_glCompressedTexImage2D(GLenum t, GLint lvl, GLenum ifmt, GLsizei w, GLsizei h, GLint border,
                                     GLsizei size, const void *d) {
  if (lvl == 0)
    dump_texture(ifmt, w, h, size, d);
  r_glCompressedTexImage2D(t, lvl, ifmt, w, h, border, size, d);
  gl_check("glCompressedTexImage2D", ifmt, (unsigned)lvl, (unsigned)w, (unsigned)h, (unsigned)size,
           __builtin_return_address(0));
}
static void w_glRenderbufferStorage(GLenum t, GLenum ifmt, GLsizei w, GLsizei h) {
  r_glRenderbufferStorage(t, ifmt, w, h);
  gl_check("glRenderbufferStorage", ifmt, 0, (unsigned)w, (unsigned)h, 0, __builtin_return_address(0));
}
static void w_glFramebufferTexture2D(GLenum t, GLenum att, GLenum tt, GLuint tex, GLint lvl) {
  r_glFramebufferTexture2D(t, att, tt, tex, lvl);
  gl_check("glFramebufferTexture2D", att, tt, tex, (unsigned)lvl, 0, __builtin_return_address(0));
}
static void w_glFramebufferRenderbuffer(GLenum t, GLenum att, GLenum rt, GLuint rb) {
  r_glFramebufferRenderbuffer(t, att, rt, rb);
  gl_check("glFramebufferRenderbuffer", att, rt, rb, 0, 0, __builtin_return_address(0));
}
static GLenum w_glCheckFramebufferStatus(GLenum t) {
  GLenum st = r_glCheckFramebufferStatus(t);
  if (st != GL_FRAMEBUFFER_COMPLETE && g_glcheck_budget > 0) {
    g_glcheck_budget--;
    GLint fbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    debugPrintf("[gl] framebuffer %d incomplete: 0x%x (from %p)\n", (int)fbo, st, __builtin_return_address(0));
  }
  return st;
}

static uintptr_t gl_checked(const char *name, uintptr_t real) {
#define W(fn)                            \
  if (!strcmp(name, #fn)) {              \
    r_##fn = (void *)real;               \
    return real ? (uintptr_t)w_##fn : 0; \
  }
  W(glTexImage2D) W(glCompressedTexImage2D) W(glRenderbufferStorage) W(glFramebufferTexture2D)
  W(glFramebufferRenderbuffer) W(glCheckFramebufferStatus)
#undef W
  return real;
}
#endif /* RT_GL_CHECK */
uintptr_t dcr_gl_lookup(const char *name) {
  if (!name)
    return 0;
  for (unsigned i = 0; i < sizeof g_egl / sizeof g_egl[0]; i++)
    if (!strcmp(g_egl[i].name, name))
      return g_egl[i].fn;
  if (name[0] == 'g' && name[1] == 'l') {
    uintptr_t real = (uintptr_t)dkgl_get_proc(name);
    uintptr_t wrap = port_gl_wrap(name, real);
    if (wrap)
      real = wrap;
#if RT_GL_CHECK
    real = gl_checked(name, real);
#endif
    return real;
  }
  if (name[0] == 'e' && name[1] == 'g' && name[2] == 'l')
    return (uintptr_t)dkgl_get_proc(name); /* EGL extensions dkgl implements */
  return 0;
}

/* ------------------------------------------------------------ self-test
 * Proves the graphics stack before the game touches it: EGL on the default
 * window, a GLSL program (dkgl's GLSL ES 1.00 -> 3.20 rewrite and uam), a
 * draw, a read-back of the drawn pixel, and presents. Then everything is torn
 * down so the game starts from a clean EGL. */
static GLuint compile(GLenum type, const char *src) {
  GLuint sh = glCreateShader(type);
  glShaderSource(sh, 1, &src, NULL);
  glCompileShader(sh);
  GLint ok = 0;
  glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[512] = "";
    glGetShaderInfoLog(sh, sizeof log, NULL, log);
    debugPrintf("[gl-test] shader compile failed: %s\n", log);
  }
  return sh;
}

/* Textures the way Mesa picks their formats from an UNSIZED internal format:
 * a GL_RGBA/GL_UNSIGNED_BYTE upload, and sampling an incomplete texture
 * (Mesa substitutes its fallback texture, itself GL_RGBA/GL_UNSIGNED_BYTE).
 * Both go through st_choose_matching_format, which crashed when
 * mesa_format was a 16-bit short enum (hardware 2026-09-24, a game's first
 * textured frame; fixed in mesa32 099a02a3, "AArch32: don't depend on
 * int-sized enums"). */
static void draw_textured(GLuint prog, GLuint tex, uint8_t px[4]) {
  static const GLfloat full[] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
  glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(prog);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, tex);
  glUniform1i(glGetUniformLocation(prog, "t"), 0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, full);
  glEnableVertexAttribArray(0);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glReadPixels(RT_SCREEN_W / 2, RT_SCREEN_H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
}

static int texture_test(EGLDisplay d, EGLSurface surf) {
  GLuint prog = glCreateProgram();
  glAttachShader(prog, compile(GL_VERTEX_SHADER,
                               "attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }"));
  glAttachShader(prog, compile(GL_FRAGMENT_SHADER,
                               "precision mediump float; uniform sampler2D t;"
                               "void main() { gl_FragColor = texture2D(t, vec2(0.5)); }"));
  glBindAttribLocation(prog, 0, "p");
  glLinkProgram(prog);
  static const uint8_t texel[4] = {0x20, 0x80, 0xe0, 0xff};
  GLuint tex[2];
  glGenTextures(2, tex);
  /* complete: one level, no mipmap filter */
  glBindTexture(GL_TEXTURE_2D, tex[0]);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  /* incomplete: the default filter wants mipmaps it does not have */
  glBindTexture(GL_TEXTURE_2D, tex[1]);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
  uint8_t a[4] = {0}, b[4] = {0};
  draw_textured(prog, tex[0], a);
  draw_textured(prog, tex[1], b);
  eglSwapBuffers(d, surf);
  int ok = a[0] == 0x20 && a[1] == 0x80 && a[2] == 0xe0 && b[0] == 0 && b[1] == 0 && b[2] == 0;
  debugPrintf("[gl-test] textures: unsized RGBA upload -> %02x%02x%02x (want 2080e0), incomplete "
              "texture -> %02x%02x%02x (want 000000): %s\n",
              a[0], a[1], a[2], b[0], b[1], b[2], ok ? "OK" : "FAILED");
  glDeleteTextures(2, tex);
  glDeleteProgram(prog);
  return ok;
}

int dcr_gl_selftest(void) {
  /* The window goes to EGL for good (see log_console_close): the rest of the
   * boot log is on the SD card only, and the test frame stays on screen until
   * the game's first frame replaces it. */
  if (log_console_active())
    debugPrintf("[gl-test] the screen now belongs to EGL: the rest of the boot log "
                "is in debug.log only\n");
  log_console_close();
  dcr_window_prepare();
  EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLint maj = 0, min = 0, n = 0;
  int ok = 0;
  if (!eglInitialize(d, &maj, &min)) {
    debugPrintf("[gl-test] eglInitialize failed 0x%x\n", eglGetError());
    goto out;
  }
  eglBindAPI(EGL_OPENGL_ES_API);
  static const EGLint cfg_attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8,
                                     EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24,
                                     EGL_NONE};
  EGLConfig cfg;
  if (!eglChooseConfig(d, cfg_attrs, &cfg, 1, &n) || n < 1) {
    debugPrintf("[gl-test] no config (0x%x)\n", eglGetError());
    goto term;
  }
  EGLSurface surf = eglCreateWindowSurface(d, cfg, (EGLNativeWindowType)nwindowGetDefault(), NULL);
  static const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  EGLContext ctx = eglCreateContext(d, cfg, EGL_NO_CONTEXT, ctx_attrs);
  if (!surf || !ctx || !eglMakeCurrent(d, surf, surf, ctx)) {
    debugPrintf("[gl-test] surface %p / context %p / make-current failed (0x%x)\n", surf, ctx,
                eglGetError());
    goto term;
  }
  debugPrintf("[gl-test] %s | %s | %s\n", (const char *)glGetString(GL_VENDOR),
              (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));

  GLuint prog = glCreateProgram();
  glAttachShader(prog, compile(GL_VERTEX_SHADER,
                               "attribute vec2 p; void main() { gl_Position = vec4(p, 0.0, 1.0); }"));
  glAttachShader(prog, compile(GL_FRAGMENT_SHADER,
                               "precision mediump float; uniform vec4 c;"
                               "void main() { gl_FragColor = c; }"));
  glBindAttribLocation(prog, 0, "p");
  glLinkProgram(prog);
  GLint linked = 0;
  glGetProgramiv(prog, GL_LINK_STATUS, &linked);
  static const GLfloat tri[] = {-0.8f, -0.8f, 0.8f, -0.8f, 0.0f, 0.8f};
  uint8_t px[4] = {0};
  for (int f = 0; f < 60; f++) {
    glViewport(0, 0, RT_SCREEN_W, RT_SCREEN_H);
    glClearColor(0.05f, 0.1f + 0.3f * (float)f / 60.0f, 0.2f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(prog);
    glUniform4f(glGetUniformLocation(prog, "c"), 1.0f, 0.8f, 0.0f, 1.0f);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (f == 59)
      glReadPixels(RT_SCREEN_W / 2, RT_SCREEN_H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    eglSwapBuffers(d, surf);
  }
  ok = linked && px[0] > 200 && px[1] > 150 && px[2] < 60;
  debugPrintf("[gl-test] program %s, centre pixel %02x%02x%02x: %s\n", linked ? "linked" : "NOT linked",
              px[0], px[1], px[2], ok ? "OK (triangle drawn)" : "FAILED");
  glDeleteProgram(prog);
  if (ok)
    ok = texture_test(d, surf);
  eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroyContext(d, ctx);
  eglDestroySurface(d, surf);
term:
  eglTerminate(d);
out:
  return ok;
}

#endif /* DCR_GL_DKGL */
