/*
 * virgltest.exe -- checks hardware rendering through viogpu7's GL escapes
 * (viogpu7/viogpu7_gl.h): reports the host's virgl capsets, then clears a
 * 64x64 render target on the host GPU, draws two triangles over its left
 * half with TGSI shaders, reads the pixels back and checks them. Writes
 * logs\virgltest.log next to the executable. No C runtime.
 *
 * This work is licensed under the terms of the BSD 3-Clause License. See
 * the LICENSE file in the top-level directory.
 * SPDX-License-Identifier: BSD-3-Clause
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../../viogpu7/viogpu7_gl.h"

int _fltused = 0;
#pragma function(memset, memcpy)
void *__cdecl memset(void *d, int c, size_t n) { __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return d; }
void *__cdecl memcpy(void *d, const void *s, size_t n) { __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory"); return d; }

static HANDLE g_log;
static void L(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(buf, fmt, ap);
    va_end(ap);
    buf[n++] = '\r';
    buf[n++] = '\n';
    DWORD w;
    WriteFile(g_log, buf, n, &w, NULL);
}

/* ---- D3DKMT ---- */
typedef struct { HDC hDc; UINT hAdapter; LUID AdapterLuid; UINT VidPnSourceId; } KMT_OPENHDC;
typedef struct { UINT hAdapter; UINT hDevice; UINT Type; UINT Flags; void *pData; UINT Size; UINT hContext; } KMT_ESCAPE;
static LONG(APIENTRY *g_escape)(KMT_ESCAPE *);
static UINT g_adapter;

static LONG gl(void *req, UINT size)
{
    KMT_ESCAPE e;
    memset(&e, 0, sizeof(e));
    e.hAdapter = g_adapter;
    e.pData = req;
    e.Size = size;
    ((V7GL_HDR *)req)->Magic = V7GL_MAGIC;
    LONG st = g_escape(&e);
    return st < 0 ? st : ((V7GL_HDR *)req)->Status;
}

/* ---- virgl encoding (virglrenderer's virgl_protocol.h, MIT) ---- */
#define CMD0(cmd, obj, len) ((cmd) | ((obj) << 8) | ((len) << 16))
enum { CCMD_CREATE_OBJECT = 1, CCMD_BIND_OBJECT, CCMD_DESTROY_OBJECT, CCMD_SET_VIEWPORT_STATE,
       CCMD_SET_FRAMEBUFFER_STATE, CCMD_SET_VERTEX_BUFFERS, CCMD_CLEAR, CCMD_DRAW_VBO,
       CCMD_SET_SUB_CTX = 28, CCMD_CREATE_SUB_CTX = 29, CCMD_BIND_SHADER = 31 };
enum { OBJ_BLEND = 1, OBJ_RASTERIZER, OBJ_DSA, OBJ_SHADER, OBJ_VERTEX_ELEMENTS, OBJ_SURFACE = 8 };
#define FMT_B8G8R8A8_UNORM 1
#define FMT_R32G32B32A32_FLOAT 31
#define FMT_R8_UNORM 64
#define BIND_RENDER_TARGET (1u << 1)
#define BIND_SAMPLER_VIEW (1u << 3)
#define BIND_VERTEX_BUFFER (1u << 4)
#define PIPE_BUFFER 0
#define PIPE_TEXTURE_2D 2
#define PIPE_CLEAR_COLOR0 (1u << 2)
#define PIPE_PRIM_TRIANGLES 4
#define PIPE_SHADER_VERTEX 0
#define PIPE_SHADER_FRAGMENT 1

static union { V7GL_SUBMIT s; UCHAR b[16384]; } g_sub;
static UINT g_n;
static void D(UINT v) { g_sub.s.Cmd[g_n++] = v; }
static void F(float f) { union { float f; UINT u; } x; x.f = f; D(x.u); }
static LONG flush(UINT ctx, const char *what)
{
    g_sub.s.Hdr.Op = V7GL_OP_SUBMIT;
    g_sub.s.CtxId = ctx;
    g_sub.s.Dwords = g_n;
    LONG st = gl(&g_sub, FIELD_OFFSET(V7GL_SUBMIT, Cmd) + g_n * 4);
    L("submit %s: %u dwords -> 0x%08x", what, g_n, st);
    g_n = 0;
    return st;
}
static void shader(UINT handle, UINT type, const char *text)
{
    UINT len = lstrlenA(text) + 1, dw = (len + 3) / 4;
    D(CMD0(CCMD_CREATE_OBJECT, OBJ_SHADER, 5 + dw));
    D(handle);
    D(type);
    D(len);  /* OFFSET: the full length, no continuation */
    D(300);  /* NUM_TOKENS: room for the parsed shader */
    D(0);    /* no stream output */
    UINT w = 0;
    for (UINT i = 0; i < dw * 4; i++)
    {
        UINT c = i < len ? (UCHAR)text[i] : 0;
        w |= c << (8 * (i & 3));
        if ((i & 3) == 3) { D(w); w = 0; }
    }
}

