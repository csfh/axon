/*
 * tests/unit/runtime/http/site.c - Unit tests for runtime/http/site.c and runtime/axon_html.c.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "axon_internal.h"
#include "test.h"

#define TEXT(s) (s), (int64_t)strlen(s)

/* Releases `got`. */
static bool is(axon_str_t got, const char *want) {
    bool ok = (size_t)got.len == strlen(want) &&
              (got.len == 0 || memcmp(got.ptr, want, (size_t)got.len) == 0);
    if (!ok) {
        fprintf(stderr, "got '%.*s', want '%s'\n", (int)got.len, got.ptr, want);
    }
    axon_rc_release(got.owner);
    return ok;
}

static void test_routes(void) {
    static const struct {
        const char *route;
        const char *path;
        const char *name; /* null when it does not fit */
        const char *value;
    } CASES[] = {
        {"/", "/", "", nullptr},
        {"/", "/a", nullptr, nullptr},
        {"/a", "/a", "", nullptr},
        {"/a", "/a/", nullptr, nullptr},
        {"/a/", "/a", nullptr, nullptr},
        {"/a", "/ab", nullptr, nullptr},
        {"/a/b", "/a", nullptr, nullptr},
        {"/users/:id", "/users/7", "id", "7"},
        {"/users/:id", "/users/7", "i", nullptr},
        {"/users/:id", "/users/", nullptr, nullptr},
        {"/users/:id", "/users", nullptr, nullptr},
        {"/users/:id", "/users/7/", nullptr, nullptr},
        {"/users/:id", "/users/:id", "id", ":id"},
        {"/:a/x/:b", "/1/x/2", "b", "2"},
        {"/:a/x/:b", "/1/x/2", "a", "1"},
        {"/:a/x/:b", "/1/y/2", nullptr, nullptr},
        {"/a/*", "/a/b/c", "*", "b/c"},
        {"/a/*", "/a/", "*", ""},
        {"/a/*", "/a", "*", ""},
        {"/a/*", "/ab", nullptr, nullptr},
        {"/*", "/", "*", ""},
        {"/*", "/x", "*", "x"},
        {"/:", "/:", "", nullptr},
        {"/a", "", nullptr, nullptr},
        {"/a", "*", nullptr, nullptr},
        {"", "/a", nullptr, nullptr},
    };
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        const char *route = CASES[i].route;
        const char *path = CASES[i].path;
        bool fits = axon_http_route_fits(TEXT(route), TEXT(path)) == 1;
        if (fits != (CASES[i].name != nullptr)) {
            fprintf(stderr, "%s and %s\n", route, path);
        }
        CHECK(fits == (CASES[i].name != nullptr));
        axon_str_t out;
        const char *name = CASES[i].name != nullptr ? CASES[i].name : "x";
        bool found = axon_http_route_part(TEXT(route), TEXT(path), TEXT(name), &out) == 1;
        CHECK(found == (CASES[i].value != nullptr));
        CHECK(is(out, CASES[i].value != nullptr ? CASES[i].value : ""));
    }
    CHECK(axon_http_route_rank(TEXT("/a/b")) == 0);
    CHECK(axon_http_route_rank(TEXT("/a/:b/c")) == 1);
    CHECK(axon_http_route_rank(TEXT("/*")) > axon_http_route_rank(TEXT("/a/*")));
    CHECK(axon_http_route_rank(TEXT("/a/*")) > axon_http_route_rank(TEXT("/a/:b/*")));
    CHECK(axon_http_route_rank(TEXT("/a/:b/*")) > 1);
    CHECK(axon_http_route_rank(TEXT("")) == -1);
    CHECK(axon_http_route_rank(TEXT("a")) == -1);
    CHECK(axon_http_route_rank(TEXT("/:")) == -1);
    CHECK(axon_http_route_rank(TEXT("/*/a")) == -1);
    CHECK(axon_http_route_rank(TEXT("/*a")) == -1);
    CHECK(axon_http_route_rank(TEXT("/a*b")) == -1);
    CHECK(axon_http_route_rank(TEXT("/a*")) == -1);
    CHECK(axon_http_route_rank(TEXT("/:a/b/:a")) == -1);
    CHECK(axon_http_route_rank(TEXT("/:a/:a")) == -1);
    CHECK(axon_http_route_rank(TEXT("/:a/a/:b")) == 1);
    CHECK(axon_http_route_rank(TEXT("/a/a/:aa/:a")) == 1);
}

