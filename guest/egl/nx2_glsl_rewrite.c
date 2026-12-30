/* SPDX-License-Identifier: GPL-2.0-or-later
 * Tokenizer-based GLSL ES rewriter for emulating samplerExternalOES on sampler2D hosts.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "nx2_glsl_rewrite.h"
#include "nx2_os.h"

struct nx2_strbuf {
	char *data;
	size_t len;
	size_t cap;
	int oom;
};

static void sb_reserve(struct nx2_strbuf *sb, size_t extra)
{
	if (sb->oom)
		return;
	if (extra > SIZE_MAX - sb->len - 1) {
		sb->oom = 1;
		return;
	}
	size_t need = sb->len + extra + 1;
	if (need <= sb->cap)
		return;
	size_t next = sb->cap ? sb->cap * 2 : 256;
	while (next < need) {
		if (next > SIZE_MAX / 2) {
			next = need;
			break;
		}
		next *= 2;
	}
	char *p = realloc(sb->data, next);
	if (!p) {
		sb->oom = 1;
		return;
	}
	sb->data = p;
	sb->cap = next;
}

static void sb_append(struct nx2_strbuf *sb, const char *s, size_t n)
{
	if (!n || sb->oom)
		return;
	sb_reserve(sb, n);
	if (sb->oom)
		return;
	memcpy(sb->data + sb->len, s, n);
	sb->len += n;
	sb->data[sb->len] = '\0';
}

static void sb_append_cstr(struct nx2_strbuf *sb, const char *s)
{
	sb_append(sb, s, strlen(s));
}

static void sb_append_ch(struct nx2_strbuf *sb, char c)
{
	sb_append(sb, &c, 1);
}

static int is_ident_start(unsigned char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_ident_cont(unsigned char c)
{
	return is_ident_start(c) || (c >= '0' && c <= '9');
}

static int is_hspace(unsigned char c)
{
	return c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r';
}

static int is_digit(unsigned char c)
{
	return c >= '0' && c <= '9';
}

static int tok_eq(const char *p, size_t n, const char *lit)
{
	size_t ln = strlen(lit);
	return n == ln && memcmp(p, lit, ln) == 0;
}

static int add_uniform_name(struct nx2_glsl_result *out, const char *name, size_t n)
{
	if (!n)
		return 0;
	for (size_t i = 0; i < out->ext_uniform_count; i++) {
		if (strlen(out->ext_uniforms[i]) == n && memcmp(out->ext_uniforms[i], name, n) == 0)
			return 0;
	}
	char **arr = realloc(out->ext_uniforms, (out->ext_uniform_count + 1) * sizeof(*arr));
	if (!arr)
		return -1;
	out->ext_uniforms = arr;
	char *copy = malloc(n + 1);
	if (!copy)
		return -1;
	memcpy(copy, name, n);
	copy[n] = '\0';
	out->ext_uniforms[out->ext_uniform_count++] = copy;
	return 0;
}

static int is_ext_name(const char *p, size_t n)
{
	return tok_eq(p, n, "GL_OES_EGL_image_external") ||
	       tok_eq(p, n, "GL_OES_EGL_image_external_essl3");
}

/* Advance past a comment starting at pos; caller guarantees src[pos] == '/' and
 * next char is '/' or '*'. Returns new offset. */
static size_t scan_comment(const char *src, size_t len, size_t pos)
{
	if (pos + 1 < len && src[pos + 1] == '/') {
		pos += 2;
		while (pos < len) {
			/* Line continuation extends single-line comments per GLSL spec. */
			if (src[pos] == '\\' && pos + 1 < len) {
				if (src[pos + 1] == '\n') {
					pos += 2;
					continue;
				}
				if (src[pos + 1] == '\r' && pos + 2 < len && src[pos + 2] == '\n') {
					pos += 3;
					continue;
				}
			}
			if (src[pos] == '\n')
				break;
			pos++;
		}
		return pos;
	}
	if (pos + 1 < len && src[pos + 1] == '*') {
		pos += 2;
		while (pos + 1 < len && !(src[pos] == '*' && src[pos + 1] == '/'))
			pos++;
		return (pos + 1 < len) ? pos + 2 : len;
	}
	return pos + 1;
}

