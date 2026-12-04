/* test_config.c: config_defaults / config_load / config_write_sample. */
#include "../src/config.h"
#include "../src/log.h"
#include "testutil.h"

#include <pthread.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_dir[512];

static const char *tmp_path(const char *name)
{
    static char buf[600];
    snprintf(buf, sizeof buf, "%s/%s", g_dir, name);
    return buf;
}

static const char *write_file(const char *name, const char *text)
{
    const char *p = tmp_path(name);
    FILE *f = fopen(p, "wb");
    if (!f) {
        perror(p);
        exit(2);
    }
    fputs(text, f);
    fclose(f);
    return p;
}

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    if (b)
        b[n] = '\0';
    fclose(f);
    return b;
}

static void check_defaults(const pbm_config *c)
{
    CHECK_STR(c->server_url, "http://192.168.1.10:8080");
    CHECK_INT(c->mode, MODE_SSE);
    CHECK_INT(c->poll_interval_sec, 30);
    CHECK_INT(c->sse_timeout_sec, 40);
    CHECK_INT(c->full_refresh_every, 20);
    CHECK_INT(c->log_level, PBM_LOG_INFO);
}

static void test_defaults_and_missing(void)
{
    pbm_config c;
    config_defaults(&c);
    check_defaults(&c);
    char err[256] = "x";
    CHECK_INT(config_load(&c, tmp_path("does-not-exist.cfg"), err, sizeof err), 1);
    check_defaults(&c);
}

static void test_values(void)
{
    pbm_config c;
    config_defaults(&c);
    char err[256];
    const char *p = write_file("ok.cfg",
                               "# comment\n"
                               "\n"
                               "   server_url   =   http://10.0.0.2:9000//  \n"
                               "\tmode=poll\n"
                               "poll_interval_sec = 12\n"
                               "  # indented comment = ignored\n"
                               "sse_timeout_sec = 100\n"
                               "full_refresh_every = 7\n"
                               "log_level = DEBUG\n"
                               "some_future_key = whatever\n");
    CHECK_INT(config_load(&c, p, err, sizeof err), 0);
    CHECK_STR(err, "");
    CHECK_STR(c.server_url, "http://10.0.0.2:9000");
    CHECK_INT(c.mode, MODE_POLL);
    CHECK_INT(c.poll_interval_sec, 12);
    CHECK_INT(c.sse_timeout_sec, 100);
    CHECK_INT(c.full_refresh_every, 7);
    CHECK_INT(c.log_level, PBM_LOG_DEBUG);
}

static void test_clamp(void)
{
    pbm_config c;
    config_defaults(&c);
    char err[256];
    const char *p = write_file("clamp.cfg",
                               "poll_interval_sec = 1\n"
                               "sse_timeout_sec = 99999\n"
                               "full_refresh_every = 0\n");
    CHECK_INT(config_load(&c, p, err, sizeof err), 0);
    CHECK_INT(c.poll_interval_sec, 5);
    CHECK_INT(c.sse_timeout_sec, 600);
    CHECK_INT(c.full_refresh_every, 1);

    p = write_file("clamp2.cfg",
                   "poll_interval_sec = 99999999999999999999\n"
                   "sse_timeout_sec = -5\n"
                   "full_refresh_every = 1001\n");
    CHECK_INT(config_load(&c, p, err, sizeof err), 0);
    CHECK_INT(c.poll_interval_sec, 3600);
    CHECK_INT(c.sse_timeout_sec, 20);
    CHECK_INT(c.full_refresh_every, 1000);
}

static void test_bad_lines(void)
{
    pbm_config c;
    config_defaults(&c);
    char err[512];
    const char *p = write_file("bad.cfg",
                               "mode = websocket\n"           /* 1 bad */
                               "poll_interval_sec = 60\n"     /* 2 ok */
                               "no equals sign here\n"        /* 3 bad */
                               "sse_timeout_sec = abc\n"      /* 4 bad */
                               "full_refresh_every = 10x\n"   /* 5 bad */
                               "log_level = verbose\n"        /* 6 bad */
                               "= value\n"                    /* 7 bad */
                               "server_url = ///\n"           /* 8 bad */
                               "log_level = warn\n");         /* 9 ok */
    CHECK_INT(config_load(&c, p, err, sizeof err), -1);
    CHECK_INT(c.mode, MODE_SSE);
    CHECK_INT(c.poll_interval_sec, 60);
    CHECK_INT(c.sse_timeout_sec, 40);
    CHECK_INT(c.full_refresh_every, 20);
    CHECK_INT(c.log_level, PBM_LOG_WARN);
    CHECK_STR(c.server_url, "http://192.168.1.10:8080");
    CHECK(strstr(err, "line 1:") != NULL);
    CHECK(strstr(err, "line 2:") == NULL);
    CHECK(strstr(err, "line 3:") != NULL);
    CHECK(strstr(err, "line 4:") != NULL);
    CHECK(strstr(err, "line 5:") != NULL);
    CHECK(strstr(err, "line 6:") != NULL);
    CHECK(strstr(err, "line 7:") != NULL);
    CHECK(strstr(err, "line 8:") != NULL);
    CHECK(strstr(err, "line 9:") == NULL);

    /* small error buffer: truncated, still terminated; NULL err is allowed */
    char small[8];
    CHECK_INT(config_load(&c, p, small, sizeof small), -1);
    CHECK(strlen(small) < sizeof small);
    CHECK_INT(config_load(&c, p, NULL, 0), -1);

    /* over-long line */
    char big[3000];
    memset(big, 'a', sizeof big);
    memcpy(big, "server_url = ", 13);
    big[sizeof big - 2] = '\n';
    big[sizeof big - 1] = '\0';
    char text[3100];
    snprintf(text, sizeof text, "%smode = poll\n", big);
    p = write_file("long.cfg", text);
    config_defaults(&c);
    CHECK_INT(config_load(&c, p, err, sizeof err), -1);
    CHECK(strstr(err, "line 1:") != NULL);
    CHECK_STR(c.server_url, "http://192.168.1.10:8080");
    CHECK_INT(c.mode, MODE_POLL);
}

