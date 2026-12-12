/*
 * hdf2emu68 - Harddisk image converter for Emu68
 * (c) Claude Schwarz
 *
 * Portable across Windows (64-bit), Linux, and macOS (Intel & Apple Silicon).
 */

#define _FILE_OFFSET_BITS 64

#include "fatfs/ff.h"
#include <dirent.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#define PATH_SEP '\\'
#define STRCASECMP _stricmp
#else
#include <strings.h>
#define PATH_SEP '/'
#define STRCASECMP strcasecmp
#endif

#define SECTOR_SIZE 512ULL
#define COPY_BUF_SIZE (1024U * 1024U) /* 1 MiB copy buffer */
#define FAT_START_LBA 0x800ULL        /* 1 MiB aligned */

extern void disk_close(void);

PARTITION VolToPart[] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0},
                         {5, 0}, {6, 0}, {7, 0}, {8, 0}, {9, 0}};

char *OutputFilename = "emu68_converted.img";
uint64_t g_total_sectors = 0;

static int seek64(FILE *f, uint64_t byte_offset) {
#ifdef _WIN32
    return _fseeki64(f, (int64_t)byte_offset, SEEK_SET);
#else
    return fseeko(f, (off_t)byte_offset, SEEK_SET);
#endif
}

static uint64_t get_file_size64(const char *path) {
#ifdef _WIN32
    struct __stat64 st;
    if (_stat64(path, &st) != 0)
        return 0;
    return (uint64_t)st.st_size;
#else
    struct stat st;
    if (stat(path, &st) != 0)
        return 0;
    return (uint64_t)st.st_size;
#endif
}

static const char *fatfs_error_to_string(FRESULT err) {
    switch (err) {
    case FR_OK:              return "Succeeded";
    case FR_DISK_ERR:        return "FATFS: Hard error in low-level disk I/O";
    case FR_INT_ERR:         return "FATFS: Assertion failed (check for corruption)";
    case FR_NOT_READY:       return "FATFS: Physical drive not ready";
    case FR_NO_FILE:         return "FATFS: Could not find file";
    case FR_NO_PATH:         return "FATFS: Could not find path";
    case FR_INVALID_NAME:    return "FATFS: Invalid path name format";
    case FR_DENIED:          return "FATFS: Access denied or FAT32 partition full (increase -fatsize)";
    case FR_EXIST:           return "FATFS: Destination file already exists";
    case FR_INVALID_OBJECT:  return "FATFS: Invalid file/directory object";
    case FR_WRITE_PROTECTED: return "FATFS: Drive is write protected";
    case FR_INVALID_DRIVE:   return "FATFS: Invalid logical drive number";
    case FR_NOT_ENABLED:     return "FATFS: Volume has no work area";
    case FR_NO_FILESYSTEM:   return "FATFS: No valid FAT volume";
    case FR_MKFS_ABORTED:    return "FATFS: f_mkfs() aborted (try adjusting -fatsize)";
    case FR_TIMEOUT:         return "FATFS: Timeout";
    case FR_LOCKED:          return "FATFS: File locked";
    case FR_NOT_ENOUGH_CORE: return "FATFS: LFN working buffer allocation failed";
    case FR_TOO_MANY_OPEN_FILES: return "FATFS: Too many open files";
    default:
    case FR_INVALID_PARAMETER: return "FATFS: Invalid parameter";
    }
}

#define FCHK(expr)                                                             \
    do {                                                                       \
        FRESULT _res = (expr);                                                 \
        if (_res != FR_OK) {                                                   \
            fprintf(stderr, "ERROR: %s failed (%d: %s)\n", #expr, (int)_res,   \
                    fatfs_error_to_string(_res));                              \
            return -1;                                                         \
        }                                                                      \
    } while (0)

typedef struct __attribute__((packed)) {
    uint8_t  status;
    uint8_t  chs_start[3];
    uint8_t  type;
    uint8_t  chs_end[3];
    uint32_t lba_start;
    uint32_t sectors;
} PartitionEntry;

typedef struct __attribute__((packed)) {
    uint8_t  bootstrap[446];
    PartitionEntry part[4];
    uint16_t signature;
} MBR;