static void test_cookies(void) {
    static const char HEADERS[] =
        "Host: x\nCookie: a=1; ab=2;c=\"x y\" ;bad; e=; f=%3B%zz%C3%A4\nX: y\ncookie: g=3; a=9\n";
    static const struct {
        const char *name;
        const char *value;
    } CASES[] = {
        {"a", "1"}, {"ab", "2"}, {"c", "x y"}, {"e", ""}, {"f", ";%zz\xc3\xa4"}, {"g", "3"},
        {"A", nullptr}, {"b", nullptr}, {"bad", nullptr}, {"", nullptr}, {"X", nullptr},
    };
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        axon_str_t out;
        bool found = axon_http_cookie(TEXT(HEADERS), TEXT(CASES[i].name), &out) == 1;
        CHECK(found == (CASES[i].value != nullptr));
        CHECK(is(out, found ? CASES[i].value : ""));
    }
    axon_str_t out;
    CHECK(axon_http_set_cookie(TEXT("a"), TEXT("x; y\n"), -1, &out) == 1);
    CHECK(is(out, "a=x%3B%20y%0A; Path=/; HttpOnly; SameSite=Lax"));
    CHECK(axon_http_set_cookie(TEXT("a"), TEXT(""), 0, &out) == 1);
    CHECK(is(out, "a=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0"));
    CHECK(axon_http_set_cookie(TEXT("a;b"), TEXT(""), 0, &out) == 0);
    CHECK(is(out, "a;b: this is no name for a cookie"));
}

static void put_file(const char *folder, const char *name, const char *text) {
    char path[600];
    (void)snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *f = fopen(path, "w");
    CHECK(f != nullptr);
    if (f != nullptr) {
        (void)fputs(text, f);
        (void)fclose(f);
    }
}

/* The status for a path, and what it gives: the text of the file, or where to go. */
static bool gives(const char *folder, const char *path, size_t path_len, int64_t status,
                  const char *want) {
    axon_str_t found;
    axon_http_find_file(TEXT(folder), TEXT("/s/*"), path, (int64_t)path_len, TEXT(""), &found);
    int64_t got = axon_http_status(found.ptr, found.len);
    int64_t end = axon_http_body_end(found.ptr, found.len);
    bool ok = got == status;
    if (!ok) {
        fprintf(stderr, "%s: %lld\n", path, (long long)got);
    }
    if (got == 200) {
        axon_str_t text;
        ok = axon_http_read_file(found.ptr, end, &text) == 1 && is(text, want) && ok;
    } else if (got == 301) {
        size_t len = strlen(want);
        ok = (size_t)found.len > 10 + len && memcmp(found.ptr + 10, want, len) == 0 &&
             found.ptr[10 + len] == '\n' && ok;
    }
    axon_rc_release(found.owner);
    return ok;
}

