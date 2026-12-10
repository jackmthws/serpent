/*
 * devinfotool: read and (optionally) update Qualcomm Keymaster DeviceInfo
 * via /dev/qseecom on SM6225 (bengal, kernel 5.15, dma_heap).
 *
 * With no options this is a read-only probe: current DeviceInfo is printed as
 * key=value lines on stdout. Pass --unlock, --lock or --set-* to patch the flags
 * in the RPMB device state and verify the result with a read-back.
 *
 * Usage: devinfotool <keymaster_partition_or_img> [--unlock|--lock]
 *                    [--set-unlocked=0|1] [--set-unlock-critical=0|1]
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define QSEECOM_IOC_MAGIC 0x97
#define MAX_APP_NAME_SIZE 64

struct qseecom_load_img_req {
    uint32_t mdt_len;
    uint32_t img_len;
    int32_t ifd_data_fd;
    char img_name[MAX_APP_NAME_SIZE];
    uint32_t app_arch;
    uint32_t app_id;
};

struct qseecom_qseos_app_load_query {
    char app_name[MAX_APP_NAME_SIZE];
    uint32_t app_id;
    uint32_t app_arch;
};

_Static_assert(sizeof(struct qseecom_qseos_app_load_query) == 72, "app_load_query size mismatch");

struct qseecom_set_sb_mem_param_req {
    int32_t ifd_data_fd;
    void *virt_sb_base;
    uint32_t sb_len;
};

struct qseecom_send_cmd_req {
    void *cmd_req_buf;
    uint32_t cmd_req_len;
    void *resp_buf;
    uint32_t resp_buf_len;
};

struct qseecom_send_modfd_cmd_req {
    void *cmd_req_buf;
    uint32_t cmd_req_len;
    void *resp_buf;
    uint32_t resp_buf_len;
    struct {
        int32_t fd;
        uint32_t cmd_buf_offset;
    } ifd_data[4];
};

#define QSEECOM_IOCTL_SEND_CMD_REQ       _IOWR(QSEECOM_IOC_MAGIC, 3, struct qseecom_send_cmd_req)
#define QSEECOM_IOCTL_SEND_MODFD_CMD_REQ _IOWR(QSEECOM_IOC_MAGIC, 4, struct qseecom_send_modfd_cmd_req)
#define QSEECOM_IOCTL_LOAD_APP_REQ         _IOWR(QSEECOM_IOC_MAGIC, 7, struct qseecom_load_img_req)
#define QSEECOM_IOCTL_SET_MEM_PARAM_REQ    _IOWR(QSEECOM_IOC_MAGIC, 8, struct qseecom_set_sb_mem_param_req)
#define QSEECOM_IOCTL_UNLOAD_APP_REQ       _IO(QSEECOM_IOC_MAGIC, 9)
#define QSEECOM_IOCTL_APP_LOADED_QUERY_REQ _IOWR(QSEECOM_IOC_MAGIC, 15, struct qseecom_qseos_app_load_query)

#define DMA_HEAP_IOC_MAGIC 'H'
#define DMA_HEAP_IOCTL_ALLOC _IOWR(DMA_HEAP_IOC_MAGIC, 0x0, struct dma_heap_allocation_data)

struct dma_heap_allocation_data {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};

#define KM_GET_VERSION        0x200U
#define KM_READ_DEVICE_STATE  0x202U
#define KM_WRITE_DEVICE_STATE 0x203U

#define TA_NAME      "keymaster64"
#define TA_ARCH      2U
#define TA_MDT_LEN   0x200U
#define SB_SIZE      (64U * 1024U)
#define RESP_OFF     4096U
#define RESP_LEN     4096U
#define DATA_SIZE    0x2000U

#define DEVICE_MAGIC      "ANDROID-BOOT!"
#define DEVICE_MAGIC_SIZE 13

typedef struct {
    char magic[13];
    uint8_t is_unlocked;
    uint8_t is_unlock_critical;
    uint8_t is_charger_screen_enabled;
    char bootloader_version[64];
    char radio_version[64];
    uint8_t verity_mode;
    uint8_t reserved[3];
    uint32_t user_public_key_length;
    char user_public_key[2048];
    uint64_t rollback_index[32];
    uint8_t persistent_val[752];
    uint64_t golden_snapshot;
    char audio_fw_version[16];
    uint8_t ipc_logging_enabled;
    uint8_t padding[7];
} __attribute__((packed)) DeviceInfo;

_Static_assert(sizeof(DeviceInfo) == 0xCA8, "DeviceInfo size mismatch");

typedef struct {
    uint32_t cmd_id;
    uint64_t shared_buf_ptr;
    uint32_t buf_size;
} __attribute__((packed)) km_rw_req_t;

_Static_assert(sizeof(km_rw_req_t) == 16, "km_rw_req_t size mismatch");

typedef struct {
    int fd;
    void *addr;
    size_t len;
} dma_buf_t;

static int dma_alloc(dma_buf_t *b, size_t len)
{
    static const char *heaps[] = {
        "/dev/dma_heap/qcom,qseecom",
        "/dev/dma_heap/qcom,qseecom-ta",
    };
    b->fd = -1;
    b->addr = NULL;
    b->len = 0;

    for (size_t i = 0; i < sizeof(heaps) / sizeof(heaps[0]); i++) {
        int hfd = open(heaps[i], O_RDONLY | O_CLOEXEC);
        if (hfd < 0)
            continue;
        struct dma_heap_allocation_data a = {
            .len = len,
            .fd_flags = O_RDWR | O_CLOEXEC,
        };
        if (ioctl(hfd, DMA_HEAP_IOCTL_ALLOC, &a) == 0 && (int)a.fd >= 0) {
            close(hfd);
            void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, (int)a.fd, 0);
            if (p == MAP_FAILED) {
                close((int)a.fd);
                return -1;
            }
            memset(p, 0, len);
            b->fd = (int)a.fd;
            b->addr = p;
            b->len = len;
            return 0;
        }
        close(hfd);
    }
    return -1;
}

static void dma_free(dma_buf_t *b)
{
    if (b->addr) {
        munmap(b->addr, b->len);
        b->addr = NULL;
    }
    if (b->fd >= 0) {
        close(b->fd);
        b->fd = -1;
    }
}

static int stage_ta_image(const char *path, dma_buf_t *out)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        perror(path);
        return -1;
    }

    struct stat st;
    if (fstat(fd, &st) < 0) {
        perror("fstat");
        close(fd);
        return -1;
    }

    uint64_t len = 0;
    if (S_ISBLK(st.st_mode)) {
        if (ioctl(fd, BLKGETSIZE64, &len) < 0) {
            perror("BLKGETSIZE64");
            close(fd);
            return -1;
        }
    } else {
        len = (uint64_t)st.st_size;
    }

    if (len == 0 || len > 16U * 1024U * 1024U) {
        fprintf(stderr, "invalid TA image size: %llu\n", (unsigned long long)len);
        close(fd);
        return -1;
    }

    if (dma_alloc(out, (size_t)len) < 0) {
        fprintf(stderr, "failed to allocate %llu-byte DMA buffer for TA\n", (unsigned long long)len);
        close(fd);
        return -1;
    }

    uint8_t *dst = (uint8_t *)out->addr;
    size_t got = 0;
    while (got < (size_t)len) {
        ssize_t n = read(fd, dst + got, (size_t)len - got);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            fprintf(stderr, "short read on %s (%zu/%llu)\n", path, got, (unsigned long long)len);
            close(fd);
            dma_free(out);
            return -1;
        }
        got += (size_t)n;
    }

    close(fd);
    return 0;
}

static DeviceInfo *find_devinfo(uint8_t *buf, size_t len)
{
    for (size_t off = 0; off + sizeof(DeviceInfo) <= len; off += 4) {
        if (!memcmp(buf + off, DEVICE_MAGIC, DEVICE_MAGIC_SIZE))
            return (DeviceInfo *)(buf + off);
    }
    return NULL;
}

/* Machine-readable state on stdout; diagnostics always go to stderr. */
static void print_state(const DeviceInfo *di)
{
    printf("is_unlocked=%u\n", di->is_unlocked);
    printf("is_unlock_critical=%u\n", di->is_unlock_critical);
    printf("is_charger_screen_enabled=%u\n", di->is_charger_screen_enabled);
    printf("verity_mode=%u\n", di->verity_mode);
    printf("bootloader_version=%.64s\n", di->bootloader_version);
    printf("radio_version=%.64s\n", di->radio_version);
    printf("audio_fw_version=%.16s\n", di->audio_fw_version);
    printf("user_public_key_length=%u\n", di->user_public_key_length);
    printf("golden_snapshot=0x%016llx\n", (unsigned long long)di->golden_snapshot);
    printf("ipc_logging_enabled=%u\n", di->ipc_logging_enabled);
}