/* Skip horizontal whitespace, line continuations, and block comments within a directive. */
static size_t pp_skip_ws(const char *s, size_t end, size_t pos)
{
	while (pos < end) {
		if (is_hspace((unsigned char)s[pos])) {
			pos++;
		} else if (s[pos] == '\\' && pos + 1 < end && s[pos + 1] == '\n') {
			pos += 2;
		} else if (s[pos] == '\\' && pos + 2 < end && s[pos + 1] == '\r' && s[pos + 2] == '\n') {
			pos += 3;
		} else if (s[pos] == '/' && pos + 1 < end && s[pos + 1] == '*') {
			pos = scan_comment(s, end, pos);
		} else {
			break;
		}
	}
	return pos;
}

/* Scan a logical preprocessor line from '#' up to (not including) the terminating '\n'. */
static size_t scan_pp_line(const char *src, size_t len, size_t pos)
{
	while (pos < len) {
		if (src[pos] == '/' && pos + 1 < len && (src[pos + 1] == '/' || src[pos + 1] == '*')) {
			pos = scan_comment(src, len, pos);
			continue;
		}
		if (src[pos] == '\\' && pos + 1 < len) {
			if (src[pos + 1] == '\n') {
				pos += 2;
				continue;
			}
			if (src[pos + 1] == '\r' && pos + 2 < len && src[pos + 2] == '\n') {
				pos += 3;
				continue;
			}
		}
		if (src[pos] == '\n')
			break;
		pos++;
	}
	return pos;
}

/* Emit one backslash-newline per '\n' in [a, b) so line continuations preserve line numbers. */
static void sb_append_pp_newlines(struct nx2_strbuf *out, const char *src, size_t a, size_t b)
{
	for (size_t k = a; k < b; k++) {
		if (src[k] == '\n')
			sb_append_cstr(out, " \\\n");
	}
}

/* Rewrites a preprocessor directive [start, end). Never emits #define GL_* because
 * GLSL ES reserves the GL_ macro prefix and rejects user redefinition as a compile error. */
static void process_pp_directive(const char *src, size_t start, size_t end,
				 struct nx2_strbuf *out, int *modified)
{
	size_t p = pp_skip_ws(src, end, start + 1);
	size_t kw_start = p;
	while (p < end && is_ident_cont((unsigned char)src[p]))
		p++;
	size_t kw_len = p - kw_start;

	if (tok_eq(src + kw_start, kw_len, "version")) {
		sb_append(out, src + start, end - start);
		return;
	}

	if (tok_eq(src + kw_start, kw_len, "extension")) {
		size_t q = pp_skip_ws(src, end, p);
		size_t name_start = q;
		while (q < end && is_ident_cont((unsigned char)src[q]))
			q++;
		size_t name_len = q - name_start;
		if (is_ext_name(src + name_start, name_len)) {
			*modified = 1;
			/* Preserve embedded newlines from line continuations so compiler line numbers stay aligned. */
			sb_append_cstr(out, "/* nx2: emulated ");
			sb_append(out, src + name_start, name_len);
			sb_append_cstr(out, " */");
			for (size_t k = start; k < end; k++) {
				if (src[k] == '\n')
					sb_append_ch(out, '\n');
			}
			return;
		}
		sb_append(out, src + start, end - start);
		return;
	}

	/* Rewrite #ifdef/#ifndef GL_OES_EGL_image_external[_essl3] directly to #if 1 / #if 0. */
	if (tok_eq(src + kw_start, kw_len, "ifdef") || tok_eq(src + kw_start, kw_len, "ifndef")) {
		int is_ifdef = (kw_len == 5);
		size_t q = pp_skip_ws(src, end, p);
		size_t name_start = q;
		while (q < end && is_ident_cont((unsigned char)src[q]))
			q++;
		size_t name_len = q - name_start;
		if (is_ext_name(src + name_start, name_len)) {
			*modified = 1;
			sb_append_cstr(out, "#if");
			sb_append_pp_newlines(out, src, start, q);
			sb_append_cstr(out, is_ifdef ? " 1" : " 0");
			if (q < end)
				sb_append(out, src + q, end - q);
			return;
		}
		sb_append(out, src + start, end - start);
		return;
	}

	int is_cond = tok_eq(src + kw_start, kw_len, "if") || tok_eq(src + kw_start, kw_len, "elif");

