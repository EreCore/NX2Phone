/* SPDX-License-Identifier: GPL-2.0-or-later
 * printf-style formatting without the C library: the log needs it before
 * newlib has a thread state and inside an exception handler.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * %d %i %u %x %X %o %p %c %s %% %f, flags - 0 + space #, width and precision
 * (also *), lengths hh h l ll z j t. %f: at most 9 digits after the point; the
 * last one can be off by one where the decimal value lies next to a half.
 * Anything else is copied as it is, so a wrong format shows up in the log.
 */
#include "nx2p_log.h"

struct out { char *p; size_t size, n; };

static void put(struct out *o, char c)
{
	if (o->n + 1 < o->size)
		o->p[o->n] = c;
	o->n++;
}

static void pad(struct out *o, char c, int n)
{
	while (n-- > 0)
		put(o, c);
}

struct spec { int left, zero, plus, space, alt, width, prec; };

static void text(struct out *o, const struct spec *f, const char *s, int len)
{
	if (!f->left)
		pad(o, ' ', f->width - len);
	for (int i = 0; i < len; i++)
		put(o, s[i]);
	if (f->left)
		pad(o, ' ', f->width - len);
}

static void number(struct out *o, const struct spec *f, uint64_t v, int neg, unsigned base, int upper, int is_ptr)
{
	char d[24];
	int n = 0, zeros = 0;
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	uint64_t w = v;
	while (w) {
		d[n++] = digits[w % base];
		w /= base;
	}
	if (!n && f->prec != 0)
		d[n++] = '0';
	char sign = neg ? '-' : f->plus ? '+' : f->space ? ' ' : 0;
	int prefix = is_ptr || (f->alt && base == 16 && v) ? 2 : 0;
	if (f->alt && base == 8 && (!n || d[n - 1] != '0'))
		zeros = 1;
	if (f->prec > n + zeros)
		zeros = f->prec - n;
	int len = n + zeros + prefix + (sign != 0);
	if (f->zero && !f->left && f->prec < 0 && f->width > len) {
		zeros += f->width - len;
		len = f->width;
	}
	if (!f->left)
		pad(o, ' ', f->width - len);
	if (sign)
		put(o, sign);
	if (prefix) {
		put(o, '0');
		put(o, upper && !is_ptr ? 'X' : 'x');
	}
	pad(o, '0', zeros);
	while (n)
		put(o, d[--n]);
	if (f->left)
		pad(o, ' ', f->width - len);
}

static void fixed(struct out *o, const struct spec *f, double v)
{
	char b[48];
	struct out t = { b, sizeof(b), 0 };
	union { double d; uint64_t u; } bits = { v };
	int neg = bits.u >> 63 != 0;
	if ((bits.u >> 52 & 0x7ff) == 0x7ff) {
		const char *s = bits.u << 12 ? "nan" : neg ? "-inf" : "inf";
		int n = 0;
		while (s[n])
			n++;
		text(o, f, s, n);
		return;
	}
	if (neg)
		v = -v;
	int prec = f->prec < 0 ? 6 : f->prec > 9 ? 9 : f->prec;
	uint64_t scale = 1;
	for (int i = 0; i < prec; i++)
		scale *= 10;
	if (v >= 1.8e19) {   /* does not fit the integer part: say so */
		text(o, f, neg ? "-(>1.8e19)" : "(>1.8e19)", neg ? 10 : 9);
		return;
	}
	uint64_t whole = (uint64_t)v;
	double rest = (v - (double)whole) * (double)scale;
	uint64_t frac = (uint64_t)rest;
	double over = rest - (double)frac;
	if (over > 0.5 || (over == 0.5 && ((prec ? frac : whole) & 1)))   /* ties to even, as the C library does */
		frac++;
	if (frac >= scale) {
		frac -= scale;
		whole++;
	}
	struct spec plain = { .prec = -1 };
	if (neg)
		put(&t, '-');
	else if (f->plus)
		put(&t, '+');
	else if (f->space)
		put(&t, ' ');
	int signs = (int)t.n;
	number(&t, &plain, whole, 0, 10, 0, 0);
	if (prec) {
		struct spec part = { .prec = prec };
		put(&t, '.');
		number(&t, &part, frac, 0, 10, 0, 0);
	}
	int len = (int)t.n;
	if (f->zero && !f->left && f->width > len) {
		for (int i = 0; i < signs; i++)
			put(o, b[i]);
		pad(o, '0', f->width - len);
		for (int i = signs; i < len; i++)
			put(o, b[i]);
		return;
	}
	text(o, f, b, len);
}