static int AddFat32Files(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) {
        fprintf(stderr, "ERROR: could not open directory '%s'\n", path);
        return -1;
    }

    struct dirent *dp;
    struct stat sb;
    char pp[2048];
    uint8_t buffer[16384];

    while ((dp = readdir(dir)) != NULL) {
        const char *file_name = dp->d_name;
        if (strcmp(file_name, ".") == 0 || strcmp(file_name, "..") == 0)
            continue;

        int n = snprintf(pp, sizeof(pp), "%s%c%s", path, PATH_SEP, file_name);
        if (n < 0 || (size_t)n >= sizeof(pp)) {
            fprintf(stderr, "ERROR: path too long: %s/%s\n", path, file_name);
            closedir(dir);
            return -1;
        }

        if (stat(pp, &sb) == -1) {
            perror(pp);
            closedir(dir);
            return -1;
        }

        if (S_ISDIR(sb.st_mode)) {
            printf("  DIR  \"%s\"\n", file_name);
            FRESULT mr = f_mkdir(file_name);
            if (mr != FR_OK && mr != FR_EXIST) {
                fprintf(stderr, "ERROR: f_mkdir(\"%s\") failed: %s\n",
                        file_name, fatfs_error_to_string(mr));
                closedir(dir);
                return -1;
            }
            if (f_chdir(file_name) != FR_OK) {
                closedir(dir);
                return -1;
            }
            if (AddFat32Files(pp) != 0) {
                closedir(dir);
                return -1;
            }
            if (f_chdir("..") != FR_OK) {
                closedir(dir);
                return -1;
            }
        } else if (S_ISREG(sb.st_mode)) {
            printf("  FILE \"%s\"\n", file_name);
            FILE *f = fopen(pp, "rb");
            if (!f) {
                fprintf(stderr, "ERROR: could not open file '%s'\n", pp);
                closedir(dir);
                return -1;
            }

            FIL fsrc;
            FRESULT fr = f_open(&fsrc, file_name, FA_CREATE_ALWAYS | FA_READ | FA_WRITE);
            if (fr != FR_OK) {
                fprintf(stderr, "ERROR: f_open(\"%s\") failed: %s\n",
                        file_name, fatfs_error_to_string(fr));
                fclose(f);
                closedir(dir);
                return -1;
            }

            size_t read_size;
            while ((read_size = fread(buffer, 1, sizeof(buffer), f)) > 0) {
                UINT bw = 0;
                fr = f_write(&fsrc, buffer, (UINT)read_size, &bw);
                if (fr != FR_OK || bw != (UINT)read_size) {
                    fprintf(stderr, "ERROR: f_write(\"%s\") failed (%s) — try larger -fatsize\n",
                            file_name, fatfs_error_to_string(fr));
                    f_close(&fsrc);
                    fclose(f);
                    closedir(dir);
                    return -1;
                }
            }
            fclose(f);
            fr = f_sync(&fsrc);
            FRESULT cr = f_close(&fsrc);
            if (fr != FR_OK || cr != FR_OK) {
                fprintf(stderr, "ERROR: closing \"%s\" failed\n", file_name);
                closedir(dir);
                return -1;
            }
        }
    }

    closedir(dir);
    return 0;
}

static int createFAT32(const char *path) {
    FATFS fs;
    FIL fsrc;
    UINT bw = 0;

    VolToPart[0].pt = 1; /* Format partition 1 without rebuilding MBR */
    uint8_t fatfs_buffer[4096];
    static const MKFS_PARM fmt_opt = {FM_FAT32 | FM_SFD, 0, 0, 1, 0};

    FCHK(f_mkfs("0:", &fmt_opt, fatfs_buffer, sizeof(fatfs_buffer)));
    FCHK(f_mount(&fs, "0:", 1));
    FCHK(f_setlabel("0:EMU68BOOT"));

    if (path != NULL) {
        if (AddFat32Files(path) != 0) {
            f_unmount("0:");
            disk_close();
            return -1;
        }
    } else {
        static const char msg[] =
            "Copy the Emu68 and Kickstart files into the root directory\n";
        FCHK(f_open(&fsrc, "README.TXT", FA_CREATE_ALWAYS | FA_READ | FA_WRITE));
        FCHK(f_write(&fsrc, msg, (UINT)(sizeof(msg) - 1), &bw));
        FCHK(f_sync(&fsrc));
        FCHK(f_close(&fsrc));
    }

    FCHK(f_unmount("0:"));
    disk_close();
    return 0;
}

static void createPartition(PartitionEntry *part, uint8_t status, uint8_t type,
                            uint32_t lba_start, uint32_t sectors) {
    memset(part, 0, sizeof(PartitionEntry));
    part->status    = status;
    part->type      = type;
    part->lba_start = lba_start;
    part->sectors   = sectors;
}

