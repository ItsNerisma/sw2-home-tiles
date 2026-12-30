#define _DEFAULT_SOURCE

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "manager/http.h"
#include "manager/release.h"
#include "manager/update.h"
#include "shared/sha256.h"

/* A connection that delivers its bytes a few at a time. */
typedef struct {
    const char* data;
    size_t size;
    size_t offset;
    size_t step;
} Stream;

static int readStream(void* context, void* buffer, size_t size) {
    Stream* stream = context;
    size_t count = stream->size - stream->offset;
    if (count > stream->step) {
        count = stream->step;
    }
    if (count > size) {
        count = size;
    }
    memcpy(buffer, stream->data + stream->offset, count);
    stream->offset += count;
    return (int)count;
}

static char g_body[256];
static size_t g_body_size;

static bool keepBody(void* context, const void* data, size_t size) {
    (void)context;
    assert(g_body_size + size < sizeof(g_body));
    memcpy(g_body + g_body_size, data, size);
    g_body_size += size;
    return true;
}

/* Reads one whole answer. */
static bool readAnswer(const char* answer, size_t step, uint64_t max_size,
                       HttpResponse* head) {
    static HttpReader reader;
    Stream stream = {answer, strlen(answer), 0, step};
    httpReaderInit(&reader, (HttpSource){&stream, readStream});
    g_body_size = 0;
    memset(g_body, 0, sizeof(g_body));
    return httpReadHead(&reader, head) &&
           httpReadBody(&reader, head, max_size, keepBody, NULL);
}

static void testHttp(void) {
    HttpUrl url;
    assert(httpParseUrl("https://api.github.com/repos/a?b=1", &url));
    assert(strcmp(url.host, "api.github.com") == 0);
    assert(strcmp(url.path, "/repos/a?b=1") == 0);
    assert(!httpParseUrl("http://github.com/a", &url));
    assert(!httpParseUrl("https://github.com:8080/a", &url));
    assert(!httpParseUrl("https://user@github.com/a", &url));
    assert(!httpParseUrl("https://github.com", &url));
    assert(!httpParseUrl("https:///a", &url));
    assert(!httpParseUrl("https://github.com/a\r\nX: y", &url));

    static HttpResponse head;
    for (size_t step = 1; step < 40; step += 6) {
        assert(readAnswer("HTTP/1.1 200 OK\r\ncontent-length: 5\r\n\r\nhello",
                          step, 5, &head));
        assert(head.status == 200 && strcmp(g_body, "hello") == 0);
        assert(readAnswer("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
                          "\r\n3;x=1\r\nhel\r\n2\r\nlo\r\n0\r\nT: 1\r\n\r\n",
                          step, 5, &head));
        assert(strcmp(g_body, "hello") == 0);
    }
    assert(readAnswer("HTTP/1.1 302 Found\r\nLocation:  https://a.b/c \r\n"
                      "Content-Length: 0\r\n\r\n",
                      16, 0, &head));
    assert(head.status == 302 && strcmp(head.location, "https://a.b/c") == 0);

    /* Truncated, too long, and ending only when the connection closes */
    assert(!readAnswer("HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nhello", 4,
                       6, &head));
    assert(!readAnswer("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello", 4,
                       4, &head));
    assert(!readAnswer("HTTP/1.1 200 OK\r\n\r\nhello", 4, 100, &head));
    assert(!readAnswer("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                       "5\r\nhel",
                       4, 100, &head));
    assert(!readAnswer("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                       "3\r\nhel\r\nffffffffffffffff\r\n",
                       4, 100, &head));
    assert(!readAnswer("SSH-2.0\r\n\r\n", 4, 100, &head));
    printf("[PASS] update: URLs, headers, chunked and truncated bodies\n");
}

#define DIGEST_A \
    "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
#define ASSET(name, size) \
    "{\"url\":\"x\",\"name\":\"" name "\",\"uploader\":{\"name\":\"n\"}," \
    "\"size\":" size ",\"digest\":\"sha256:" DIGEST_A "\"," \
    "\"browser_download_url\":\"https://github.com/o/r/" name "\"}"

