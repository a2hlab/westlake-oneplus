/* Mount the named OpenHarmony logical volumes from the N30's active super
 * metadata before transferring PID 1 to the unmodified OpenHarmony init. */
#define _GNU_SOURCE
#include "metadata_format.h"
#include "mbedtls/sha256.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <linux/reboot.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>

struct volume {
    const char *name, *label;
    int loop;
    bool writable;
    uint64_t sector, count;
};
static struct volume volumes[] = {
    {"ohroot_a", NULL, 4, false, 0, 0},
    {"ohvendor_a", "ohvendor", 5, false, 0, 0},
    {"ohdata_a", "ohdata", 6, true, 0, 0},
};

static _Noreturn void stop(const char *message)
{
    dprintf(2, "<3>larry-oh: %s (%d)\n", message, errno);
    if (getpid() != 1) exit(1);
    sleep(4);
    syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
            LINUX_REBOOT_CMD_RESTART2, "bootloader");
    for (;;) pause();
}

static void read_at(int fd, void *dst, size_t size, off_t offset)
{
    if (pread(fd, dst, size, offset) != (ssize_t)size) stop("short read");
}

static void check_digest(const void *buf, size_t len, const unsigned char expected[32])
{
    unsigned char actual[32];
    if (mbedtls_sha256(buf, len, actual, 0) || memcmp(actual, expected, sizeof(actual)))
        stop("super metadata checksum");
}

static void check_table(LpMetadataTableDescriptor t, size_t entry_size, uint32_t table_size)
{
    if (t.entry_size != entry_size || t.offset > table_size ||
        t.num_entries > (table_size - t.offset) / entry_size) stop("bad super descriptor");
}

static void read_volumes(int fd, uint64_t capacity)
{
    LpMetadataGeometry g;
    read_at(fd, &g, sizeof(g), LP_PARTITION_RESERVED_BYTES);
    unsigned char saved[32];
    memcpy(saved, g.checksum, sizeof(saved));
    memset(g.checksum, 0, sizeof(saved));
    if (g.magic != LP_METADATA_GEOMETRY_MAGIC || g.struct_size != sizeof(g) ||
        g.metadata_max_size != 65536 || g.metadata_slot_count != 3)
        stop("unexpected N30 geometry");
    check_digest(&g, sizeof(g), saved);
    unsigned char buf[65536];
    read_at(fd, buf, sizeof(buf), LP_PARTITION_RESERVED_BYTES + 2 * LP_METADATA_GEOMETRY_SIZE);
    LpMetadataHeader *h = (void *)buf;
    if (h->magic != LP_METADATA_HEADER_MAGIC || h->major_version != 10 ||
        h->minor_version != 2 || h->header_size != sizeof(*h) ||
        h->tables_size > sizeof(buf) - h->header_size) stop("unexpected N30 slot A metadata");
    memcpy(saved, h->header_checksum, sizeof(saved));
    memset(h->header_checksum, 0, sizeof(saved));
    check_digest(h, h->header_size, saved);
    unsigned char *tables = buf + h->header_size;
    check_digest(tables, h->tables_size, h->tables_checksum);
    check_table(h->partitions, sizeof(LpMetadataPartition), h->tables_size);
    check_table(h->extents, sizeof(LpMetadataExtent), h->tables_size);
    check_table(h->block_devices, sizeof(LpMetadataBlockDevice), h->tables_size);
    LpMetadataBlockDevice *dev = (void *)(tables + h->block_devices.offset);
    if (h->block_devices.num_entries != 1 || memcmp(dev->partition_name,"super",6) ||
        dev->size != capacity || capacity != 12884901888ULL) stop("wrong super device");
    LpMetadataPartition *parts = (void *)(tables + h->partitions.offset);
    LpMetadataExtent *exts = (void *)(tables + h->extents.offset);
    for (uint32_t i = 0; i < h->extents.num_entries; i++) {
        LpMetadataExtent e = exts[i];
        if (e.target_type != LP_TARGET_TYPE_LINEAR || e.target_source != 0 ||
            !e.num_sectors || e.target_data < dev->first_logical_sector ||
            e.target_data > capacity / 512 || e.num_sectors > capacity / 512 - e.target_data)
            stop("invalid physical extent");
        for (uint32_t j = 0; j < i; j++)
            if (e.target_data < exts[j].target_data + exts[j].num_sectors &&
                exts[j].target_data < e.target_data + e.num_sectors) stop("overlapping extents");
    }
    for (uint32_t i = 0; i < h->partitions.num_entries; i++) {
        LpMetadataPartition *p = &parts[i];
        if (p->first_extent_index > h->extents.num_entries ||
            p->num_extents > h->extents.num_entries - p->first_extent_index)
            stop("bad partition extent indices");
        for (size_t j = 0; j < sizeof(volumes)/sizeof(volumes[0]); j++) {
            struct volume *v = &volumes[j];
            if (strncmp(p->name, v->name, sizeof(p->name))) continue;
            if (v->count || p->num_extents != 1 ||
                (p->attributes & ~LP_PARTITION_ATTR_READONLY)) stop("unexpected OH partition");
            for (uint32_t k = 0; k < h->partitions.num_entries; k++) {
                if (k != i && parts[k].first_extent_index <= p->first_extent_index &&
                    p->first_extent_index - parts[k].first_extent_index < parts[k].num_extents)
                    stop("shared OH partition extent");
            }
            LpMetadataExtent e = exts[p->first_extent_index];
            v->sector = e.target_data;
            v->count = e.num_sectors;
        }
    }
    for (size_t j = 0; j < sizeof(volumes)/sizeof(volumes[0]); j++) {
        struct volume *v = &volumes[j];
        unsigned char sb[160];
        if (v->count < 8) stop(v->name);
        read_at(fd, sb, sizeof(sb), v->sector * 512 + 1024);
        if (sb[56] != 0x53 || sb[57] != 0xef ||
            (v->label && strncmp((const char *)sb+120, v->label, 16)))
            stop("OpenHarmony extent does not contain its expected filesystem");
        dprintf(2, "<6>larry-oh: %s starts %llu length %llu sectors\n", v->name,
                (unsigned long long)v->sector, (unsigned long long)v->count);
    }
}

