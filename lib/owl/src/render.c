#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <gbm.h>
#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <wayland-server-protocol.h>

#ifndef GL_OES_EGL_image
#define GL_OES_EGL_image 1
typedef void *GLeglImageOES;
typedef void (*PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)(GLenum target, GLeglImageOES image);
#endif

typedef EGLImageKHR (*PFNEGLCREATEIMAGEKHRPROC)(EGLDisplay dpy, EGLContext ctx,
	EGLenum target, EGLClientBuffer buffer, const EGLint *attrib_list);
typedef EGLBoolean (*PFNEGLDESTROYIMAGEKHRPROC)(EGLDisplay dpy, EGLImageKHR image);
typedef EGLBoolean (*PFNEGLQUERYDMABUFFORMATSEXTPROC)(EGLDisplay dpy,
	EGLint max_formats, EGLint *formats, EGLint *num_formats);
typedef EGLBoolean (*PFNEGLQUERYDMABUFMODIFIERSEXTPROC)(EGLDisplay dpy,
	EGLint format, EGLint max_modifiers, EGLuint64KHR *modifiers,
	EGLBoolean *external_only, EGLint *num_modifiers);

static PFNEGLCREATEIMAGEKHRPROC eglCreateImageKHR;
static PFNEGLDESTROYIMAGEKHRPROC eglDestroyImageKHR;
static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC glEGLImageTargetTexture2DOES;
static PFNEGLQUERYDMABUFFORMATSEXTPROC eglQueryDmaBufFormatsEXT;
static PFNEGLQUERYDMABUFMODIFIERSEXTPROC eglQueryDmaBufModifiersEXT;


static const char *vertex_shader_source =
    "attribute vec2 position;\n"
    "attribute vec2 texcoord;\n"
    "varying vec2 v_texcoord;\n"
    "uniform vec2 screen_size;\n"
    "uniform vec2 surface_pos;\n"
    "uniform vec2 surface_size;\n"
    "uniform vec4 src_rect;\n"
    "void main() {\n"
    "    vec2 pos = position * surface_size + surface_pos;\n"
    "    vec2 normalized = (pos / screen_size) * 2.0 - 1.0;\n"
    "    normalized.y = -normalized.y;\n"
    "    gl_Position = vec4(normalized, 0.0, 1.0);\n"
    "    v_texcoord = texcoord * src_rect.zw + src_rect.xy;\n"
    "}\n";

static const char *fragment_shader_source =
    "precision mediump float;\n"
    "varying vec2 v_texcoord;\n"
    "uniform sampler2D texture0;\n"
    "void main() {\n"
    "    gl_FragColor = texture2D(texture0, v_texcoord);\n"
    "}\n";

static const char *solid_vertex_shader_source =
    "attribute vec2 position;\n"
    "uniform vec2 screen_size;\n"
    "uniform vec2 rect_pos;\n"
    "uniform vec2 rect_size;\n"
    "void main() {\n"
    "    vec2 pos = position * rect_size + rect_pos;\n"
    "    vec2 normalized = (pos / screen_size) * 2.0 - 1.0;\n"
    "    normalized.y = -normalized.y;\n"
    "    gl_Position = vec4(normalized, 0.0, 1.0);\n"
    "}\n";

static const char *solid_fragment_shader_source =
    "precision mediump float;\n"
    "uniform vec4 color;\n"
    "void main() {\n"
    "    gl_FragColor = color;\n"
    "}\n";

static GLuint shader_program = 0;
static GLint attr_position = -1;
static GLint attr_texcoord = -1;
static GLint uniform_screen_size = -1;
static GLint uniform_surface_pos = -1;
static GLint uniform_surface_size = -1;
static GLint uniform_texture = -1;
static GLint uniform_src_rect = -1;

static GLuint solid_shader_program = 0;
static GLint solid_attr_position = -1;
static GLint solid_uniform_screen_size = -1;
static GLint solid_uniform_rect_pos = -1;
static GLint solid_uniform_rect_size = -1;
static GLint solid_uniform_color = -1;

static GLuint quad_vbo = 0;