static const char g_vs[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], GENERIC[0]\n"
    "MOV OUT[0], IN[0]\n"
    "MOV OUT[1], IN[1]\n"
    "END\n";
static const char g_fs[] =
    "FRAG\n"
    "PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n"
    "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
    "DCL OUT[0], COLOR\n"
    "MOV OUT[0], IN[0]\n"
    "END\n";

/* d3d9test's shaders as viogpu7um translates them (v7_shader_tgsi) */
static const char g_vs_umd[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL IN[1]\n"
    "DCL OUT[0], POSITION\n"
    "DCL OUT[1], COLOR[0]\n"
    "DCL OUT[2], COLOR[1]\n"
    "DCL OUT[3], GENERIC[0]\n"
    "DCL OUT[4], GENERIC[1]\n"
    "DCL CONST[0..0]\n"
    "DCL TEMP[0..14]\n"
    "DCL ADDR[0]\n"
    "IMM FLT32 { 2.0, 0.5, 0.0, 1.0 }\n"
    "MOV TEMP[13], IMM[0].zzzw\n"
    "MOV OUT[1], IMM[0].wwww\n"
    "MOV OUT[2], IMM[0].zzzz\n"
    "MOV TEMP[13], IN[0].xyzw\n"
    "MOV OUT[1], IN[1].xyzw\n"
    "MAD OUT[0].xy, CONST[0].xyyy, TEMP[13].wwww, TEMP[13].xyyy\n"
    "MAD OUT[0].z, TEMP[13].zzzz, IMM[0].xxxx, -TEMP[13].wwww\n"
    "MOV OUT[0].w, TEMP[13].wwww\n"
    "END\n";
static const char g_fs_umd[] =
    "FRAG\n"
    "PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 0\n"
    "DCL IN[0], COLOR[0], PERSPECTIVE\n"
    "DCL IN[1], COLOR[1], PERSPECTIVE\n"
    "DCL IN[2], GENERIC[0], PERSPECTIVE\n"
    "DCL IN[3], GENERIC[1], PERSPECTIVE\n"
    "DCL OUT[0], COLOR[0]\n" /* only the outputs written: Metal rejects unwritten ones */
    "DCL CONST[0..0]\n"
    "DCL TEMP[0..14]\n"
    "IMM FLT32 { 2.0, 0.5, 0.0, 1.0 }\n"
    "MOV OUT[0], IN[0].xyzw\n"
    "END\n";

static UINT res_create(UINT ctx, UINT target, UINT format, UINT bind, UINT w, UINT h, UINT backing)
{
    V7GL_RES r;
    memset(&r, 0, sizeof(r));
    r.Hdr.Op = V7GL_OP_RES_CREATE;
    r.CtxId = ctx;
    r.Target = target;
    r.Format = format;
    r.Bind = bind;
    r.Width = w;
    r.Height = h;
    r.BackingSize = backing;
    LONG st = gl(&r, sizeof(r));
    L("resource target %u format %u %ux%u -> 0x%08x id %u", target, format, w, h, st, r.ResId);
    return st ? 0 : r.ResId;
}

static union { V7GL_TRANSFER t; UCHAR b[sizeof(V7GL_TRANSFER) + 64 * 64 * 4]; } g_xfer;

void __cdecl entry(void)
{
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    while (n && path[n - 1] != '\\') n--;
    lstrcpyA(path + n, "logs\\virgltest.log");
    g_log = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);

    HMODULE gdi = LoadLibraryA("gdi32.dll");
    LONG(APIENTRY *open)(KMT_OPENHDC *) = (void *)GetProcAddress(gdi, "D3DKMTOpenAdapterFromHdc");
    g_escape = (void *)GetProcAddress(gdi, "D3DKMTEscape");
    KMT_OPENHDC o;
    memset(&o, 0, sizeof(o));
    o.hDc = GetDC(NULL);
    LONG st = open ? open(&o) : -1;
    g_adapter = o.hAdapter;
    L("open adapter 0x%08x", st);
    if (st || !g_escape) ExitProcess(1);

    static V7GL_INFO info;
    info.Hdr.Op = V7GL_OP_INFO;
    info.CapsId = 2; /* VIRTIO_GPU_CAPSET_VIRGL2 */
    info.CapsVersion = 2;
    st = gl(&info, sizeof(info));
    L("info 0x%08x host features %08x%08x guest %08x%08x virgl %u capsets %u", st,
      (UINT)(info.HostFeatures >> 32), (UINT)info.HostFeatures, (UINT)(info.GuestFeatures >> 32),
      (UINT)info.GuestFeatures, info.Virgl, info.NumCapsets);
    for (UINT i = 0; i < info.NumCapsets && i < V7GL_MAX_CAPSETS; i++)
        L("  capset id %u max version %u max size %u", info.Capsets[i].Id, info.Capsets[i].MaxVersion,
          info.Capsets[i].MaxSize);
    if (info.CapsSize >= 300)
    {
        const UINT *c = (const UINT *)info.Caps;
        /* virgl_caps_v1: max_version, 4 x 16-dword format masks, bool set, glsl_level, ... */
        L("  caps: max_version %u glsl_level %u max_render_targets %u max_samples %u", c[0], c[66], c[70], c[71]);
    }
    if (st || !info.Virgl)
    {
        L("no virgl: run the VM with virtio-vga-gl");
        ExitProcess(2);
    }

    V7GL_CTX ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.Hdr.Op = V7GL_OP_CTX_CREATE;
    st = gl(&ctx, sizeof(ctx));
    L("context 0x%08x id %u", st, ctx.CtxId);
    UINT c = ctx.CtxId;

    UINT rt = res_create(c, PIPE_TEXTURE_2D, FMT_B8G8R8A8_UNORM, BIND_RENDER_TARGET | BIND_SAMPLER_VIEW, 64, 64, 64 * 64 * 4);
    static const float verts[6][8] = {
        {-1, -1, 0, 1, 1, 0, 0, 1}, {0, -1, 0, 1, 1, 0, 0, 1}, {-1, 1, 0, 1, 1, 0, 0, 1},
        {0, -1, 0, 1, 1, 0, 0, 1},  {0, 1, 0, 1, 1, 0, 0, 1},  {-1, 1, 0, 1, 1, 0, 0, 1}};
    UINT vb = res_create(c, PIPE_BUFFER, FMT_R8_UNORM, BIND_VERTEX_BUFFER, sizeof(verts), 1, 4096);
    if (!rt || !vb) ExitProcess(3);

    /* vertex data -> host */
    memset(&g_xfer, 0, sizeof(g_xfer));
    g_xfer.t.Hdr.Op = V7GL_OP_TRANSFER;
    g_xfer.t.CtxId = c;
    g_xfer.t.ResId = vb;
    g_xfer.t.ToHost = 1;
    g_xfer.t.W = sizeof(verts);
    g_xfer.t.H = 1;
    g_xfer.t.D = 1;
    g_xfer.t.DataSize = sizeof(verts);
    memcpy(g_xfer.t.Data, verts, sizeof(verts));
    st = gl(&g_xfer, FIELD_OFFSET(V7GL_TRANSFER, Data) + sizeof(verts));
    L("upload vertices 0x%08x", st);

    /* Clear */
    D(CMD0(CCMD_CREATE_SUB_CTX, 0, 1)); D(1);
    D(CMD0(CCMD_SET_SUB_CTX, 0, 1)); D(1);
    D(CMD0(CCMD_CREATE_OBJECT, OBJ_SURFACE, 5)); D(1); D(rt); D(FMT_B8G8R8A8_UNORM); D(0); D(0);
    D(CMD0(CCMD_SET_FRAMEBUFFER_STATE, 0, 3)); D(1); D(0); D(1);
    D(CMD0(CCMD_CLEAR, 0, 8)); D(PIPE_CLEAR_COLOR0); F(0.0f); F(0.5f); F(1.0f); F(1.0f); D(0); D(0x3ff00000); D(0);
    flush(c, "clear");

    /* Draw: states, shaders, vertex layout, two triangles */
    D(CMD0(CCMD_CREATE_OBJECT, OBJ_BLEND, 11)); D(2); D(0); D(0); D(0xfu << 27);
    for (int i = 1; i < 8; i++) D(0);
    D(CMD0(CCMD_BIND_OBJECT, OBJ_BLEND, 1)); D(2);
    D(CMD0(CCMD_CREATE_OBJECT, OBJ_DSA, 5)); D(3); D(0); D(0); D(0); D(0);
    D(CMD0(CCMD_BIND_OBJECT, OBJ_DSA, 1)); D(3);
    D(CMD0(CCMD_CREATE_OBJECT, OBJ_RASTERIZER, 9)); D(4); D((1u << 1) | (1u << 29)); F(1.0f); D(0); D(0); F(1.0f); D(0); D(0); D(0);
    D(CMD0(CCMD_BIND_OBJECT, OBJ_RASTERIZER, 1)); D(4);
    shader(5, PIPE_SHADER_VERTEX, g_vs);
    shader(6, PIPE_SHADER_FRAGMENT, g_fs);
    D(CMD0(CCMD_BIND_SHADER, 0, 2)); D(5); D(PIPE_SHADER_VERTEX);
    D(CMD0(CCMD_BIND_SHADER, 0, 2)); D(6); D(PIPE_SHADER_FRAGMENT);
    D(CMD0(CCMD_CREATE_OBJECT, OBJ_VERTEX_ELEMENTS, 9)); D(7);
    D(0); D(0); D(0); D(FMT_R32G32B32A32_FLOAT);
    D(16); D(0); D(0); D(FMT_R32G32B32A32_FLOAT);
    D(CMD0(CCMD_BIND_OBJECT, OBJ_VERTEX_ELEMENTS, 1)); D(7);
    D(CMD0(CCMD_SET_VERTEX_BUFFERS, 0, 3)); D(32); D(0); D(vb);
    D(CMD0(CCMD_SET_VIEWPORT_STATE, 0, 7)); D(0); F(32); F(32); F(0.5f); F(32); F(32); F(0.5f);
    D(CMD0(CCMD_DRAW_VBO, 0, 12)); D(0); D(6); D(PIPE_PRIM_TRIANGLES); D(0); D(1); D(0); D(0); D(0); D(0); D(0); D(5); D(0);
    flush(c, "draw");

    /* Read back */
    memset(&g_xfer, 0, sizeof(g_xfer));
    g_xfer.t.Hdr.Op = V7GL_OP_TRANSFER;
    g_xfer.t.CtxId = c;
    g_xfer.t.ResId = rt;
    g_xfer.t.W = 64;
    g_xfer.t.H = 64;
    g_xfer.t.D = 1;
    g_xfer.t.Stride = 64 * 4;
    g_xfer.t.DataSize = 64 * 64 * 4;
    st = gl(&g_xfer, sizeof(g_xfer));
    const UINT *px = (const UINT *)g_xfer.t.Data;
    UINT left = px[32 * 64 + 8], right = px[32 * 64 + 48];
    L("readback 0x%08x pixel(8,32)=%08x pixel(48,32)=%08x (expect ffff0000 ff0080ff or ff007fff)", st, left, right);
    BOOL ok = !st && left == 0xffff0000 && (right == 0xff0080ff || right == 0xff007fff);
    L(ok ? "RESULT: PASS -- the host GPU rendered it" : "RESULT: FAIL");

    /* Bisect what the UMD does differently. Each variant clears to blue,
     * draws red over the left half and reads back. */
    static const char *names[4] = {"A umd shaders", "B +inline upload", "C +rgba8 color", "D +umd raster/viewport/scissor"};
    UINT h = 100;
    for (int v = 0; v < 4; v++)
    {
        UINT vsH = h++, fsH = h++, veH = h++, rsH = h++;
        static const float pos[6][4] = {{-1, -1, 0, 1}, {0, -1, 0, 1}, {-1, 1, 0, 1}, {0, -1, 0, 1}, {0, 1, 0, 1}, {-1, 1, 0, 1}};
        struct { float p[4]; UINT c; } cv[6];
        for (int i = 0; i < 6; i++)
        {
            for (int k = 0; k < 4; k++) cv[i].p[k] = pos[i][k];
            cv[i].c = 0xFF0000FF; /* R,G,B,A bytes = ff,00,00,ff: red */
        }
        if (v == 3)
        {
            /* full-screen triangle; the scissor keeps the left half */
            float t[3][4] = {{-1, -1, 0.5f, 1}, {-1, 3, 0.5f, 1}, {3, -1, 0.5f, 1}};
            for (int i = 0; i < 3; i++) for (int k = 0; k < 4; k++) cv[i].p[k] = t[i][k];
        }
        D(CMD0(CCMD_CLEAR, 0, 8)); D(PIPE_CLEAR_COLOR0); F(0.0f); F(0.5f); F(1.0f); F(1.0f); D(0); D(0x3ff00000); D(0);
        shader(vsH, PIPE_SHADER_VERTEX, g_vs_umd);
        shader(fsH, PIPE_SHADER_FRAGMENT, g_fs_umd);
        D(CMD0(CCMD_BIND_SHADER, 0, 2)); D(vsH); D(PIPE_SHADER_VERTEX);
        D(CMD0(CCMD_BIND_SHADER, 0, 2)); D(fsH); D(PIPE_SHADER_FRAGMENT);
        D(CMD0(12 /* SET_CONSTANT_BUFFER */, 0, 6)); D(PIPE_SHADER_VERTEX); D(0); F(v == 3 ? 1.0f / 64 : 0); F(v == 3 ? -1.0f / 64 : 0); F(0); F(0);
        D(CMD0(CCMD_CREATE_OBJECT, OBJ_VERTEX_ELEMENTS, 9)); D(veH);
        if (v >= 2) { D(0); D(0); D(0); D(FMT_R32G32B32A32_FLOAT); D(16); D(0); D(0); D(67); }
        else { D(0); D(0); D(0); D(FMT_R32G32B32A32_FLOAT); D(16); D(0); D(0); D(67); }
        D(CMD0(CCMD_BIND_OBJECT, OBJ_VERTEX_ELEMENTS, 1)); D(veH);
        UINT stride = 20, n = v == 3 ? 3 : 6;
        if (v >= 1)
        {
            /* inline write into the vertex buffer */
            UINT dw = (n * stride + 3) / 4;
            D(CMD0(9 /* RESOURCE_INLINE_WRITE */, 0, 11 + dw)); D(vb); D(0); D(0); D(0); D(0); D(0); D(0); D(0); D(n * stride); D(1); D(1);
            const UINT *src = (const UINT *)cv;
            for (UINT i = 0; i < dw; i++) D(src[i]);
        }
        else
        {
            memset(&g_xfer, 0, sizeof(g_xfer));
            g_xfer.t.Hdr.Op = V7GL_OP_TRANSFER; g_xfer.t.CtxId = c; g_xfer.t.ResId = vb; g_xfer.t.ToHost = 1;
            g_xfer.t.W = n * stride; g_xfer.t.H = 1; g_xfer.t.D = 1; g_xfer.t.DataSize = n * stride;
            memcpy(g_xfer.t.Data, cv, n * stride);
            gl(&g_xfer, FIELD_OFFSET(V7GL_TRANSFER, Data) + n * stride);
        }
        D(CMD0(CCMD_SET_VERTEX_BUFFERS, 0, 3)); D(stride); D(0); D(vb);
        if (v == 3)
        {
            D(CMD0(CCMD_CREATE_OBJECT, OBJ_RASTERIZER, 9)); D(rsH);
            D((1u << 1) | (1u << 4) | (1u << 14) | (1u << 29)); F(1.0f); D(0); D(0); F(1.0f); D(0); D(0); D(0);
            D(CMD0(CCMD_BIND_OBJECT, OBJ_RASTERIZER, 1)); D(rsH);
            D(CMD0(15 /* SET_SCISSOR_STATE */, 0, 3)); D(0); D(0 | (0 << 16)); D(32 | (64u << 16));
            D(CMD0(CCMD_SET_VIEWPORT_STATE, 0, 7)); D(0); F(32); F(-32); F(0.5f); F(32); F(32); F(0.5f);
        }
        else
        {
            D(CMD0(CCMD_SET_VIEWPORT_STATE, 0, 7)); D(0); F(32); F(32); F(0.5f); F(32); F(32); F(0.5f);
        }
        D(CMD0(CCMD_DRAW_VBO, 0, 12)); D(0); D(n); D(PIPE_PRIM_TRIANGLES); D(0); D(1); D(0); D(0); D(0); D(0); D(0); D(n - 1); D(0);
        LONG sst = flush(c, names[v]);
        memset(&g_xfer, 0, sizeof(g_xfer));
        g_xfer.t.Hdr.Op = V7GL_OP_TRANSFER; g_xfer.t.CtxId = c; g_xfer.t.ResId = rt;
        g_xfer.t.W = 64; g_xfer.t.H = 64; g_xfer.t.D = 1; g_xfer.t.Stride = 256; g_xfer.t.DataSize = 64 * 64 * 4;
        LONG rst = gl(&g_xfer, sizeof(g_xfer));
        px = (const UINT *)g_xfer.t.Data;
        L("variant %s: submit 0x%08x readback 0x%08x pixel(8,32)=%08x pixel(48,32)=%08x -> %s", names[v], sst, rst,
          px[32 * 64 + 8], px[32 * 64 + 48], px[32 * 64 + 8] == 0xffff0000 ? "ok" : "BROKEN");
        /* back to test 1's rasterizer and viewport */
        D(CMD0(CCMD_BIND_OBJECT, OBJ_RASTERIZER, 1)); D(4);
    }
    ExitProcess(ok ? 0 : 4);
}