static void testRelease(void) {
    static Release release;
    /* Release notes can mention the keys the parser looks for. */
    assert(releaseParse(
        "{\"body\":\"\\\"tag_name\\\": \\u0041 ]}\",\"draft\":false,"
        "\"tag_name\" : \"v1.2.3\",\"assets\":[" ASSET("notes.txt", "1") ","
        ASSET("sw2-home-tiles.nso", "12") ", "
        ASSET("sw2-tile-manager.nro", "34") "]}",
        &release));
    assert(strcmp(release.tag, "v1.2.3") == 0);
    assert(release.plugin.size == 12 && release.companion.size == 34);
    assert(release.plugin.sha256[1] == 0x11 &&
           release.plugin.sha256[31] == 0xff);
    assert(strcmp(release.companion.url,
                  "https://github.com/o/r/sw2-tile-manager.nro") == 0);

    assert(!releaseParse("{\"tag_name\":\"v1.2.3\",\"assets\":[" ASSET(
                             "sw2-home-tiles.nso", "12") "]}",
                         &release));
    assert(!releaseParse(
        "{\"tag_name\":\"v1.2.3\",\"assets\":[" ASSET(
            "sw2-home-tiles.nso", "12") ",{\"name\":\"sw2-tile-manager.nro\","
        "\"size\":3,\"digest\":null,\"browser_download_url\":\"https://a/b\"}]}",
        &release));
    assert(!releaseParse("{\"message\":\"Not Found\"}", &release));
    assert(!releaseParse("{\"tag_name\":\"v1\",\"assets\":[{\"name\":\"a",
                         &release));
    assert(!releaseParse("", &release));

    assert(releaseIsNewer("v0.5.0", "0.4.0"));
    assert(releaseIsNewer("v0.10.0", "0.9.9"));
    assert(releaseIsNewer("v1.0.0", "v0.9.9"));
    assert(!releaseIsNewer("v0.4.0", "0.4.0"));
    assert(!releaseIsNewer("v0.3.9", "0.4.0"));
    assert(!releaseIsNewer("v0.5", "0.4.0"));
    assert(!releaseIsNewer("v0.5.0-rc1", "0.4.0"));
    printf("[PASS] update: release parsing and versions\n");
}

#define PLUGIN "plugin.nso"
#define COMPANION "companion.nro"

static const char* g_served_plugin;
static const char* g_served_companion;
static int g_restarts;
static int g_failed_restarts;
static uint64_t g_progress;

static bool fakeFetch(const char* url, uint64_t max_size, HttpSink sink,
                      void* context, char* error, size_t error_cap) {
    const char* data =
        strcmp(url, "plugin") == 0 ? g_served_plugin : g_served_companion;
    if (!data) {
        (void)snprintf(error, error_cap, "offline");
        return false;
    }
    (void)max_size;
    return sink(context, data, strlen(data));
}

static bool fakeRestart(char* error, size_t error_cap) {
    g_restarts++;
    if (g_failed_restarts > 0) {
        g_failed_restarts--;
        (void)snprintf(error, error_cap, "crashed");
        return false;
    }
    return true;
}

static void fakeProgress(void* context, uint64_t done, uint64_t total) {
    (void)context;
    assert(done <= total);
    g_progress = done;
}

static void writeText(const char* path, const char* text) {
    FILE* file = fopen(path, "wb");
    assert(file && fputs(text, file) >= 0 && fclose(file) == 0);
}

static void expectText(const char* path, const char* expected) {
    char text[64] = {0};
    FILE* file = fopen(path, "rb");
    assert(file);
    (void)!fread(text, 1, sizeof(text) - 1, file);
    assert(fclose(file) == 0 && strcmp(text, expected) == 0);
}