static void test_crlf_bom(void)
{
    pbm_config c;
    config_defaults(&c);
    char err[256];
    const char *p = write_file("crlf.cfg",
                               "\xEF\xBB\xBFmode = poll\r\n"
                               "# comment\r\n"
                               "\r\n"
                               "server_url = http://h:1/\r\n"
                               "poll_interval_sec = 15\r\n"
                               "log_level = error"); /* no final newline */
    CHECK_INT(config_load(&c, p, err, sizeof err), 0);
    CHECK_STR(err, "");
    CHECK_INT(c.mode, MODE_POLL);
    CHECK_STR(c.server_url, "http://h:1");
    CHECK_INT(c.poll_interval_sec, 15);
    CHECK_INT(c.log_level, PBM_LOG_ERROR);
}

static void test_sample(void)
{
    const char *p = tmp_path("sample.cfg");
    CHECK_INT(config_write_sample(p), 0);
    char *text = read_file(p);
    CHECK(text != NULL);
    if (text)
        CHECK_STR(text, config_sample_text);
    free(text);

    /* the sample loads cleanly and equals the defaults */
    pbm_config c;
    config_defaults(&c);
    c.poll_interval_sec = 999;
    c.mode = MODE_POLL;
    c.log_level = PBM_LOG_DEBUG;
    char err[256];
    CHECK_INT(config_load(&c, p, err, sizeof err), 0);
    check_defaults(&c);

    /* the shipped pbmonitor.cfg.sample has the same text */
    char shipped[1024];
    snprintf(shipped, sizeof shipped, "%s", __FILE__);
    char *slash = strrchr(shipped, '/');
    if (slash)
        *slash = '\0';
    else
        snprintf(shipped, sizeof shipped, ".");
    strncat(shipped, "/../pbmonitor.cfg.sample", sizeof shipped - strlen(shipped) - 1);
    char *disk = read_file(shipped);
    if (!disk) {
        fprintf(stderr, "note: %s not found, shipped sample not compared\n", shipped);
    } else {
        CHECK_STR(disk, config_sample_text);
        free(disk);
    }

    CHECK_INT(config_write_sample(tmp_path("no-such-dir/x.cfg")), -1);
}

static void *log_thread(void *arg)
{
    (void)arg;
    LOGW("from worker %d", 7);
    return NULL;
}

/* log.c has no test file of its own: format, thread tag, level, rotation. */
static void test_log(void)
{
    char path[600], old[610];
    snprintf(path, sizeof path, "%s", tmp_path("pbmonitor.log"));
    snprintf(old, sizeof old, "%s.1", path);
    CHECK_INT(log_open(path, PBM_LOG_INFO), 0);
    LOGI("hello %s", "world");
    LOGD("debug is filtered");
    pthread_t th;
    CHECK_INT(pthread_create(&th, NULL, log_thread, NULL), 0);
    pthread_join(th, NULL);
    char *text = read_file(path);
    CHECK(text != NULL);
    if (text) {
        CHECK(text[0] == '[' && text[20] == ']');
        CHECK(strstr(text, "] INFO [ui] hello world\n") != NULL);
        CHECK(strstr(text, "] WARN [net] from worker 7\n") != NULL);
        CHECK(strstr(text, "debug is filtered") == NULL);
        free(text);
    }
    char line[200];
    memset(line, 'x', sizeof line - 1);
    line[sizeof line - 1] = '\0';
    for (int i = 0; i < 1400; i++) /* ~1400 * 230 bytes > 256 KB */
        LOGE("%s", line);
    struct stat st;
    CHECK(stat(old, &st) == 0);
    CHECK(st.st_size >= 256 * 1024);
    CHECK(stat(path, &st) == 0 && st.st_size < 256 * 1024);
    CHECK_INT(log_open(tmp_path("no-such-dir/x.log"), PBM_LOG_ERROR), -1);
    log_close();
}

int main(void)
{
    const char *t = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/pbm_test_config_XXXXXX", t && *t ? t : "/tmp");
    if (!mkdtemp(g_dir)) {
        perror("mkdtemp");
        return 2;
    }
    log_open(NULL, PBM_LOG_ERROR); /* keep expected warnings quiet */

    test_defaults_and_missing();
    test_values();
    test_clamp();
    test_bad_lines();
    test_crlf_bom();
    test_sample();
    test_log();

    char cmd[700];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir);
    if (system(cmd) != 0)
        fprintf(stderr, "note: could not remove %s\n", g_dir);
    log_close();
    return TEST_DONE("test_config");
}