static void dir(const char *s) { if (mkdir(s,0755) && errno != EEXIST) stop(s); }

static void node(const char *s, mode_t mode, dev_t device)
{
    if (mknod(s, mode, device) && errno != EEXIST) stop(s);
    struct stat st;
    if (lstat(s,&st) || (st.st_mode & S_IFMT) != (mode & S_IFMT) || st.st_rdev != device)
        stop("wrong device node");
}

static void map_volume(struct volume v, int backing)
{
    char path[64];
    /* The N30 vendor command line sets loop.max_part=7. The minor for
     * loop4 is therefore different from the loop number. Use sysfs. */
    snprintf(path, sizeof(path), "/sys/class/block/loop%d/dev", v.loop);
    FILE *identity = fopen(path, "r");
    unsigned int loop_major, loop_minor;
    if (!identity || fscanf(identity, "%u:%u", &loop_major, &loop_minor) != 2)
        stop(path);
    fclose(identity);
    snprintf(path, sizeof(path), "/dev/block/loop%d", v.loop);
    node(path, S_IFBLK|0600, makedev(loop_major, loop_minor));
    int fd = open(path, (v.writable ? O_RDWR : O_RDONLY)|O_CLOEXEC);
    struct loop_info64 info = {.lo_offset = v.sector * 512, .lo_sizelimit = v.count * 512,
                              .lo_flags = v.writable ? 0 : LO_FLAGS_READ_ONLY};
    if (fd < 0 || ioctl(fd, LOOP_SET_FD, backing)) stop(path);
    if (ioctl(fd, LOOP_SET_STATUS64, &info)) { ioctl(fd,LOOP_CLR_FD,0); stop(path); }
    close(fd);
}

/* The N30 kernel exposes Binder through binderfs. OH's IPC runtime opens
 * /dev/binder. Match the three device names and modes in OH ueventd.config. */
static void mount_binder(void)
{
    const char *names[] = {"binder", "hwbinder", "vndbinder"};
    dir("/dev/binderfs");
    if (mount("binder", "/dev/binderfs", "binder", MS_NOSUID | MS_NOEXEC, NULL))
        stop("mount binderfs");
    for (size_t i = 0; i < sizeof(names)/sizeof(names[0]); i++) {
        char path[64], target[64];
        snprintf(path, sizeof(path), "/dev/%s", names[i]);
        snprintf(target, sizeof(target), "/dev/binderfs/%s", names[i]);
        if (chmod(target, 0666) || symlink(target, path)) stop(target);
    }
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1],"--inspect")) {
        int fd=open(argv[2],O_RDONLY);
        if (fd < 0) stop(argv[2]);
        read_volumes(fd,12884901888ULL);
        return 0;
    }
    if (getpid() != 1) return 2;
    dir("/dev"); dir("/sys");
    if (mount("tmpfs","/dev","tmpfs",MS_NOSUID,"mode=0755") ||
        mount("sysfs","/sys","sysfs",MS_NOSUID|MS_NODEV|MS_NOEXEC,NULL)) stop("early filesystems");
    node("/dev/kmsg",S_IFCHR|0600,makedev(1,11));
    node("/dev/null",S_IFCHR|0666,makedev(1,3));
    int log=open("/dev/kmsg",O_WRONLY|O_CLOEXEC);
    if (log >= 0) dup2(log,2);
    dir("/dev/block");
    const char *uevent="/sys/class/block/sda15/uevent";
    for (int i=0; i<200 && access(uevent,R_OK); i++) usleep(100000);
    FILE *f=fopen(uevent,"r");
    char line[128]; int major_id=-1, minor_id=-1; bool super=false;
    if (!f) stop(uevent);
    while (fgets(line,sizeof(line),f)) {
        if (sscanf(line,"MAJOR=%d",&major_id)==1) continue;
        if (sscanf(line,"MINOR=%d",&minor_id)==1) continue;
        if (!strcmp(line,"PARTNAME=super\n")) super=true;
    }
    fclose(f);
    if (!super || major_id<0 || minor_id<0) stop("N30 super not found");
    node("/dev/block/oh-super",S_IFBLK|0600,makedev(major_id, minor_id));
    int ro=open("/dev/block/oh-super",O_RDONLY|O_CLOEXEC);
    uint64_t size;
    if (ro<0 || ioctl(ro,BLKGETSIZE64,&size)) stop("read super size");
    read_volumes(ro,size);
    int rw=open("/dev/block/oh-super",O_RDWR|O_CLOEXEC);
    if (rw<0) stop("open super for OH data");
    for (size_t j=0;j<sizeof(volumes)/sizeof(volumes[0]);j++)
        map_volume(volumes[j], volumes[j].writable ? rw : ro);
    close(rw); close(ro);
    mount_binder();
    if (umount("/sys")) stop("release early sysfs");
    dprintf(2,"<6>larry-oh: starting OpenHarmony init_early as PID 1\n");
    execl("/bin/init_early","/init",(char *)NULL);
    stop("exec OpenHarmony init_early");
}