static void describe(ReleaseAsset* asset, const char* url, const char* text) {
    (void)snprintf(asset->url, sizeof(asset->url), "%s", url);
    asset->size = strlen(text);
    sha256_oneshot(text, strlen(text), asset->sha256);
}

static bool install(const char* companion_path, UpdateResult* result,
                    char* error) {
    static Release release;
    describe(&release.plugin, "plugin", "new plugin");
    describe(&release.companion, "companion", "new companion");
    const UpdatePaths paths = {PLUGIN, companion_path};
    const UpdateConsole console = {fakeFetch, fakeRestart, fakeProgress, NULL};
    g_restarts = 0;
    g_progress = 0;
    return updateInstall(&release, &paths, &console, result, error, 128);
}

static void reset(void) {
    writeText(PLUGIN, "old plugin");
    writeText(COMPANION, "old companion");
    (void)unlink(PLUGIN ".bak");
    g_served_plugin = "new plugin";
    g_served_companion = "new companion";
    g_failed_restarts = 0;
}

static void expectNoLeftovers(void) {
    assert(access(PLUGIN ".new", F_OK) != 0);
    assert(access(COMPANION ".new", F_OK) != 0);
    assert(access(COMPANION ".bak", F_OK) != 0);
}

static void testInstall(void) {
    UpdateResult result;
    char error[128] = "";

    assert(!install(COMPANION, &result, error));
    assert(strstr(error, "not in /kaihen/plugins"));
    assert(access(PLUGIN, F_OK) != 0);

    reset();
    assert(install(COMPANION, &result, error));
    assert(result.plugin_replaced && result.companion_replaced);
    assert(g_restarts == 1 && g_progress == 23);
    expectText(PLUGIN, "new plugin");
    expectText(COMPANION, "new companion");
    expectText(PLUGIN ".bak", "old plugin");
    expectNoLeftovers();
    printf("[PASS] update: both files replaced, old plugin kept\n");

    /* Files that already match are left alone. */
    writeText(COMPANION, "old companion");
    assert(install(COMPANION, &result, error));
    assert(!result.plugin_replaced && result.companion_replaced);
    assert(g_restarts == 0 && g_progress == 13);
    assert(install(COMPANION, &result, error));
    assert(!result.plugin_replaced && !result.companion_replaced);
    reset();
    assert(install(NULL, &result, error));
    assert(result.plugin_replaced && !result.companion_replaced);
    expectText(COMPANION, "old companion");
    printf("[PASS] update: unchanged files are skipped\n");

    reset();
    g_served_companion = NULL;
    assert(!install(COMPANION, &result, error));
    assert(strcmp(error, "offline") == 0 && g_restarts == 0);
    expectText(PLUGIN, "old plugin");
    expectText(COMPANION, "old companion");
    expectNoLeftovers();

    reset();
    g_served_plugin = "bad plugin"; /* Same size, other content */
    assert(!install(COMPANION, &result, error));
    assert(strstr(error, "damaged") && g_restarts == 0);
    expectText(PLUGIN, "old plugin");
    expectNoLeftovers();
    printf("[PASS] update: a failed or damaged download changes nothing\n");

    reset();
    g_failed_restarts = 1;
    assert(!install(COMPANION, &result, error));
    assert(g_restarts == 2 && strstr(error, "crashed") &&
           strstr(error, "running again"));
    assert(!result.plugin_replaced && !result.companion_replaced);
    expectText(PLUGIN, "old plugin");
    expectText(COMPANION, "old companion");
    expectNoLeftovers();

    reset();
    g_failed_restarts = 2;
    assert(!install(COMPANION, &result, error));
    assert(strstr(error, "Restart the console"));
    expectText(PLUGIN, "old plugin");
    printf("[PASS] update: a plugin that fails to start is rolled back\n");
}

int main(void) {
    char root[] = "/tmp/home-tiles-update.XXXXXX";
    assert(mkdtemp(root) && chdir(root) == 0);
    testHttp();
    testRelease();
    testInstall();
    return 0;
}
