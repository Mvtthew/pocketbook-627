/* log.h: thread-safe line logger (stdio only). No InkView. */
#ifndef PBM_LOG_H
#define PBM_LOG_H

#define PBM_LOG_ERROR 0
#define PBM_LOG_WARN  1
#define PBM_LOG_INFO  2
#define PBM_LOG_DEBUG 3

/* Open the log at `path` (NULL = stderr) and record the calling thread as
 * the UI ("ui") thread; all others are tagged "net". Lines above `level`
 * are dropped. The file is rotated to <path>.1 at 256 KB.
 * Returns 0 ok, -1 if the file could not be opened (falls back to stderr). */
int  log_open(const char *path, int level);
void log_close(void);

/* Line format: [YYYY-mm-dd HH:MM:SS] LVL [ui|net] msg
 * Usable before log_open (writes to stderr at level info). */
void log_msg(int lvl, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

#define LOGE(...) log_msg(PBM_LOG_ERROR, __VA_ARGS__)
#define LOGW(...) log_msg(PBM_LOG_WARN, __VA_ARGS__)
#define LOGI(...) log_msg(PBM_LOG_INFO, __VA_ARGS__)
#define LOGD(...) log_msg(PBM_LOG_DEBUG, __VA_ARGS__)

#endif
