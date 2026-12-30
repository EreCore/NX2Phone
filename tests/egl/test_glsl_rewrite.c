/* SPDX-License-Identifier: GPL-2.0-or-later
 * Unit tests for the tokenizer-based GLSL ES samplerExternalOES rewriter.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../guest/egl/nx2_glsl_rewrite.h"

static void test_untouched_shader(void)
{
	const char *src =
		"#version 300 es\n"
		"precision mediump float;\n"
		"// comment mentioning samplerExternalOES and GL_OES_EGL_image_external\n"
		"/* block comment\n"
		"   samplerExternalOES\n"
		"   #extension GL_OES_EGL_image_external : require */\n"
		"uniform sampler2D my_samplerExternalOES;\n"
		"in vec2 uv;\n"
		"out vec4 color;\n"
		"void main() { float samplerExternalOES_val = 1.0; color = texture(my_samplerExternalOES, uv) * samplerExternalOES_val; }\n";
	struct nx2_glsl_result r;
	assert(nx2_glsl_rewrite_external(src, strlen(src), &r) == 0);
	assert(r.modified == 0);
	assert(r.source == NULL);
	assert(r.ext_uniform_count == 0);
	nx2_glsl_result_free(&r);
}

static void test_essl100_rewrite(void)
{
	const char *src =
		"#extension GL_OES_EGL_image_external : require\n"
		"precision mediump float;\n"
		"precision lowp samplerExternalOES;\n"
		"// keep samplerExternalOES in comment\n"
		"uniform samplerExternalOES uTex0, uTex1[2];\n"
		"uniform float samplerExternalOES_scale;\n"
		"varying vec2 vUv;\n"
		"vec4 sample_helper(samplerExternalOES s, vec2 p) { return texture2D(s, p); }\n"
		"void main() {\n"
		"    gl_FragColor = sample_helper(uTex0, vUv) * samplerExternalOES_scale;\n"
		"}\n";
	struct nx2_glsl_result r;
	assert(nx2_glsl_rewrite_external(src, strlen(src), &r) == 0);
	assert(r.modified == 1);
	assert(r.source != NULL);
	/* Extension directive neutralized and NO illegal #define GL_* emitted. */
	assert(strstr(r.source, "#define GL_") == NULL);
	assert(strstr(r.source, "#extension GL_OES_EGL_image_external") == NULL);
	assert(strstr(r.source, "precision lowp sampler2D;") != NULL);
	assert(strstr(r.source, "uniform sampler2D uTex0, uTex1[2];") != NULL);
	assert(strstr(r.source, "vec4 sample_helper(sampler2D s, vec2 p)") != NULL);
	/* Comment and partial identifier MUST remain untouched! */
	assert(strstr(r.source, "// keep samplerExternalOES in comment") != NULL);
	assert(strstr(r.source, "uniform float samplerExternalOES_scale;") != NULL);
	assert(strstr(r.source, "* samplerExternalOES_scale;") != NULL);
	/* Both external uniform names extracted. */
	assert(r.ext_uniform_count == 2);
	assert(strcmp(r.ext_uniforms[0], "uTex0") == 0);
	assert(strcmp(r.ext_uniforms[1], "uTex1") == 0);
	nx2_glsl_result_free(&r);
}

static size_t count_newlines(const char *s)
{
	size_t n = 0;
	for (; *s; s++)
		if (*s == '\n')
			n++;
	return n;
}

static void test_essl300_version_and_ifdef(void)
{
	const char *src =
		"/* leading license comment */\n"
		"#version 300 es\n"
		"#ifdef GL_OES_EGL_image_external_essl3\n"
		"#extension GL_OES_EGL_image_external_essl3 : \\\n"
		"    require\n"
		"#endif\n"
		"#ifndef GL_OES_EGL_image_external\n"
		"#error should not trigger\n"
		"#endif\n"
		"#if defined(GL_OES_EGL_image_external_essl3) && GL_OES_EGL_image_external == 1\n"
		"precision highp float;\n"
		"#endif\n"
		"layout(location = 0) out vec4 fragColor;\n"
		"layout(binding = 0) uniform lowp samplerExternalOES uExt;\n"
		"#define EXT_TYPE samplerExternalOES\n"
		"in vec2 vUv;\n"
		"void main() { fragColor = texture(uExt, vUv); }\n";
	struct nx2_glsl_result r;
	assert(nx2_glsl_rewrite_external(src, strlen(src), &r) == 0);
	assert(r.modified == 1);
	/* #version untouched, no reserved #define GL_*, exact line count preserved! */
	assert(strstr(r.source, "#version 300 es\n") != NULL);
	assert(strstr(r.source, "#define GL_") == NULL);
	assert(count_newlines(r.source) == count_newlines(src));
	/* #ifdef -> #if 1, #ifndef -> #if 0, #if defined(...) -> #if 1 && 1 == 1 */
	assert(strstr(r.source, "#if 1\n") != NULL);
	assert(strstr(r.source, "#if 0\n") != NULL);
	assert(strstr(r.source, "#if 1 && 1 == 1\n") != NULL);
	/* Line continuation #extension fully neutralized. */
	assert(strstr(r.source, "#extension GL_OES_EGL_image_external_essl3") == NULL);
	assert(strstr(r.source, "layout(binding = 0) uniform lowp sampler2D uExt;") != NULL);
	assert(strstr(r.source, "#define EXT_TYPE sampler2D") != NULL);
	assert(r.ext_uniform_count == 1);
	assert(strcmp(r.ext_uniforms[0], "uExt") == 0);
	nx2_glsl_result_free(&r);
}

static void test_concat_split_tokens(void)
{
	const char *parts[] = {
		"#exten",
		"sion GL_OES_EGL_image_external : enable\n",
		"uniform samp",
		"lerExternalOES uSplit;\nvoid main(){}"
	};
	const int lens[] = { 6, -1, 12, -1 };
	char *joined = NULL;
	size_t jlen = 0;
	assert(nx2_glsl_concat(4, parts, lens, &joined, &jlen) == 0);
	struct nx2_glsl_result r;
	assert(nx2_glsl_rewrite_external(joined, jlen, &r) == 0);
	free(joined);
	assert(r.modified == 1);
	assert(strstr(r.source, "uniform sampler2D uSplit;") != NULL);
	assert(r.ext_uniform_count == 1 && strcmp(r.ext_uniforms[0], "uSplit") == 0);
	nx2_glsl_result_free(&r);
}

int main(void)
{
	test_untouched_shader();
	test_essl100_rewrite();
	test_essl300_version_and_ifdef();
	test_concat_split_tokens();
	puts("glsl_rewrite OK");
	return 0;
}
