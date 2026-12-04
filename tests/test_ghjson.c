/* GitHub release JSON and version numbers (source/ghjson.h) */
#include <stdio.h>
#include "ghjson.h"

static int fails;
static void check(const char *n, int ok) { if (!ok) { printf("FAIL %s\n", n); fails++; } }

/* shaped like api.github.com/repos/<repo>/releases/latest: a nested "uploader" before the digest and download
 * URL, other nested objects (author, reactions), a second asset with the same keys, braces inside strings */
static const char release[] =
"{\n"
"  \"url\": \"https://api.github.com/repos/Roy-Meijer/gcremote/releases/1\",\n"
"  \"tag_name\": \"v1.2.3\",\n"
"  \"name\": \"gcremote {1.2.3}\",\n"
"  \"author\": { \"login\": \"Roy-Meijer\", \"id\": 1, \"type\": \"User\" },\n"
"  \"assets\": [\n"
"    {\n"
"      \"url\": \"https://api.github.com/repos/Roy-Meijer/gcremote/releases/assets/1\",\n"
"      \"id\": 1,\n"
"      \"name\": \"gcremote-1.2.3.zip\",\n"
"      \"uploader\": { \"login\": \"Roy-Meijer\", \"id\": 1 },\n"
"      \"digest\": \"sha256:1111111111111111111111111111111111111111111111111111111111111111\",\n"
"      \"browser_download_url\": \"https://github.com/Roy-Meijer/gcremote/releases/download/v1.2.3/gcremote-1.2.3.zip\"\n"
"    },\n"
"    {\n"
"      \"url\": \"https://api.github.com/repos/Roy-Meijer/gcremote/releases/assets/2\",\n"
"      \"id\": 2,\n"
"      \"name\": \"gcremote.dol\",\n"
"      \"label\": \"a } and \\\" and { in a string\",\n"
"      \"uploader\": { \"login\": \"Roy-Meijer\", \"id\": 1, \"name\": \"not the asset\", \"site_admin\": false },\n"
"      \"content_type\": \"application/octet-stream\",\n"
"      \"size\": 1879488,\n"
"      \"digest\": \"sha256:2222222222222222222222222222222222222222222222222222222222222222\",\n"
"      \"download_count\": 3,\n"
"      \"browser_download_url\": \"https://github.com/Roy-Meijer/gcremote/releases/download/v1.2.3/gcremote.dol\"\n"
"    }\n"
"  ],\n"
"  \"body\": \"notes with } and ] and \\\"quotes\\\"\"\n"
"}\n";

static void parse(const char *j, release_info *ri) { gh_release_parse(j, j + strlen(j), ri); }

int main(void)
{
	release_info ri;
	parse(release, &ri);
	check("tag", !strcmp(ri.tag, "v1.2.3"));
	check("url of the asset behind the nested uploader", !strcmp(ri.url, "https://github.com/Roy-Meijer/gcremote/releases/download/v1.2.3/gcremote.dol"));
	check("digest of that asset, not of the zip", !strcmp(ri.digest, "sha256:2222222222222222222222222222222222222222222222222222222222222222"));

	const char *nodigest = "{\"tag_name\":\"v2\",\"assets\":[{\"name\":\"gcremote.dol\",\"uploader\":{\"login\":\"x\"},\"browser_download_url\":\"https://x/y\"}]}";
	parse(nodigest, &ri);
	check("no digest: url found, digest empty", !strcmp(ri.url, "https://x/y") && !ri.digest[0] && !strcmp(ri.tag, "v2"));

	const char *noasset = "{\"tag_name\":\"v3\",\"assets\":[{\"name\":\"other.zip\",\"browser_download_url\":\"https://x/z\"}]}";
	parse(noasset, &ri);
	check("no gcremote.dol: no url", !ri.url[0] && !strcmp(ri.tag, "v3"));

	parse("{\"tag_name\":\"v4\",\"assets\":[]}", &ri);
	check("no assets", !ri.url[0] && !strcmp(ri.tag, "v4"));
	parse("", &ri);
	check("empty text", !ri.tag[0] && !ri.url[0]);
	parse("{\"tag_name\":\"v5\",\"assets\":[{\"name\":\"gcremote.dol\",\"uploader\":{\"a\":", &ri);
	check("cut off in the middle does not run away", !strcmp(ri.tag, "v5") && !ri.url[0]);
	parse("{\"assets\":[{\"name\":\"gcremote.dol\",\"browser_download_url\":\"u\"}],\"tag_name\":\"v6\"}", &ri);
	check("tag after the assets", !strcmp(ri.tag, "v6") && !strcmp(ri.url, "u"));

	check("1.10.0 is newer than 1.9.0", version_cmp("v1.10.0", "1.9.0") > 0);
	check("equal with and without v", version_cmp("v0.9.0", "0.9.0") == 0);
	check("0.9.1 newer than 0.9.0", version_cmp("v0.9.1", "0.9.0") > 0);
	check("older is older", version_cmp("v0.8.9", "0.9.0") < 0);
	check("1.0 equals 1.0.0", version_cmp("1.0", "v1.0.0") == 0);
	check("dates in order", version_cmp("build-2026-12-04", "build-2026-12-02") > 0 && version_cmp("2026-12-02", "2026-12-04") < 0);
	check("dates across a year", version_cmp("2027-01-01", "2026-12-31") > 0);
	check("a release candidate is older than its release", version_cmp("v1.2.3-rc1", "v1.2.3") < 0 && version_cmp("v1.2.3", "v1.2.3-rc1") > 0);
	check("but newer than the release before", version_cmp("v1.2.3-rc1", "v1.2.2") > 0);
	check("five parts", version_cmp("1.2.3.4.5", "1.2.3.4.4") > 0);
	check("nothing against something", version_cmp("", "0.1") < 0);
	check("the two number version of 5.6: 0.1 equals v0.1.0, 0.2 is newer", version_cmp("0.1", "v0.1.0") == 0 && version_cmp("v0.2", "0.1") > 0 && version_cmp("0.1", "v0.2") < 0);
	check("0.10 newer than 0.9", version_cmp("v0.10", "0.9") > 0 && version_cmp("0.9", "v0.10") < 0);
	check("0.1.1 newer than 0.1", version_cmp("v0.1.1", "0.1") > 0 && version_cmp("0.1", "v0.1.1") < 0);
	check("0.1 equals v0.1 and 0.1.0", version_cmp("v0.1", "0.1") == 0 && version_cmp("0.1", "0.1.0") == 0);
	check("1.0 equals 1.0.0, 0.2 newer than 0.1", version_cmp("1.0", "1.0.0") == 0 && version_cmp("0.2", "0.1") > 0);
	printf("ghjson: %d failed\n", fails);
	return fails != 0;
}