static const char *rw_cmd_name(uint32_t cmd_id)
{
    return cmd_id == KM_READ_DEVICE_STATE ? "KM_READ_DEVICE_STATE" : "KM_WRITE_DEVICE_STATE";
}

/*
 * KM_READ_DEVICE_STATE / KM_WRITE_DEVICE_STATE via SEND_MODFD_CMD_REQ. The
 * kernel resolves shared_buf_ptr to the dma-buf passed in ifd_data[0]; the TA
 * reads (or writes) the same DATA_SIZE buffer either way.
 */
static int send_rw_cmd(int qfd, dma_buf_t *sb, dma_buf_t *data, uint32_t cmd_id)
{
    uint8_t *resp = (uint8_t *)sb->addr + RESP_OFF;
    int32_t *resp32 = (int32_t *)resp;

    memset(sb->addr, 0, SB_SIZE);
    km_rw_req_t *rw = (km_rw_req_t *)sb->addr;
    rw->cmd_id = cmd_id;
    rw->shared_buf_ptr = 0;
    rw->buf_size = DATA_SIZE;

    struct qseecom_send_modfd_cmd_req modfd = {
        .cmd_req_buf = sb->addr,
        .cmd_req_len = sizeof(*rw),
        .resp_buf = resp,
        .resp_buf_len = RESP_LEN,
        .ifd_data = {
            { .fd = data->fd, .cmd_buf_offset = (uint32_t)offsetof(km_rw_req_t, shared_buf_ptr) },
            { .fd = -1, .cmd_buf_offset = 0 },
            { .fd = -1, .cmd_buf_offset = 0 },
            { .fd = -1, .cmd_buf_offset = 0 },
        },
    };
    if (ioctl(qfd, QSEECOM_IOCTL_SEND_MODFD_CMD_REQ, &modfd) < 0) {
        fprintf(stderr, "%s: %s\n", rw_cmd_name(cmd_id), strerror(errno));
        return -1;
    }
    if (resp32[0] != 0 || resp32[2] != 0) {
        fprintf(stderr, "%s error: status=%d rsp_status=%d\n",
                rw_cmd_name(cmd_id), resp32[0], resp32[2]);
        return -1;
    }
    return 0;
}

