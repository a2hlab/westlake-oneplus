/* Just enough of OpenHarmony's inner hilog/log.h (base/hiviewdfx/hilog, log_c.h) to build
 * the GNSS vendor library outside the OH tree with the NDK.  The real HiLogPrint comes
 * from /system/lib64/libhilog.so on the phone. */
#ifndef N30_SHIM_HILOG_LOG_H
#define N30_SHIM_HILOG_LOG_H
#ifdef __cplusplus
extern "C" {
#endif
typedef enum { LOG_APP = 0, LOG_INIT = 1, LOG_CORE = 3, LOG_KMSG = 4 } LogType;
typedef enum { LOG_DEBUG = 3, LOG_INFO = 4, LOG_WARN = 5, LOG_ERROR = 6, LOG_FATAL = 7 } LogLevel;
int HiLogPrint(LogType type, LogLevel level, unsigned int domain, const char *tag, const char *fmt, ...)
    __attribute__((__format__(os_log, 5, 6)));
#ifdef __cplusplus
}
#endif
#endif