	/* For #if/#elif/#define/etc., tokenize the body so comments stay untouched,
	 * samplerExternalOES tokens become sampler2D, and extension checks evaluate to 1. */
	sb_append(out, src + start, p - start);
	while (p < end) {
		if (src[p] == '/' && p + 1 < end && (src[p + 1] == '/' || src[p + 1] == '*')) {
			size_t cend = scan_comment(src, end, p);
			sb_append(out, src + p, cend - p);
			p = cend;
			continue;
		}
		if (is_ident_start((unsigned char)src[p])) {
			size_t id_start = p;
			while (p < end && is_ident_cont((unsigned char)src[p]))
				p++;
			size_t id_len = p - id_start;
			if (is_cond && tok_eq(src + id_start, id_len, "defined")) {
				size_t q = pp_skip_ws(src, end, p);
				int has_paren = (q < end && src[q] == '(');
				if (has_paren)
					q = pp_skip_ws(src, end, q + 1);
				size_t nstart = q;
				while (q < end && is_ident_cont((unsigned char)src[q]))
					q++;
				size_t nlen = q - nstart;
				size_t after = q;
				if (has_paren) {
					after = pp_skip_ws(src, end, q);
					if (after < end && src[after] == ')')
						after++;
					else
						nlen = 0;
				}
				if (is_ext_name(src + nstart, nlen)) {
					*modified = 1;
					sb_append_pp_newlines(out, src, id_start, after);
					sb_append_ch(out, '1');
					p = after;
					continue;
				}
				sb_append(out, src + id_start, id_len);
				continue;
			}
			if (tok_eq(src + id_start, id_len, "samplerExternalOES")) {
				*modified = 1;
				sb_append_cstr(out, "sampler2D");
			} else if (is_cond && is_ext_name(src + id_start, id_len)) {
				*modified = 1;
				sb_append_ch(out, '1');
			} else {
				sb_append(out, src + id_start, id_len);
			}
			continue;
		}
		sb_append_ch(out, src[p++]);
	}
}

int nx2_glsl_concat(int count, const char *const *strings, const int *lengths,
		    char **out_buf, size_t *out_len)
{
	if (!out_buf || !out_len || count < 0 || (count > 0 && !strings))
		return -1;
	size_t total = 0;
	for (int i = 0; i < count; i++) {
		const char *s = strings[i];
		if (!s)
			continue;
		size_t n = (lengths && lengths[i] >= 0) ? (size_t)lengths[i] : strlen(s);
		if (n > SIZE_MAX - total - 1)
			return -1;
		total += n;
	}
	char *buf = malloc(total + 1);
	if (!buf)
		return -1;
	size_t pos = 0;
	for (int i = 0; i < count; i++) {
		const char *s = strings[i];
		if (!s)
			continue;
		size_t n = (lengths && lengths[i] >= 0) ? (size_t)lengths[i] : strlen(s);
		if (n) {
			memcpy(buf + pos, s, n);
			pos += n;
		}
	}
	buf[pos] = '\0';
	*out_buf = buf;
	*out_len = pos;
	return 0;
}