static void usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s <keymaster_partition_or_img> [--unlock|--lock]\n"
            "       [--set-unlocked=0|1] [--set-unlock-critical=0|1]\n"
            "\n"
            "No options: print current DeviceInfo as key=value lines (read only).\n"
            "--unlock: set is_unlocked=1 and is_unlock_critical=1, then read back.\n"
            "--lock:   set both flags to 0, then read back.\n",
            argv0);
}

static int parse_01(const char *v, int *out)
{
    if (!strcmp(v, "0") || !strcmp(v, "1")) {
        *out = v[0] - '0';
        return 0;
    }
    return -1;
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(argv[0]);
            return 0;
        }
    }
    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }

    int set_unlocked = -1, set_unlock_critical = -1;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            usage(argv[0]);
            return 0;
        } else if (!strcmp(a, "--unlock")) {
            set_unlocked = 1;
            set_unlock_critical = 1;
        } else if (!strcmp(a, "--lock")) {
            set_unlocked = 0;
            set_unlock_critical = 0;
        } else if (!strncmp(a, "--set-unlocked=", 15)) {
            if (parse_01(a + 15, &set_unlocked) < 0) {
                usage(argv[0]);
                return 2;
            }
        } else if (!strncmp(a, "--set-unlock-critical=", 22)) {
            if (parse_01(a + 22, &set_unlock_critical) < 0) {
                usage(argv[0]);
                return 2;
            }
        } else {
            fprintf(stderr, "unknown option: %s\n", a);
            usage(argv[0]);
            return 2;
        }
    }
    int do_write = (set_unlocked >= 0 || set_unlock_critical >= 0);

    int qfd = -1, loaded = 0, rc = 1;
    dma_buf_t sb = {.fd = -1}, elf = {.fd = -1}, data = {.fd = -1};

    qfd = open("/dev/qseecom", O_RDWR | O_CLOEXEC);
    if (qfd < 0) {
        perror("open /dev/qseecom");
        goto out;
    }

    if (dma_alloc(&sb, SB_SIZE) < 0 || dma_alloc(&data, DATA_SIZE) < 0) {
        fprintf(stderr, "dma_heap alloc failed\n");
        goto out;
    }

    if (stage_ta_image(argv[1], &elf) < 0)
        goto out;

    /*
     * If ABL already loaded keymaster64 into TZ before Linux booted,
     * APP_LOADED_QUERY_REQ (72-byte struct) discovers it and inserts it into
     * the kernel's registered_app_list_head so LOAD_APP_REQ / SEND_CMD work.
     */
    struct qseecom_qseos_app_load_query q = {0};
    strncpy(q.app_name, TA_NAME, sizeof(q.app_name) - 1);
    ioctl(qfd, QSEECOM_IOCTL_APP_LOADED_QUERY_REQ, &q);

    struct qseecom_load_img_req lr = {
        .mdt_len = TA_MDT_LEN,
        .img_len = (uint32_t)elf.len,
        .ifd_data_fd = elf.fd,
        .app_arch = TA_ARCH,
    };
    strncpy(lr.img_name, TA_NAME, sizeof(lr.img_name) - 1);
    if (ioctl(qfd, QSEECOM_IOCTL_LOAD_APP_REQ, &lr) < 0) {
        perror("QSEECOM_IOCTL_LOAD_APP_REQ");
        goto out;
    }
    loaded = 1;

    struct qseecom_set_sb_mem_param_req sb_req = {
        .ifd_data_fd = sb.fd,
        .virt_sb_base = sb.addr,
        .sb_len = (uint32_t)sb.len,
    };
    if (ioctl(qfd, QSEECOM_IOCTL_SET_MEM_PARAM_REQ, &sb_req) < 0) {
        perror("QSEECOM_IOCTL_SET_MEM_PARAM_REQ");
        goto out;
    }

    uint8_t *resp = (uint8_t *)sb.addr + RESP_OFF;
    int32_t *resp32 = (int32_t *)resp;

    /* GET_VERSION (cmd_req_len=16 triggers 64-bit path in TA) */
    memset(sb.addr, 0, SB_SIZE);
    *(uint32_t *)sb.addr = KM_GET_VERSION;
    struct qseecom_send_cmd_req ver_req = {
        .cmd_req_buf = sb.addr,
        .cmd_req_len = 16,
        .resp_buf = resp,
        .resp_buf_len = RESP_LEN,
    };
    if (ioctl(qfd, QSEECOM_IOCTL_SEND_CMD_REQ, &ver_req) < 0) {
        perror("KM_GET_VERSION");
        goto out;
    }
    if (resp32[0] != 0) {
        fprintf(stderr, "KM_GET_VERSION error: status=%d\n", resp32[0]);
        goto out;
    }
    fprintf(stderr, "keymaster_version=%u.%u\n", (uint32_t)resp32[1], (uint32_t)resp32[2]);

    if (send_rw_cmd(qfd, &sb, &data, KM_READ_DEVICE_STATE) < 0)
        goto out;

    DeviceInfo *di = find_devinfo((uint8_t *)data.addr, DATA_SIZE);
    if (!di) {
        fprintf(stderr, "DeviceInfo magic not found in RPMB response\n");
        goto out;
    }
    print_state(di);
    if (!do_write) {
        rc = 0;
        goto out;
    }

    /* Patch only the DeviceInfo record at the offset the TA returned it at. */
    size_t off = (size_t)((uint8_t *)di - (uint8_t *)data.addr);
    DeviceInfo patched;
    memcpy(&patched, di, sizeof(patched));
    if (set_unlocked >= 0)
        patched.is_unlocked = (uint8_t)set_unlocked;
    if (set_unlock_critical >= 0)
        patched.is_unlock_critical = (uint8_t)set_unlock_critical;
    memcpy((uint8_t *)data.addr + off, &patched, sizeof(patched));

    fprintf(stderr, "writing DeviceInfo: is_unlocked=%u is_unlock_critical=%u\n",
            patched.is_unlocked, patched.is_unlock_critical);
    if (send_rw_cmd(qfd, &sb, &data, KM_WRITE_DEVICE_STATE) < 0)
        goto out;

    /* A successful RPMB write is only trustworthy if the state reads back. */
    memset(data.addr, 0, DATA_SIZE);
    if (send_rw_cmd(qfd, &sb, &data, KM_READ_DEVICE_STATE) < 0)
        goto out;
    di = find_devinfo((uint8_t *)data.addr, DATA_SIZE);
    if (!di) {
        fprintf(stderr, "read-back: DeviceInfo magic not found\n");
        goto out;
    }
    print_state(di);
    if ((set_unlocked >= 0 && di->is_unlocked != set_unlocked) ||
        (set_unlock_critical >= 0 && di->is_unlock_critical != set_unlock_critical)) {
        fprintf(stderr, "read-back verification failed: flags did not change\n");
        goto out;
    }
    rc = 0;

out:
    dma_free(&data);
    dma_free(&elf);
    dma_free(&sb);
    if (qfd >= 0) {
        if (loaded)
            ioctl(qfd, QSEECOM_IOCTL_UNLOAD_APP_REQ, NULL);
        close(qfd);
    }
    return rc;
}
