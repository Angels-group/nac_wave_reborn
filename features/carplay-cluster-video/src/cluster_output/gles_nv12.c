/*
 * gles_nv12.c — GLES2 NV12 -> RGB full-viewport draw.
 *
 * The Y plane goes in one single-channel texture (GL_LUMINANCE), the
 * interleaved CbCr plane in one two-channel texture (GL_LUMINANCE_ALPHA, so
 * Cb lands in the sample's .r/.luminance and Cr in .a). The fragment shader
 * does the BT.601 limited-range conversion. This is the conventional way to
 * show NV12 on GLES2 without any extension.
 *
 * Written from the standard technique; NOT run on hardware.
 */

#include "gles_nv12.h"

#include <stdlib.h>
#include <string.h>

#include <GLES2/gl2.h>

struct GlesNv12 {
    GLuint prog;
    GLuint tex_y;
    GLuint tex_uv;
    GLuint vbo;
    GLint a_pos;
    GLint a_uv;
    GLint u_tex_y;
    GLint u_tex_uv;
    int tex_w;   /* current texture width (stride) */
    int tex_h;   /* current texture height */
};

static const char *VERT_SRC =
    "attribute vec2 a_pos;\n"
    "attribute vec2 a_uv;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "  v_uv = a_uv;\n"
    "  gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "}\n";

/* BT.601 limited range NV12 -> RGB. */
static const char *FRAG_SRC =
    "precision mediump float;\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D u_tex_y;\n"
    "uniform sampler2D u_tex_uv;\n"
    "void main() {\n"
    "  float y = texture2D(u_tex_y, v_uv).r;\n"
    "  vec2 uv = texture2D(u_tex_uv, v_uv).ra;\n"
    "  float Y = (y - 0.0625) * 1.164;\n"
    "  float Cb = uv.x - 0.5;\n"
    "  float Cr = uv.y - 0.5;\n"
    "  float r = Y + 1.596 * Cr;\n"
    "  float g = Y - 0.391 * Cb - 0.813 * Cr;\n"
    "  float b = Y + 2.018 * Cb;\n"
    "  gl_FragColor = vec4(r, g, b, 1.0);\n"
    "}\n";

static GLuint compile_shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    if (!s) {
        return 0;
    }
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint link_program(void)
{
    GLuint vs = compile_shader(GL_VERTEX_SHADER, VERT_SRC);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, FRAG_SRC);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

GlesNv12 *gles_nv12_create(void)
{
    GlesNv12 *r = calloc(1, sizeof(*r));
    if (!r) {
        return NULL;
    }

    r->prog = link_program();
    if (!r->prog) {
        free(r);
        return NULL;
    }

    r->a_pos = glGetAttribLocation(r->prog, "a_pos");
    r->a_uv = glGetAttribLocation(r->prog, "a_uv");
    r->u_tex_y = glGetUniformLocation(r->prog, "u_tex_y");
    r->u_tex_uv = glGetUniformLocation(r->prog, "u_tex_uv");

    glGenTextures(1, &r->tex_y);
    glGenTextures(1, &r->tex_uv);
    for (int i = 0; i < 2; i++) {
        glBindTexture(GL_TEXTURE_2D, i == 0 ? r->tex_y : r->tex_uv);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }

    /* Full-screen quad: pos.xy in clip space, uv.xy in texture space.
     * Texture v is flipped so the frame is upright (NV12 is top-down). */
    static const GLfloat quad[] = {
        /* x     y     u     v */
        -1.f, -1.f, 0.f, 1.f,
         1.f, -1.f, 1.f, 1.f,
        -1.f,  1.f, 0.f, 0.f,
         1.f,  1.f, 1.f, 0.f,
    };
    glGenBuffers(1, &r->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);

    return r;
}

static void ensure_tex_storage(GlesNv12 *r, int stride, int height)
{
    if (r->tex_w == stride && r->tex_h == height) {
        return;
    }
    r->tex_w = stride;
    r->tex_h = height;

    glBindTexture(GL_TEXTURE_2D, r->tex_y);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, stride, height, 0,
                 GL_LUMINANCE, GL_UNSIGNED_BYTE, NULL);

    /* CbCr is half-height, interleaved: width = stride/2 LA texels per row. */
    glBindTexture(GL_TEXTURE_2D, r->tex_uv);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, stride / 2, height / 2, 0,
                 GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, NULL);
}

int gles_nv12_draw(GlesNv12 *r,
                   const unsigned char *y, const unsigned char *uv,
                   int width, int height, int stride,
                   int vp_width, int vp_height)
{
    if (!r || !y || !uv || width <= 0 || height <= 0 || stride < width) {
        return 1;
    }

    ensure_tex_storage(r, stride, height);

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    glBindTexture(GL_TEXTURE_2D, r->tex_y);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, stride, height,
                    GL_LUMINANCE, GL_UNSIGNED_BYTE, y);

    glBindTexture(GL_TEXTURE_2D, r->tex_uv);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, stride / 2, height / 2,
                    GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, uv);

    glViewport(0, 0, vp_width, vp_height);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);

    glUseProgram(r->prog);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, r->tex_y);
    glUniform1i(r->u_tex_y, 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, r->tex_uv);
    glUniform1i(r->u_tex_uv, 1);

    glBindBuffer(GL_ARRAY_BUFFER, r->vbo);
    glEnableVertexAttribArray((GLuint)r->a_pos);
    glVertexAttribPointer((GLuint)r->a_pos, 2, GL_FLOAT, GL_FALSE,
                          4 * sizeof(GLfloat), (const void *)0);
    glEnableVertexAttribArray((GLuint)r->a_uv);
    glVertexAttribPointer((GLuint)r->a_uv, 2, GL_FLOAT, GL_FALSE,
                          4 * sizeof(GLfloat), (const void *)(2 * sizeof(GLfloat)));

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    glDisableVertexAttribArray((GLuint)r->a_pos);
    glDisableVertexAttribArray((GLuint)r->a_uv);

    return glGetError() == GL_NO_ERROR ? 0 : 1;
}

void gles_nv12_destroy(GlesNv12 *r)
{
    if (!r) {
        return;
    }
    if (r->vbo) glDeleteBuffers(1, &r->vbo);
    if (r->tex_y) glDeleteTextures(1, &r->tex_y);
    if (r->tex_uv) glDeleteTextures(1, &r->tex_uv);
    if (r->prog) glDeleteProgram(r->prog);
    free(r);
}
