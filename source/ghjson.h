/* ghjson.h - GitHub's release JSON and version numbers, without any console code (tests/test_ghjson.c) */
#ifndef GHJSON_H
#define GHJSON_H
#include <stdio.h>
#include <ctype.h>
#include <string.h>
#include <stdlib.h>

#define UPDATE_ASSET    "gcremote.dol"

typedef struct { char tag[48], url[512], digest[80]; } release_info;

/* "v1.2.3", "1.10.0", "build-2026-12-04", "v1.2.3-rc1": the numbers in order, any non-digit separates them; a
 * suffix with letters after the numbers (-rc1, -beta) makes it older than the same numbers without */
static int version_parse(const char *s, long *n, int max)
{
	int k = 0, pre = 0;
	while (*s && !isdigit((unsigned char)*s)) s++;
	while (isdigit((unsigned char)*s) && k < max) {
		long v = 0;
		while (isdigit((unsigned char)*s)) { if (v < 100000000L) v = v * 10 + (*s - '0'); s++; }
		n[k++] = v;
		if ((*s == '.' || *s == '-' || *s == '_') && isdigit((unsigned char)s[1])) s++;
		else break;
	}
	for (; *s; s++) if (isalpha((unsigned char)*s)) pre = 1;
	return pre;
}

static int version_cmp(const char *a, const char *b)
{
	long x[6] = {0}, y[6] = {0};
	int pa = version_parse(a, x, 6), pb = version_parse(b, y, 6);
	for (int i = 0; i < 6; i++) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
	return pa == pb ? 0 : pa ? -1 : 1;
}

/* JSON, just enough for GitHub's release: strings are skipped as a whole (with their escapes) and braces counted,
 * so a nested object (an asset's "uploader") does not end the asset early */
static const char *json_skip_ws(const char *p, const char *end)
{
	while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
	return p;
}

static const char *json_skip_string(const char *p, const char *end)         /* p at the opening quote */
{
	for (p++; p < end && *p != '"'; p++) if (*p == '\\' && p + 1 < end) p++;
	return p < end ? p + 1 : end;
}

static const char *json_skip_value(const char *p, const char *end)
{
	p = json_skip_ws(p, end);
	if (p >= end) return end;
	if (*p == '"') return json_skip_string(p, end);
	if (*p == '{' || *p == '[') {
		int depth = 0;
		while (p < end) {
			if (*p == '"') { p = json_skip_string(p, end); continue; }
			if (*p == '{' || *p == '[') depth++;
			else if (*p == '}' || *p == ']') { if (--depth == 0) return p + 1; }
			p++;
		}
		return end;
	}
	while (p < end && *p != ',' && *p != '}' && *p != ']') p++;                /* a number or literal */
	return p;
}

/* obj at a '{' in [obj, end): the value of the key at the top level of that object (not inside nested ones) */
static const char *json_member(const char *obj, const char *end, const char *key)
{
	size_t kl = strlen(key);
	const char *p = json_skip_ws(obj, end);
	if (p >= end || *p != '{') return NULL;
	for (p++; p < end; ) {
		p = json_skip_ws(p, end);
		if (p < end && *p == ',') p = json_skip_ws(p + 1, end);
		if (p >= end || *p != '"') return NULL;                                /* the closing brace */
		const char *k = p + 1, *ke = json_skip_string(p, end);
		p = json_skip_ws(ke, end);
		if (p >= end || *p != ':') return NULL;
		p = json_skip_ws(p + 1, end);
		if ((size_t)(ke - 1 - k) == kl && !strncmp(k, key, kl)) return p;
		p = json_skip_value(p, end);
	}
	return NULL;
}

/* the string value at v (a quote): copied, \" and \\ undone; 0 when it is a string */
static int json_value_string(const char *v, const char *end, char *out, int max)
{
	int n = 0;
	if (!v || v >= end || *v != '"') return -1;
	for (v++; v < end && *v != '"'; v++) {
		if (*v == '\\' && v + 1 < end) v++;
		if (n < max - 1) out[n++] = *v;
	}
	out[n] = 0;
	return 0;
}

/* the tag and the gcremote.dol asset (its URL and "sha256:..." digest) of a release; empty strings for what is missing */
static void gh_release_parse(const char *j, const char *end, release_info *ri)
{
	memset(ri, 0, sizeof(*ri));
	json_value_string(json_member(j, end, "tag_name"), end, ri->tag, sizeof(ri->tag));
	const char *as = json_member(j, end, "assets");
	if (as && *as == '[') {                                        /* the asset called gcremote.dol: its own keys only */
		for (const char *p = json_skip_ws(as + 1, end); p < end && *p != ']'; ) {
			const char *e = json_skip_value(p, end);
			if (e <= p) break;
			char name[64];
			if (*p == '{' && !json_value_string(json_member(p, e, "name"), e, name, sizeof(name)) && !strcmp(name, UPDATE_ASSET)) {
				json_value_string(json_member(p, e, "browser_download_url"), e, ri->url, sizeof(ri->url));
				json_value_string(json_member(p, e, "digest"), e, ri->digest, sizeof(ri->digest));
				break;
			}
			p = json_skip_ws(e, end);
			if (p < end && *p == ',') p = json_skip_ws(p + 1, end);
		}
	}
}

/* The log line (after "Update: ") for a look at GitHub that failed or found nothing, NULL when it found a release. err: http_get gave an error; status: the HTTP status of the last
 * answer (0 when none came: no network, a timeout, a TLS error; also when the body broke off after a 200); has_tag: the JSON had a tag_name. No connection is not the same as
 * "GitHub says there is no release": a 404 or an answer without a tag is a plain "no release found" (GH_CHECK_NOREL), every other HTTP status is named. */
enum { GH_CHECK_OK, GH_CHECK_NOCONN, GH_CHECK_NOREL, GH_CHECK_HTTP };
static int gh_check_kind(int err, int status, int has_tag)
{
	if (err) return status == 0 || status == 200 ? GH_CHECK_NOCONN : status == 404 ? GH_CHECK_NOREL : GH_CHECK_HTTP;
	return has_tag ? GH_CHECK_OK : GH_CHECK_NOREL;
}
static const char *gh_check_text(char *buf, size_t n, int kind, int status)
{
	if (kind == GH_CHECK_OK) return NULL;
	if (kind == GH_CHECK_NOREL) snprintf(buf, n, "no release found");
	else if (kind == GH_CHECK_HTTP) snprintf(buf, n, "could not check (HTTP %d)", status);
	else snprintf(buf, n, "could not check (no connection)");
	return buf;
}

#endif