static void test_files(void) {
    char top[] = "/tmp/axon_site_XXXXXX";
    CHECK(mkdtemp(top) != nullptr);
    char folder[300];
    char path[600];
    (void)snprintf(folder, sizeof folder, "%s/public", top);
    CHECK(mkdir(folder, 0700) == 0);
    static const char *const FOLDERS[] = {"a b", ".git", ".well-known", "empty"};
    for (size_t i = 0; i < 4; i++) {
        (void)snprintf(path, sizeof path, "%s/%s", folder, FOLDERS[i]);
        CHECK(mkdir(path, 0700) == 0);
    }
    (void)snprintf(path, sizeof path, "%s/public2", top);
    CHECK(mkdir(path, 0700) == 0);
    put_file(top, "secret", "secret");
    put_file(top, "public2/x", "secret");
    put_file(folder, "index.html", "start");
    put_file(folder, "x.CSS", "css");
    put_file(folder, "a b/index.html", "sub");
    put_file(folder, ".git/config", "secret");
    put_file(folder, ".env", "secret");
    put_file(folder, ".well-known/y", "known");
    static const char *const LINKS[][2] = {
        {"../secret", "out"}, {"../public2", "out2"}, {"x.CSS", "in"}, {"/", "root"}};
    for (size_t i = 0; i < 4; i++) {
        (void)snprintf(path, sizeof path, "%s/%s", folder, LINKS[i][1]);
        CHECK(symlink(LINKS[i][0], path) == 0);
    }
    (void)snprintf(path, sizeof path, "%s/pipe", folder);
    CHECK(mkfifo(path, 0600) == 0);

#define GIVES(path, status, want) CHECK(gives(folder, path, sizeof(path) - 1, status, want))
    GIVES("/s/", 200, "start");
    GIVES("/s", 301, "/s/");
    GIVES("/s/x.CSS", 200, "css");
    GIVES("/s/in", 200, "css");
    GIVES("/s/a b", 301, "/s/a%20b/");
    GIVES("/s/a b/", 200, "sub");
    GIVES("/s/.well-known/y", 200, "known");
    GIVES("/s/a b/.well-known/y", 404, "");
    GIVES("/s/empty/", 404, "");
    GIVES("/s/none", 404, "");
    GIVES("/s/x.CSS/", 404, "");
    GIVES("/s/x.CSS\0.png", 404, "");
    GIVES("/s/.git/config", 404, "");
    GIVES("/s/.env", 404, "");
    GIVES("/s/../secret", 404, "");
    GIVES("/s/a b/../../secret", 404, "");
    GIVES("/s/.", 404, "");
    GIVES("/s/..", 404, "");
    GIVES("/s//x.CSS", 404, "");
    GIVES("/s/out", 404, "");
    GIVES("/s/out2/x", 404, "");
    GIVES("/s/out2", 404, "");
    GIVES("/s/root/etc/passwd", 404, "");
    GIVES("/s/pipe", 404, "");
    GIVES("/t/x.CSS", 404, "");

    /* What the browser has already is not sent again. */
    axon_str_t found;
    axon_http_find_file(TEXT(folder), TEXT("/s/*"), TEXT("/s/x.CSS"), TEXT(""), &found);
    const char *tag = memmem(found.ptr, (size_t)found.len, "ETag: ", 6);
    CHECK(tag != nullptr && memmem(found.ptr, (size_t)found.len, "text/css", 8) != nullptr);
    if (tag != nullptr) {
        char tags[200];
        const char *nl = memchr(tag, '\n', (size_t)(found.ptr + found.len - tag));
        (void)snprintf(tags, sizeof tags, "\"1-2\", W/%.*s", (int)(nl - tag - 6), tag + 6);
        static const char *const OTHERS[] = {"*", "\"1-2\"", "x"};
        for (size_t i = 0; i < 4; i++) {
            const char *has = i == 0 ? tags : OTHERS[i - 1];
            axon_str_t again;
            axon_http_find_file(TEXT(folder), TEXT("/s/*"), TEXT("/s/x.CSS"), TEXT(has), &again);
            CHECK(axon_http_status(again.ptr, again.len) == (i < 2 ? 304 : 200));
            axon_rc_release(again.owner);
        }
    }
    axon_rc_release(found.owner);

    char command[400];
    (void)snprintf(command, sizeof command, "rm -rf '%s'", top);
    CHECK(system(command) == 0);
}

static void test_html(void) {
    axon_str_t out;
    axon_html_escape(TEXT("a<b> & \"c\" 'd'"), &out);
    CHECK(is(out, "a&lt;b&gt; &amp; &quot;c&quot; &#39;d&#39;"));
    axon_html_escape(nullptr, 0, &out);
    CHECK(is(out, ""));
    static const char JSON[] = "{\"a\":\"<{{b}}>\\n\\\"\\u0001\\\\\",\"b\":2.5,\"c\":null,"
                               "\"d\":[1,{\"x\":\"}],\"}],\"e\\\"\":true,\"\":\"none\"}";
    static const struct {
        const char *page;
        const char *want;
    } CASES[] = {
        {"", ""},
        {"no { place }", "no { place }"},
        {"{{a}}", "&lt;{{b}}&gt;\n&quot;\x01\\"},
        {"{{{a}}}", "<{{b}}>\n\"\x01\\"},
        {"x{{ b }}{{b}}y", "x2.52.5y"},
        {"[{{c}}]", "[]"},
        {"{{{d}}}", "[1,{\"x\":\"}],\"}]"},
        {"{{d}}", "[1,{&quot;x&quot;:&quot;}],&quot;}]"},
        {"{{e\"}}", "true"},
        {"{{}}", "none"},
        {"{{none}} {{b}}", "{{none}} 2.5"},
        {"{{b", "{{b"},
        {"{{b}", "{{b}"},
        {"{{{b}}", "{2.5"},
        {"{{", "{{"},
        {"{{{", "{{{"},
        {"{", "{"},
        {"{{{{b}}}}", "{2.5}"},
        {"{{x{{b}}", "{{x2.5"},
    };
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        axon_html_fill(TEXT(CASES[i].page), TEXT(JSON), &out);
        CHECK(is(out, CASES[i].want));
    }
    axon_html_fill(TEXT("{{b}}"), TEXT("{}"), &out);
    CHECK(is(out, "{{b}}"));
    axon_html_fill(TEXT("{{b}}"), TEXT("[\"b\",1]"), &out);
    CHECK(is(out, "{{b}}"));
}

int main(void) {
    RUN(test_routes);
    RUN(test_cookies);
    RUN(test_files);
    RUN(test_html);
    return test_failures != 0;
}
