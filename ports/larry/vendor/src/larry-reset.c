/* larry-reset bootloader: restart the phone into the bootloader at once, by the kernel's
 * own call and without init.
 *
 * For the one place where init cannot be asked because it is waiting for the caller:
 * larry-data.sh, which init runs synchronously in pre-init.  Nothing is unmounted or
 * stopped first, so this is only for a phone that has no /data to lose.
 */
#include <linux/reboot.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "bootloader")) {
        fprintf(stderr, "usage: larry-reset bootloader\n");
        return 2;
    }
    sync();
    syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART2, argv[1]);
    perror("larry-reset");
    return 1;
}
