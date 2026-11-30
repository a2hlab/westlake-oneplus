// Removes a small directory tree with c_utils, the way OpenHarmony's services do, and says
// whether it went.  On a kernel without faccessat2 (before 5.8) the stock library fails here;
// with remove-without-faccessat2.patch it must not.
//
// usage: rmtest DIRECTORY      (a name that does not exist yet, in a directory that does)
//
// The tree holds files, nested directories, a link to nowhere and a link to a directory
// outside the tree -- which has to be still there, with its file, afterwards.
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "directory_ex.h"

namespace {

bool Put(const std::string &path)
{
    int fd = open(path.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    bool ok = write(fd, "x", 1) == 1;
    close(fd);
    return ok;
}

bool Exists(const std::string &path)
{
    struct stat st;
    return lstat(path.c_str(), &st) == 0;
}

bool Plant(const std::string &root, const std::string &outside)
{
    return mkdir(root.c_str(), 0700) == 0 && Put(root + "/a") && mkdir((root + "/d").c_str(), 0700) == 0 &&
        Put(root + "/d/b") && mkdir((root + "/d/e").c_str(), 0700) == 0 && Put(root + "/d/e/c") &&
        mkdir((root + "/empty").c_str(), 0700) == 0 && symlink("nowhere", (root + "/dangling").c_str()) == 0 &&
        symlink(outside.c_str(), (root + "/d/outside").c_str()) == 0;
}

// What a failed removal left behind, by the names Plant() used.
void Sweep(const std::string &root)
{
    for (const char *name : {"/d/e/c", "/d/b", "/d/outside", "/a", "/dangling"}) {
        unlink((root + name).c_str());
    }
    for (const char *name : {"/d/e", "/d", "/empty", ""}) {
        rmdir((root + name).c_str());
    }
}

// The library this process really uses.
std::string Mapped()
{
    std::string found = "?";
    FILE *maps = fopen("/proc/self/maps", "re");
    char line[512];
    while (maps && fgets(line, sizeof(line), maps)) {
        if (strstr(line, "libutils.z.so")) {
            char *path = strchr(line, '/');
            if (path) {
                path[strcspn(path, "\n")] = 0;
                found = path;
                break;
            }
        }
    }
    if (maps) {
        fclose(maps);
    }
    return found;
}

}  // namespace

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: rmtest DIRECTORY   (a name that does not exist yet)\n");
        return 2;
    }
    const std::string base = argv[1];
    const std::string outside = base + ".outside";
    if (Exists(base + ".1") || Exists(base + ".2") || Exists(outside)) {
        fprintf(stderr, "%s.1, .2 or .outside exists already\n", base.c_str());
        return 2;
    }
    printf("library: %s\n", Mapped().c_str());
    if (mkdir(outside.c_str(), 0700) || !Put(outside + "/stays")) {
        perror(outside.c_str());
        return 2;
    }
    int failed = 0;
    struct {
        const char *name;
        bool (*remove)(const std::string &);
        const char *suffix;
    } const cases[] = {
        {"ForceRemoveDirectory", OHOS::ForceRemoveDirectory, ".1"},
        {"ForceRemoveDirectoryBMS", OHOS::ForceRemoveDirectoryBMS, ".2"},
    };
    for (const auto &c : cases) {
        const std::string root = base + c.suffix;
        if (!Plant(root, outside)) {
            perror(root.c_str());
            Sweep(root);
            failed++;
            continue;
        }
        errno = 0;
        const bool said = c.remove(root);
        const int error = errno;
        const bool gone = !Exists(root);
        const bool kept = Exists(outside + "/stays");
        printf("%s: returned %s (errno %d); the tree is %s; the directory a link in it led to is %s\n", c.name,
               said ? "true" : "false", error, gone ? "gone" : "STILL THERE", kept ? "untouched" : "DAMAGED");
        if (!gone) {
            Sweep(root);
        }
        if (!said || !gone || !kept) {
            failed++;
        }
    }
    unlink((outside + "/stays").c_str());
    rmdir(outside.c_str());
    printf(failed ? "FAILED\n" : "ok\n");
    return failed ? 1 : 0;
}
