#include <stdarg.h>
#include <stdio.h>

int __android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap)
{
    (void)prio;
    fprintf(stderr, "[%s] ", tag ? tag : "qseecomd");
    int n = vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    fflush(stderr);
    return n;
}

int __android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = __android_log_vprint(prio, tag, fmt, ap);
    va_end(ap);
    return n;
}