int nx2_glsl_rewrite_external(const char *src, size_t len, struct nx2_glsl_result *out)
{
	if (!out)
		return -1;
	memset(out, 0, sizeof(*out));
	if (!src || !len)
		return 0;

	struct nx2_strbuf body = {0};
	int modified = 0;

	/* Mini statement tracker for top-level uniform samplerExternalOES declarations. */
	int at_line_start = 1;
	int brace_depth = 0;
	int paren_depth = 0;
	int bracket_depth = 0;
	int stmt_has_uniform = 0;
	int stmt_is_ext_sampler = 0;
	int expect_uniform_name = 0;

	size_t pos = 0;
	while (pos < len) {
		unsigned char c = (unsigned char)src[pos];

		if (c == '\n') {
			sb_append_ch(&body, '\n');
			at_line_start = 1;
			pos++;
			continue;
		}
		if (is_hspace(c)) {
			sb_append_ch(&body, (char)c);
			pos++;
			continue;
		}
		if (c == '/' && pos + 1 < len && (src[pos + 1] == '/' || src[pos + 1] == '*')) {
			size_t cend = scan_comment(src, len, pos);
			/* A block comment containing a newline leaves us at a new logical line start. */
			for (size_t k = pos; k < cend; k++) {
				if (src[k] == '\n')
					at_line_start = 1;
			}
			sb_append(&body, src + pos, cend - pos);
			pos = cend;
			continue;
		}
		if (c == '#' && at_line_start) {
			size_t pend = scan_pp_line(src, len, pos);
			process_pp_directive(src, pos, pend, &body, &modified);
			pos = pend;
			if (pos < len && src[pos] == '\n') {
				sb_append_ch(&body, '\n');
				pos++;
			}
			at_line_start = 1;
			continue;
		}

		at_line_start = 0;

		if (is_ident_start(c)) {
			size_t id_start = pos;
			while (pos < len && is_ident_cont((unsigned char)src[pos]))
				pos++;
			size_t id_len = pos - id_start;
			const char *id = src + id_start;

			if (tok_eq(id, id_len, "samplerExternalOES")) {
				modified = 1;
				sb_append_cstr(&body, "sampler2D");
				if (brace_depth == 0 && paren_depth == 0 && stmt_has_uniform) {
					stmt_is_ext_sampler = 1;
					expect_uniform_name = 1;
				}
			} else if (is_ext_name(id, id_len)) {
				modified = 1;
				sb_append_ch(&body, '1');
			} else {
				sb_append(&body, id, id_len);
				if (brace_depth == 0 && paren_depth == 0 && bracket_depth == 0) {
					if (tok_eq(id, id_len, "uniform")) {
						stmt_has_uniform = 1;
					} else if (stmt_is_ext_sampler && expect_uniform_name) {
						if (add_uniform_name(out, id, id_len) != 0) {
							free(body.data);
							nx2_glsl_result_free(out);
							return -1;
						}
						expect_uniform_name = 0;
					}
				}
			}
			continue;
		}

		/* Numeric literal (preserve exponents like 1e-5 intact) */
		if (is_digit(c) || (c == '.' && pos + 1 < len && is_digit((unsigned char)src[pos + 1]))) {
			size_t nstart = pos;
			if (c == '0' && pos + 1 < len && (src[pos + 1] == 'x' || src[pos + 1] == 'X')) {
				pos += 2;
				while (pos < len && is_ident_cont((unsigned char)src[pos]))
					pos++;
			} else {
				while (pos < len && (is_digit((unsigned char)src[pos]) || src[pos] == '.'))
					pos++;
				if (pos < len && (src[pos] == 'e' || src[pos] == 'E')) {
					pos++;
					if (pos < len && (src[pos] == '+' || src[pos] == '-'))
						pos++;
					while (pos < len && is_digit((unsigned char)src[pos]))
						pos++;
				}
				while (pos < len && is_ident_cont((unsigned char)src[pos]))
					pos++;
			}
			sb_append(&body, src + nstart, pos - nstart);
			continue;
		}

		/* Punctuation / delimiters */
		if (c == '{') {
			brace_depth++;
			stmt_has_uniform = stmt_is_ext_sampler = expect_uniform_name = 0;
		} else if (c == '}') {
			if (brace_depth > 0)
				brace_depth--;
			stmt_has_uniform = stmt_is_ext_sampler = expect_uniform_name = 0;
		} else if (c == '(') {
			paren_depth++;
		} else if (c == ')') {
			if (paren_depth > 0)
				paren_depth--;
		} else if (c == '[') {
			bracket_depth++;
		} else if (c == ']') {
			if (bracket_depth > 0)
				bracket_depth--;
		} else if (c == ';') {
			stmt_has_uniform = stmt_is_ext_sampler = expect_uniform_name = 0;
		} else if (c == ',' && brace_depth == 0 && paren_depth == 0 && bracket_depth == 0 &&
			   stmt_is_ext_sampler) {
			expect_uniform_name = 1;
		}

		sb_append_ch(&body, (char)c);
		pos++;
	}

	if (body.oom) {
		free(body.data);
		nx2_glsl_result_free(out);
		return -1;
	}

	if (!modified) {
		free(body.data);
		out->modified = 0;
		return 0;
	}

	out->source = body.data;
	out->length = body.len;
	out->modified = 1;
	return 0;
}

void nx2_glsl_result_free(struct nx2_glsl_result *r)
{
	if (!r)
		return;
	free(r->source);
	for (size_t i = 0; i < r->ext_uniform_count; i++)
		free(r->ext_uniforms[i]);
	free(r->ext_uniforms);
	memset(r, 0, sizeof(*r));
}
