/* SPDX-License-Identifier: GPL-2.0-or-later
 * Tokenizer-based GLSL ES rewriter for emulating samplerExternalOES on sampler2D hosts.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_GLSL_REWRITE_H
#define NX2_GLSL_REWRITE_H

#include <stddef.h>

struct nx2_glsl_result {
	char *source;		/* rewritten NUL-terminated GLSL source, or NULL if unchanged */
	size_t length;		/* byte length of source (excluding NUL) */
	int modified;		/* 1 if shader used external sampler/extension and was rewritten */
	char **ext_uniforms;	/* names of uniforms originally declared as samplerExternalOES */
	size_t ext_uniform_count;
};

/* Concatenates glShaderSource strings[]/lengths[] into one NUL-terminated buffer.
 * Returns 0 on success, -1 on allocation failure or invalid count. */
int nx2_glsl_concat(int count, const char *const *strings, const int *lengths,
		    char **out_buf, size_t *out_len);

/* Lexes and rewrites GLSL ES 1.00 / 3.x shader source so GL_OES_EGL_image_external[_essl3]
 * and samplerExternalOES compile as sampler2D without touching comments or partial identifiers.
 * Returns 0 on success (out->modified == 0 when untouched), -1 on OOM. */
int nx2_glsl_rewrite_external(const char *src, size_t len, struct nx2_glsl_result *out);

void nx2_glsl_result_free(struct nx2_glsl_result *r);

#endif
