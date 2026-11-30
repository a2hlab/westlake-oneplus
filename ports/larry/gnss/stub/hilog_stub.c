/* link-time stand-in for the phone's libhilog.so (only the symbol name matters) */
int HiLogPrint(int type, int level, unsigned int domain, const char *tag, const char *fmt, ...) { return 0; }
