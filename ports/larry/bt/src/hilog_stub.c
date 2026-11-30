/*
 * Link-time stand-in for the phone's /system/lib64/libhilog.so: only its name and the one symbol
 * libbt_vendor.z.so imports.  Never installed.
 */
int HiLogPrint(int type, int level, unsigned int domain, const char *tag, const char *fmt, ...);

int HiLogPrint(int type, int level, unsigned int domain, const char *tag, const char *fmt, ...)
{
    (void)type;
    (void)level;
    (void)domain;
    (void)tag;
    (void)fmt;
    return 0;
}