static void createMBR(uint8_t *mbr, uint64_t part1_sectors, uint64_t part2_sectors) {
    MBR *mbrData = (MBR *)mbr;
    memset(mbr, 0, SECTOR_SIZE);

    mbrData->signature = 0xAA55;
    createPartition(&mbrData->part[0], 0x80, 0x0C,
                    (uint32_t)FAT_START_LBA, (uint32_t)part1_sectors);
    createPartition(&mbrData->part[1], 0x00, 0x76,
                    (uint32_t)(FAT_START_LBA + part1_sectors),
                    (uint32_t)(unsigned long long)part2_sectors);
}

static int check_rdb_header(FILE *source) {
    uint8_t sec[512];
    int found_sec = -1;
    for (int s = 0; s < 16; s++) {
        if (seek64(source, (uint64_t)s * SECTOR_SIZE) != 0)
            break;
        if (fread(sec, 1, sizeof(sec), source) != sizeof(sec))
            break;
        if (memcmp(sec, "RDSK", 4) == 0) {
            found_sec = s;
            break;
        }
    }
    rewind(source);
    return found_sec;
}

static int copyFileContent(FILE *source, FILE *destination, uint64_t offset, uint64_t total_bytes) {
    uint8_t *buffer = (uint8_t *)malloc(COPY_BUF_SIZE);
    if (!buffer) {
        fprintf(stderr, "ERROR: out of memory allocating copy buffer\n");
        return -1;
    }

    if (seek64(destination, offset) != 0) {
        perror("ERROR: seek failed on output image");
        free(buffer);
        return -1;
    }

    uint64_t total_written = 0;
    uint64_t last_pct = 999;
    size_t read_size;

    while ((read_size = fread(buffer, 1, COPY_BUF_SIZE, source)) > 0) {
        if (fwrite(buffer, 1, read_size, destination) != read_size) {
            perror("ERROR: write failed on output image");
            free(buffer);
            return -1;
        }
        total_written += read_size;
        if (total_bytes > 0) {
            uint64_t pct = (total_written * 100ULL) / total_bytes;
            if (pct != last_pct) {
                printf("\rCopying HDF: %llu / %llu MiB (%llu%%)",
                       total_written / (1048576ULL),
                       (total_bytes + 1048576ULL - 1ULL) / (1048576ULL),
                       (unsigned long long)pct);
                fflush(stdout);
                last_pct = pct;
            }
        }
    }

    if (ferror(source)) {
        perror("\nERROR: read failed on source image");
        free(buffer);
        return -1;
    }

    printf("\rCopying HDF: %llu MiB (100%%) - done!        \n",
           (total_written + 1048576ULL - 1ULL) / (1048576ULL));
    free(buffer);
    return 0;
}

static void print_usage(const char *prog) {
    printf("Creates an Emu68-compatible SD image from an existing Amiga RDB HDF image.\n\n");
    printf("Usage: %s <source_image> [options]\n", prog);
    printf("   -fatsize <MB>   FAT32 boot partition size in MB, >= 33 (default: 64)\n");
    printf("   -fatdir  <dir>  Directory of files to copy into the FAT32 boot partition\n");
    printf("   -output  <file> Output image filename (default: emu68_converted.img)\n");
}