int nx2p_vsnprintf(char *out, size_t size, const char *fmt, va_list ap)
{
	struct out o = { out, size, 0 };
	for (; *fmt; fmt++) {
		if (*fmt != '%') {
			put(&o, *fmt);
			continue;
		}
		const char *start = fmt++;
		struct spec f = { .prec = -1 };
		for (;; fmt++) {
			if (*fmt == '-')
				f.left = 1;
			else if (*fmt == '0')
				f.zero = 1;
			else if (*fmt == '+')
				f.plus = 1;
			else if (*fmt == ' ')
				f.space = 1;
			else if (*fmt == '#')
				f.alt = 1;
			else
				break;
		}
		if (*fmt == '*') {
			f.width = va_arg(ap, int);
			if (f.width < 0) {
				f.left = 1;
				f.width = -f.width;
			}
			fmt++;
		} else {
			while (*fmt >= '0' && *fmt <= '9')
				f.width = f.width * 10 + (*fmt++ - '0');
		}
		if (*fmt == '.') {
			fmt++;
			f.prec = 0;
			if (*fmt == '*') {
				f.prec = va_arg(ap, int);
				fmt++;
			} else {
				while (*fmt >= '0' && *fmt <= '9')
					f.prec = f.prec * 10 + (*fmt++ - '0');
			}
		}
		int len = 0;   /* -2 hh, -1 h, 0 int, 1 l, 2 ll/j/z/t: all of these are 64 bits here */
		if (*fmt == 'h') {
			len = -1;
			if (*++fmt == 'h') {
				len = -2;
				fmt++;
			}
		} else if (*fmt == 'l') {
			len = 1;
			if (*++fmt == 'l')
				fmt++;
		} else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't') {
			len = 1;
			fmt++;
		}
		switch (*fmt) {
		case 'd': case 'i': {
			int64_t v = len > 0 ? va_arg(ap, long long) : va_arg(ap, int);
			if (len == -1)
				v = (short)v;
			else if (len == -2)
				v = (signed char)v;
			number(&o, &f, v < 0 ? 0 - (uint64_t)v : (uint64_t)v, v < 0, 10, 0, 0);
			break;
		}
		case 'u': case 'x': case 'X': case 'o': {
			uint64_t v = len > 0 ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned);
			if (len == -1)
				v = (unsigned short)v;
			else if (len == -2)
				v = (unsigned char)v;
			f.plus = f.space = 0;
			number(&o, &f, v, 0, *fmt == 'u' ? 10 : *fmt == 'o' ? 8 : 16, *fmt == 'X', 0);
			break;
		}
		case 'p':
			number(&o, &f, (uint64_t)(uintptr_t)va_arg(ap, void *), 0, 16, 0, 1);
			break;
		case 'c': {
			char c = (char)va_arg(ap, int);
			text(&o, &f, &c, 1);
			break;
		}
		case 's': {
			const char *s = va_arg(ap, const char *);
			if (!s)
				s = "(null)";
			int n = 0;
			while ((f.prec < 0 || n < f.prec) && s[n])
				n++;
			text(&o, &f, s, n);
			break;
		}
		case 'f': case 'F': case 'g': case 'e':
			fixed(&o, &f, va_arg(ap, double));
			break;
		case '%':
			put(&o, '%');
			break;
		default:
			while (start <= fmt && *start)
				put(&o, *start++);
			if (!*fmt)
				fmt--;
		}
	}
	if (size)
		out[o.n < size ? o.n : size - 1] = 0;
	return (int)o.n;
}

int nx2p_snprintf(char *out, size_t size, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = nx2p_vsnprintf(out, size, fmt, ap);
	va_end(ap);
	return n;
}
