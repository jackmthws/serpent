/*
 * gpt_rename: rename a GPT partition entry in primary and backup GPT dumps.
 * C port of gpt_rename.py with the same checks and CLI.
 *
 *   gpt_rename --primary P --backup B --old NAME --new NAME
 *              [--out-primary P2] [--out-backup B2] [--sector 512|4096]
 *
 * primary: dump starting at LBA 0 (protective MBR, header at LBA 1, entries).
 * backup:  dump ending at the last LBA (entries, then the backup header in
 *          the blob's last sector).
 * Names are ASCII only (stored as UTF-16LE, max 35 chars + NUL).
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEADER_CRC_OFF 16
#define ENTRY_ARRAY_CRC_OFF 88
#define ENTRY_NAME_OFF 56
#define ENTRY_NAME_SIZE 72

static uint32_t crc_table[256];

static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++)
    {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
}

static uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--)
        c = crc_table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
}

static void die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
#include <stdarg.h>
static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

typedef struct
{
    uint8_t *data;
    size_t len;
} blob_t;

static blob_t read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("%s: %s", path, strerror(errno));
    blob_t b = {0};
    size_t cap = 0;
    for (;;)
    {
        if (b.len == cap)
        {
            cap = cap ? cap * 2 : 65536;
            b.data = realloc(b.data, cap);
            if (!b.data)
                die("out of memory");
        }
        size_t n = fread(b.data + b.len, 1, cap - b.len, f);
        if (n == 0)
            break;
        b.len += n;
    }
    if (ferror(f))
        die("%s: read error", path);
    fclose(f);
    return b;
}

static void write_file(const char *path, const blob_t *b)
{
    FILE *f = fopen(path, "r+b"); /* r+ so block devices work too */
    if (!f)
        f = fopen(path, "wb");
    if (!f)
        die("%s: %s", path, strerror(errno));
    if (fwrite(b->data, 1, b->len, f) != b->len || fflush(f) || fclose(f))
        die("%s: write error", path);
}

typedef struct
{
    size_t offset;
    uint32_t header_size, num_entries, entry_size, entries_crc;
    uint64_t current_lba, alternate_lba, entry_lba;
} hdr_t;

static hdr_t parse_header(blob_t *b, size_t off, uint32_t sector, const char *label)
{
    if (b->len < off + 92)
        die("%s: blob too short", label);
    uint8_t *h = b->data + off;
    if (memcmp(h, "EFI PART", 8))
        die("%s: bad signature at %#zx", label, off);
    hdr_t r = {.offset = off};
    r.header_size = rd32(h + 12);
    if (r.header_size < 92 || r.header_size > sector)
        die("%s: bad header size %u", label, r.header_size);
    uint32_t stored = rd32(h + HEADER_CRC_OFF);
    uint8_t tmp[4096];
    memcpy(tmp, h, r.header_size);
    memset(tmp + HEADER_CRC_OFF, 0, 4);
    uint32_t calc = crc32(tmp, r.header_size);
    if (calc != stored)
        printf("warning: %s header CRC %#x != %#x\n", label, stored, calc);
    r.current_lba = rd64(h + 24);
    r.alternate_lba = rd64(h + 32);
    r.entry_lba = rd64(h + 72);
    r.num_entries = rd32(h + 80);
    r.entry_size = rd32(h + 84);
    r.entries_crc = rd32(h + ENTRY_ARRAY_CRC_OFF);
    if (r.entry_size < 128 || r.entry_size % 8)
        die("%s: bad entry size %u", label, r.entry_size);
    return r;
}

static size_t check_entries(blob_t *b, hdr_t *h, uint64_t blob_start_lba, uint32_t sector,
                            const char *label, size_t *size_out)
{
    if (h->entry_lba < blob_start_lba)
        die("%s: entry array before blob start", label);
    uint64_t off = (h->entry_lba - blob_start_lba) * sector;
    uint64_t size = (uint64_t)h->num_entries * h->entry_size;
    if (off + size > b->len)
        die("%s: entry array outside blob (offset=%#llx, size=%#llx)", label,
            (unsigned long long)off, (unsigned long long)size);
    uint32_t calc = crc32(b->data + off, size);
    if (calc != h->entries_crc)
        die("%s: entry array CRC %#x != %#x", label, h->entries_crc, calc);
    *size_out = size;
    return off;
}

static long find_entry(blob_t *b, size_t off, hdr_t *h, const char *name, size_t *entry_out)
{
    size_t nlen = strlen(name);
    for (uint32_t i = 0; i < h->num_entries; i++)
    {
        uint8_t *e = b->data + off + (size_t)i * h->entry_size + ENTRY_NAME_OFF;
        size_t k = 0;
        int match = 1;
        for (; k < ENTRY_NAME_SIZE / 2; k++)
        {
            uint16_t ch = e[2 * k] | e[2 * k + 1] << 8;
            if (ch == 0)
                break;
            if (k >= nlen || ch != (uint8_t)name[k])
            {
                match = 0;
                break;
            }
        }
        if (match && k == nlen)
        {
            *entry_out = off + (size_t)i * h->entry_size;
            return i;
        }
    }
    return -1;
}