int main(int argc, char *argv[]) {
    uint64_t partition1SizeMB = 64;
    const char *fat32path = NULL;
    const char *sourceImage = NULL;

    printf("hdf2emu68 v1.1 - (c) Claude Schwarz\n");

    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    for (int j = 1; j < argc; j++) {
        if (argv[j][0] == '-') {
            if (STRCASECMP("-fatsize", argv[j]) == 0) {
                if (j + 1 >= argc) {
                    fprintf(stderr, "ERROR: -fatsize requires a size in MB\n");
                    return 1;
                }
                int val = atoi(argv[++j]);
                if (val < 33) {
                    partition1SizeMB = 33;
                    printf("FAT32 partition size forced to minimum 33 MB\n");
                } else {
                    partition1SizeMB = (uint64_t)val;
                }
            } else if (STRCASECMP("-fatdir", argv[j]) == 0) {
                if (j + 1 >= argc) {
                    fprintf(stderr, "ERROR: -fatdir requires a directory path\n");
                    return 1;
                }
                fat32path = argv[++j];
            } else if (STRCASECMP("-output", argv[j]) == 0) {
                if (j + 1 >= argc) {
                    fprintf(stderr, "ERROR: -output requires a filename\n");
                    return 1;
                }
                OutputFilename = argv[++j];
            } else if (STRCASECMP("-h", argv[j]) == 0 || STRCASECMP("--help", argv[j]) == 0) {
                print_usage(argv[0]);
                return 0;
            } else {
                fprintf(stderr, "ERROR: unknown option '%s'\n", argv[j]);
                print_usage(argv[0]);
                return 1;
            }
        } else {
            sourceImage = argv[j];
        }
    }

    if (!sourceImage) {
        fprintf(stderr, "ERROR: no source HDF image specified\n");
        print_usage(argv[0]);
        return 1;
    }

    uint64_t srcBytes = get_file_size64(sourceImage);
    if (srcBytes == 0) {
        fprintf(stderr, "ERROR: source image '%s' does not exist or is empty\n", sourceImage);
        return 1;
    }

    FILE *sourceFile = fopen(sourceImage, "rb");
    if (!sourceFile) {
        perror("Error opening source image");
        return 1;
    }

    /* Verify Amiga RDB (RDSK) signature in sectors 0..15 */
    int rdb_sec = check_rdb_header(sourceFile);
    if (rdb_sec >= 0) {
        printf("[OK] Valid Amiga RDB (RDSK) found at sector %d\n", rdb_sec);
    } else {
        printf("[WARNING] No Amiga RDB (RDSK) signature found in sectors 0..15!\n");
        printf("          Single-partition HDFs (without RDB) will NOT boot on Emu68.\n");
        printf("          Proceeding anyway, but make sure your HDF is a full-disk RDB image.\n");
    }

    uint64_t part1_sectors = (partition1SizeMB * 1048576ULL) / SECTOR_SIZE;
    uint64_t part2_sectors = (srcBytes + SECTOR_SIZE - 1ULL) / SECTOR_SIZE;
    uint64_t startSector   = FAT_START_LBA + part1_sectors;
    g_total_sectors        = startSector + part2_sectors;

    if (g_total_sectors > 0xFFFFFFFFULL) {
        fprintf(stderr, "ERROR: combined image exceeds 2 TiB MBR limit!\n");
        fclose(sourceFile);
        return 1;
    }

    printf("Source Image Size:  %llu MiB (%llu sectors)\n",
           (srcBytes + 1048576ULL - 1ULL) / (1048576ULL), (unsigned long long)part2_sectors);
    printf("FAT32 Boot Size:    %llu MiB (LBA %llu, %llu sectors)\n",
           (unsigned long long)partition1SizeMB, (unsigned long long)FAT_START_LBA, (unsigned long long)part1_sectors);
    printf("0x76 Amiga Start:   LBA %llu\n", (unsigned long long)startSector);

    FILE *outputFile = fopen(OutputFilename, "wb");
    if (!outputFile) {
        perror("Error creating output image");
        fclose(sourceFile);
        return 1;
    }

    uint8_t mbr[SECTOR_SIZE];
    createMBR(mbr, part1_sectors, (unsigned long long)part2_sectors);
    if (fwrite(mbr, 1, SECTOR_SIZE, outputFile) != SECTOR_SIZE) {
        perror("Error writing MBR");
        fclose(outputFile);
        fclose(sourceFile);
        return 1;
    }

    if (copyFileContent(sourceFile, outputFile, startSector * SECTOR_SIZE, srcBytes) != 0) {
        fclose(outputFile);
        fclose(sourceFile);
        return 1;
    }

    fclose(outputFile);
    fclose(sourceFile);

    printf("Formatting FAT32 boot partition...\n");
    if (createFAT32(fat32path) != 0) {
        fprintf(stderr, "ERROR: FAT32 creation failed!\n");
        return 1;
    }

    uint64_t finalBytes = get_file_size64(OutputFilename);
    printf("\nImage creation finished: %s (%llu MiB)\n",
           OutputFilename, (finalBytes + 1048576ULL - 1ULL) / (1048576ULL));
    printf("Write the image to your SD card (e.g. Raspberry Pi Imager, Etcher, Win32DiskImager, dd).\n");
    if (!fat32path) {
        printf("Then copy your Emu68 files and Kickstart ROM to the FAT32 boot partition.\n");
    }

    return 0;
}
