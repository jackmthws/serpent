/*
 * bcb: write the bootloader control block (/dev/block/by-name/misc).
 *
 * --boot-recovery sets command="boot-recovery" so ABL boots the recovery
 * partition on the next reboot. Needed because Android's init marks misc
 * read-only with BLKROSET, so "adb reboot recovery" (which writes the BCB via
 * sys.powerctl) silently fails and ABL boots Android instead.
 *
 * --clear zeroes the BCB on the cancel/failure path so a stale boot-recovery
 * cannot send the device back into recovery. On the success path stage2 execs
 * /system/bin/recovery --wipe_data directly; recovery's get_args() and
 * FinishRecovery() manage the BCB themselves. AOSP's bootloader_message lives
 * at offset 0 of misc.
 *
 * Usage: bcb --boot-recovery | --clear
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h> /* BLKROSET */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MISC_DEV "/dev/block/by-name/misc"
#define COMMAND_BOOT_RECOVERY "boot-recovery"

struct bootloader_message {
    char command[32];
    char status[32];
    char recovery[768];
    char stage[32];
    char reserved[224];
};

_Static_assert(sizeof(struct bootloader_message) == 1088, "bootloader_message size mismatch");

static int write_bcb(const struct bootloader_message *msg)
{
    const char *dev = getenv("SERPENT_MISC_DEV");
    if (!dev || !*dev)
        dev = MISC_DEV;

    int fd = open(dev, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "open %s: %s\n", dev, strerror(errno));
        return -1;
    }

    /* Android's init marks misc read-only (BLKROSET); clear it before writing. */
    int ro = 0;
    if (ioctl(fd, BLKROSET, &ro) < 0) {
        fprintf(stderr, "BLKROSET %s: %s\n", dev, strerror(errno));
        close(fd);
        return -1;
    }

    if (pwrite(fd, msg, sizeof(*msg), 0) != (ssize_t)sizeof(*msg)) {
        fprintf(stderr, "write %s: %s\n", dev, strerror(errno));
        close(fd);
        return -1;
    }
    if (fsync(fd) < 0) {
        fprintf(stderr, "fsync %s: %s\n", dev, strerror(errno));
        close(fd);
        return -1;
    }

    struct bootloader_message check;
    if (pread(fd, &check, sizeof(check), 0) != (ssize_t)sizeof(check) ||
        memcmp(&check, msg, sizeof(check)) != 0) {
        fprintf(stderr, "BCB read-back verification failed on %s\n", dev);
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static void usage(const char *argv0)
{
    fprintf(stderr, "usage: %s --boot-recovery | --clear\n", argv0);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        usage(argv[0]);
        return 2;
    }

    struct bootloader_message msg = {0};
    if (!strcmp(argv[1], "--boot-recovery")) {
        snprintf(msg.command, sizeof(msg.command), "%s", COMMAND_BOOT_RECOVERY);
        fprintf(stderr, "bcb: requesting boot-recovery\n");
    } else if (!strcmp(argv[1], "--clear")) {
        fprintf(stderr, "bcb: clearing bootloader control block\n");
    } else {
        usage(argv[0]);
        return 2;
    }
    return write_bcb(&msg) < 0 ? 1 : 0;
}
