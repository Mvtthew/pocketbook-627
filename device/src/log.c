/* log.c: thread-safe line logger. See log.h. */
#include "log.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LOG_ROTATE_BYTES (256L * 1024)

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_fp;          /* NULL = stderr */
static char *g_path;        /* NULL when logging to stderr */
static int g_level = PBM_LOG_INFO;
static long g_size;
static pthread_t g_main;
static int g_have_main;

static const char *const g_names[] = { "ERROR", "WARN", "INFO", "DEBUG" };

/* Caller holds g_mu. */
static void rotate_locked(void)
{
    size_t len = strlen(g_path);
    char *old = malloc(len + 3);
    if (!old)
        return;
    memcpy(old, g_path, len);
    memcpy(old + len, ".1", 3);
    fclose(g_fp);
    remove(old);
    rename(g_path, old);
    free(old);
    g_fp = fopen(g_path, "w");
    g_size = 0;
}

int log_open(const char *path, int level)
{
    int rc = 0;
    pthread_mutex_lock(&g_mu);
    if (g_fp)
        fclose(g_fp);
    g_fp = NULL;
    free(g_path);
    g_path = NULL;
    g_size = 0;
    g_level = level;
    g_main = pthread_self();
    g_have_main = 1;
    if (path) {
        g_fp = fopen(path, "a");
        if (g_fp) {
            g_path = strdup(path);
            if (!g_path) {
                fclose(g_fp);
                g_fp = NULL;
                rc = -1;
            } else {
                fseek(g_fp, 0, SEEK_END);
                g_size = ftell(g_fp);
                if (g_size < 0)
                    g_size = 0;
            }
        } else {
            rc = -1;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return rc;
}

void log_close(void)
{
    pthread_mutex_lock(&g_mu);
    if (g_fp)
        fclose(g_fp);
    g_fp = NULL;
    free(g_path);
    g_path = NULL;
    g_size = 0;
    pthread_mutex_unlock(&g_mu);
}

void log_msg(int lvl, const char *fmt, ...)
{
    if (lvl < PBM_LOG_ERROR)
        lvl = PBM_LOG_ERROR;
    if (lvl > PBM_LOG_DEBUG)
        lvl = PBM_LOG_DEBUG;

    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    size_t mlen = strlen(msg);
    while (mlen > 0 && (msg[mlen - 1] == '\n' || msg[mlen - 1] == '\r'))
        msg[--mlen] = '\0';

    char ts[32];
    time_t now = time(NULL);
    struct tm tm;
    if (localtime_r(&now, &tm))
        strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
    else
        snprintf(ts, sizeof ts, "%lld", (long long)now);

    pthread_mutex_lock(&g_mu);
    if (lvl > g_level) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    const char *tag = (!g_have_main || pthread_equal(pthread_self(), g_main)) ? "ui" : "net";
    FILE *out = g_fp ? g_fp : stderr;
    int w = fprintf(out, "[%s] %s [%s] %s\n", ts, g_names[lvl], tag, msg);
    fflush(out);
    if (g_fp && w > 0) {
        g_size += w;
        if (g_size >= LOG_ROTATE_BYTES)
            rotate_locked();
    }
    pthread_mutex_unlock(&g_mu);
}