static float quad_vertices[] = {
    0.0f, 0.0f, 0.0f, 0.0f,
    1.0f, 0.0f, 1.0f, 0.0f,
    0.0f, 1.0f, 0.0f, 1.0f,
    1.0f, 1.0f, 1.0f, 1.0f,
};

static GLuint compile_shader(GLenum type, const char *source) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);

    GLint status;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
        char log[512];
        glGetShaderInfoLog(shader, sizeof(log), NULL, log);
        fprintf(stderr, "owl: shader compile error: %s\n", log);
        glDeleteShader(shader);
        return 0;
    }

    return shader;
}

static bool init_shaders(void) {
    GLuint vertex_shader = compile_shader(GL_VERTEX_SHADER, vertex_shader_source);
    if (!vertex_shader) {
        return false;
    }

    GLuint fragment_shader = compile_shader(GL_FRAGMENT_SHADER, fragment_shader_source);
    if (!fragment_shader) {
        glDeleteShader(vertex_shader);
        return false;
    }

    shader_program = glCreateProgram();
    glAttachShader(shader_program, vertex_shader);
    glAttachShader(shader_program, fragment_shader);
    glLinkProgram(shader_program);

    glDeleteShader(vertex_shader);
    glDeleteShader(fragment_shader);

    GLint status;
    glGetProgramiv(shader_program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[512];
        glGetProgramInfoLog(shader_program, sizeof(log), NULL, log);
        fprintf(stderr, "owl: shader link error: %s\n", log);
        glDeleteProgram(shader_program);
        shader_program = 0;
        return false;
    }

    attr_position = glGetAttribLocation(shader_program, "position");
    attr_texcoord = glGetAttribLocation(shader_program, "texcoord");
    uniform_screen_size = glGetUniformLocation(shader_program, "screen_size");
    uniform_surface_pos = glGetUniformLocation(shader_program, "surface_pos");
    uniform_surface_size = glGetUniformLocation(shader_program, "surface_size");
    uniform_texture = glGetUniformLocation(shader_program, "texture0");
    uniform_src_rect = glGetUniformLocation(shader_program, "src_rect");

    glGenBuffers(1, &quad_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, quad_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad_vertices), quad_vertices, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    GLuint solid_vs = compile_shader(GL_VERTEX_SHADER, solid_vertex_shader_source);
    GLuint solid_fs = compile_shader(GL_FRAGMENT_SHADER, solid_fragment_shader_source);
    if (!solid_vs || !solid_fs) {
        fprintf(stderr, "owl: failed to compile solid shaders\n");
        return false;
    }

    solid_shader_program = glCreateProgram();
    glAttachShader(solid_shader_program, solid_vs);
    glAttachShader(solid_shader_program, solid_fs);
    glLinkProgram(solid_shader_program);
    glDeleteShader(solid_vs);
    glDeleteShader(solid_fs);

    glGetProgramiv(solid_shader_program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[512];
        glGetProgramInfoLog(solid_shader_program, sizeof(log), NULL, log);
        fprintf(stderr, "owl: solid shader link error: %s\n", log);
        return false;
    }

    solid_attr_position = glGetAttribLocation(solid_shader_program, "position");
    solid_uniform_screen_size = glGetUniformLocation(solid_shader_program, "screen_size");
    solid_uniform_rect_pos = glGetUniformLocation(solid_shader_program, "rect_pos");
    solid_uniform_rect_size = glGetUniformLocation(solid_shader_program, "rect_size");
    solid_uniform_color = glGetUniformLocation(solid_shader_program, "color");

    return true;
}

void owl_render_init(owl_display *display) {

	if (!init_shaders()) {
		fprintf(stderr, "owl: failed to initialize shaders\n");
	}

	eglCreateImageKHR = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
	eglDestroyImageKHR = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
	glEGLImageTargetTexture2DOES = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)
		eglGetProcAddress("glEGLImageTargetTexture2DOES");
}

void owl_render_cleanup(owl_display *display) {
	display->dmabuf_format_count = 0;

	if (quad_vbo) {
		glDeleteBuffers(1, &quad_vbo);
		quad_vbo = 0;
	}

	if (shader_program) {
		glDeleteProgram(shader_program);
		shader_program = 0;
	}

	if (solid_shader_program) {
		glDeleteProgram(solid_shader_program);
		solid_shader_program = 0;
	}
}
