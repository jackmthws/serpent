/*
 * bcb: read/write the bootloader control block (/dev/block/by-name/misc).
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
 * --merge-status reads (read-only) the misc_virtual_ab_message at the 32 KiB
 * "system space" of misc: the persistent MergeStatus the boot control HAL and
 * bootloader use to decide whether /data may be erased. bootctl (its HAL
 * wrapper) is debug-only, so this works on retail user builds too.
 *
 * Usage: bcb --boot-recovery | --clear | --merge-status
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

/* AOSP bootloader_message.h: system space starts at 32 KiB in misc. */
#define SYSTEM_SPACE_OFFSET_IN_MISC (32 * 1024)
#define MISC_VIRTUAL_AB_MESSAGE_VERSION 2
#define MISC_VIRTUAL_AB_MAGIC_HEADER 0x56740ab0U

struct bootloader_message {
    char command[32];
    char status[32];
    char recovery[768];
    char stage[32];
    char reserved[224];
};

struct misc_virtual_ab_message {
    uint8_t version;
    uint32_t magic;
    uint8_t merge_status;
    uint8_t source_slot; /* Slot number when merge_status was written. */
    uint8_t reserved[57];
} __attribute__((packed));

_Static_assert(sizeof(struct bootloader_message) == 1088, "bootloader_message size mismatch");
_Static_assert(sizeof(struct misc_virtual_ab_message) == 64, "misc_virtual_ab_message size mismatch");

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

/* Print the persistent Virtual A/B merge status recorded in misc. */
static int read_merge_status(void)
{
    static const char *names[] = {"none", "unknown", "snapshotted", "merging", "cancelled"};
    const char *dev = getenv("SERPENT_MISC_DEV");
    if (!dev || !*dev)
        dev = MISC_DEV;

    int fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "open %s: %s\n", dev, strerror(errno));
        return -1;
    }

    struct misc_virtual_ab_message msg;
    ssize_t n = pread(fd, &msg, sizeof(msg), SYSTEM_SPACE_OFFSET_IN_MISC);
    close(fd);
    if (n != (ssize_t)sizeof(msg)) {
        fprintf(stderr, "read %s at offset %d: %s\n", dev, SYSTEM_SPACE_OFFSET_IN_MISC,
                n < 0 ? strerror(errno) : "short read");
        return -1;
    }

    uint32_t magic;
    memcpy(&magic, &msg.magic, sizeof(magic));
    if (msg.version != MISC_VIRTUAL_AB_MESSAGE_VERSION || magic != MISC_VIRTUAL_AB_MAGIC_HEADER) {
        /* Not initialised: no Virtual A/B merge state recorded. */
        printf("unsupported\n");
        return 0;
    }

    uint8_t status = msg.merge_status;
    /* Mirror GetMiscVirtualAbMergeStatus(): a snapshot left on the slot we
     * booted back into is discarded at boot, so it is not live. */
    const char *slot = getenv("SERPENT_CURRENT_SLOT");
    int current_slot = -1;
    if (slot) {
        if (!strcmp(slot, "_a") || !strcmp(slot, "a") || !strcmp(slot, "0"))
            current_slot = 0;
        else if (!strcmp(slot, "_b") || !strcmp(slot, "b") || !strcmp(slot, "1"))
            current_slot = 1;
    }
    if (status == 2 /* SNAPSHOTTED */ && current_slot == msg.source_slot)
        status = 0 /* NONE */;

    printf("%s\n", status < sizeof(names) / sizeof(names[0]) ? names[status] : "unknown");
    return 0;
}

static void usage(const char *argv0)
{
    fprintf(stderr, "usage: %s --boot-recovery | --clear | --merge-status\n", argv0);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        usage(argv[0]);
        return 2;
    }

    if (!strcmp(argv[1], "--merge-status"))
        return read_merge_status() < 0 ? 1 : 0;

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
