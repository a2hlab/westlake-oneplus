/* mapsprobe: does this process's /proc/self/maps parse, after it started threads?
 *
 * Starts 16 threads that wait, writes over its own stack (where the C library formatted the
 * threads' names), then reads /proc/self/maps the way a strict parser does
 * (android::procinfo::ReadMapFile, which Bugsnag's unwinder and libunwindstack use): every
 * line "start-end perms offset major:minor inode [name]".  Prints the lines that do not parse
 * and how the threads' regions are named.  Run it as is (the system's C library) and through a
 * C library to test:  /path/to/ld-musl-aarch64.so.1 ./mapsprobe
 */
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t done = PTHREAD_COND_INITIALIZER;
static int stop;

static void *wait_for_stop(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&lock);
    while (!stop) pthread_cond_wait(&done, &lock);
    pthread_mutex_unlock(&lock);
    return NULL;
}

static __attribute__((noinline)) void scribble(int depth)
{
    volatile char junk[512];
    for (size_t i = 0; i < sizeof(junk); i++) junk[i] = (char)(i * 7 + depth);
    junk[11] = '\n';
    if (depth > 0) scribble(depth - 1);
}

static int hex(const char **p)
{
    const char *s = *p;
    while (isxdigit((unsigned char)**p)) (*p)++;
    return *p > s;
}

/* one line, as a strict parser reads it; the name is the rest of the line */
static int parses(const char *line, const char **name)
{
    const char *p = line;
    if (!hex(&p) || *p++ != '-' || !hex(&p) || *p++ != ' ') return 0;
    for (int i = 0; i < 4; i++, p++) if (!strchr(i == 3 ? "ps" : (i == 0 ? "r-" : i == 1 ? "w-" : "x-"), *p)) return 0;
    if (*p++ != ' ' || !hex(&p) || *p++ != ' ' || !hex(&p) || *p++ != ':' || !hex(&p) || *p++ != ' ') return 0;
    if (!isdigit((unsigned char)*p)) return 0;
    while (isdigit((unsigned char)*p)) p++;
    if (*p && *p != ' ') return 0;
    while (*p == ' ') p++;
    *name = p;
    return 1;
}

int main(void)
{
    pthread_t threads[16];
    for (int i = 0; i < 16; i++) pthread_create(&threads[i], NULL, wait_for_stop, NULL);
    scribble(8);

    char *maps = NULL;
    size_t size = 0;
    FILE *f = fopen("/proc/self/maps", "r");
    if (f == NULL) { perror("/proc/self/maps"); return 2; }
    FILE *mem = open_memstream(&maps, &size);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) fwrite(buf, 1, n, mem);
    fclose(f);
    fclose(mem);

    int lines = 0, bad = 0, stack = 0, guard = 0, sigstack = 0, numbered = 0, other_anon = 0;
    for (char *line = strtok(maps, "\n"); line; line = strtok(NULL, "\n")) {
        const char *name;
        lines++;
        if (!parses(line, &name)) {
            if (bad++ < 5) printf("does not parse: \"%.80s\"\n", line);
            continue;
        }
        if (strncmp(name, "[anon:", 6)) continue;
        name += 6;
        if (!strncmp(name, "stack", 5) && (name[5] == ']' || name[5] == ':')) stack++, numbered += name[5] == ':';
        else if (!strncmp(name, "guard", 5) && (name[5] == ']' || name[5] == ':')) guard++, numbered += name[5] == ':';
        else if (!strncmp(name, "signal_stack", 12) && (name[12] == ']' || name[12] == ':')) sigstack++, numbered += name[12] == ':';
        else if (strncmp(name, "native_heap", 11) && strncmp(name, "cfi_shadow", 10) && !strstr(name, ".bss]")) other_anon++;
    }
    printf("%d lines, %d do not parse; regions named stack %d, guard %d, signal_stack %d (%d with a thread id), other anonymous names %d\n",
           lines, bad, stack, guard, sigstack, numbered, other_anon);

    pthread_mutex_lock(&lock);
    stop = 1;
    pthread_cond_broadcast(&done);
    pthread_mutex_unlock(&lock);
    for (int i = 0; i < 16; i++) pthread_join(threads[i], NULL);
    return bad ? 1 : 0;
}