static void rename_entry(blob_t *b, size_t entry, const char *name)
{
    uint8_t *e = b->data + entry + ENTRY_NAME_OFF;
    memset(e, 0, ENTRY_NAME_SIZE);
    for (size_t k = 0; name[k]; k++)
    {
        e[2 * k] = (uint8_t)name[k];
        e[2 * k + 1] = 0;
    }
}

static void fix_header(blob_t *b, hdr_t *h, size_t eoff, size_t esize)
{
    uint8_t *hp = b->data + h->offset;
    wr32(hp + ENTRY_ARRAY_CRC_OFF, crc32(b->data + eoff, esize));
    wr32(hp + HEADER_CRC_OFF, 0);
    wr32(hp + HEADER_CRC_OFF, crc32(hp, h->header_size));
}

static void usage(const char *argv0)
{
    die("usage: %s --primary P --backup B --old NAME --new NAME "
        "[--out-primary P2] [--out-backup B2] [--sector 512|4096]",
        argv0);
}

int main(int argc, char **argv)
{
    const char *primary_p = NULL, *backup_p = NULL, *old_n = NULL, *new_n = NULL;
    const char *outp = NULL, *outb = NULL;
    uint32_t sector = 512;
    for (int i = 1; i < argc; i++)
    {
        const char *a = argv[i];
        if (i + 1 >= argc)
            usage(argv[0]);
        const char *v = argv[++i];
        if (!strcmp(a, "--primary"))
            primary_p = v;
        else if (!strcmp(a, "--backup"))
            backup_p = v;
        else if (!strcmp(a, "--old"))
            old_n = v;
        else if (!strcmp(a, "--new"))
            new_n = v;
        else if (!strcmp(a, "--out-primary"))
            outp = v;
        else if (!strcmp(a, "--out-backup"))
            outb = v;
        else if (!strcmp(a, "--sector"))
            sector = (uint32_t)strtoul(v, NULL, 0);
        else
            usage(argv[0]);
    }
    if (!primary_p || !backup_p || !old_n || !new_n)
        usage(argv[0]);
    if (sector != 512 && sector != 4096)
        die("sector size must be 512 or 4096");
    if (strlen(new_n) * 2 + 2 > ENTRY_NAME_SIZE)
        die("new name too long");
    for (const char *p = new_n; *p; p++)
        if ((unsigned char)*p >= 0x80 || *p < 0x20)
            die("new name must be printable ASCII");

    crc_init();
    blob_t primary = read_file(primary_p), backup = read_file(backup_p);
    if (backup.len < sector || backup.len % sector)
        die("backup: size not a multiple of the sector size");

    hdr_t ph = parse_header(&primary, sector, sector, "primary");
    size_t boff = backup.len - sector; /* backup header lives in the blob's last sector */
    hdr_t bh = parse_header(&backup, boff, sector, "backup");

    if (ph.num_entries != bh.num_entries)
        die("primary/backup entry count mismatch");
    if (ph.entry_size != bh.entry_size)
        die("primary/backup entry size mismatch");
    if (ph.alternate_lba != bh.current_lba)
        die("primary alternate_lba does not match backup current_lba");
    if (bh.alternate_lba != 1)
        die("backup alternate_lba is not 1");

    size_t psize, bsize;
    size_t poff = check_entries(&primary, &ph, 0, sector, "primary", &psize);
    uint64_t bstart = bh.current_lba - (backup.len / sector - 1);
    size_t boff_e = check_entries(&backup, &bh, bstart, sector, "backup", &bsize);

    size_t pent, bent;
    long pi = find_entry(&primary, poff, &ph, old_n, &pent);
    long bi = find_entry(&backup, boff_e, &bh, old_n, &bent);
    if (pi < 0 || bi < 0)
        die("entry '%s' not found in both GPT copies", old_n);
    if (pi != bi)
        die("entry index mismatch between primary and backup");
    if (memcmp(primary.data + pent, backup.data + bent, ph.entry_size))
        printf("warning: primary and backup entries differ before edit\n");

    rename_entry(&primary, pent, new_n);
    rename_entry(&backup, bent, new_n);
    fix_header(&primary, &ph, poff, psize);
    fix_header(&backup, &bh, boff_e, bsize);

    if (!outp)
        outp = primary_p;
    if (!outb)
        outb = backup_p;
    write_file(outp, &primary);
    write_file(outb, &backup);
    printf("renamed '%s' -> '%s' in entry %ld\n", old_n, new_n, pi);
    printf("primary: %s\nbackup:  %s\n", outp, outb);
    return 0;
}