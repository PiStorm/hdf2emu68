/*-----------------------------------------------------------------------*/
/* Low level disk I/O module for FatFs (hdf2emu68)                       */
/* Portable 64-bit file I/O for Windows, Linux, and macOS                */
/*-----------------------------------------------------------------------*/

#define _FILE_OFFSET_BITS 64

#include "ff.h"     /* Obtains integer types */
#include "diskio.h"
#include <stdint.h>
#include <stdio.h>

extern char *OutputFilename;
extern uint64_t g_total_sectors;

static FILE *fno = NULL;

static int seek64(FILE *f, uint64_t byte_offset) {
#ifdef _WIN32
    return _fseeki64(f, (int64_t)byte_offset, SEEK_SET);
#else
    return fseeko(f, (off_t)byte_offset, SEEK_SET);
#endif
}

void disk_close(void) {
    if (fno != NULL) {
        fflush(fno);
        fclose(fno);
        fno = NULL;
    }
}

DSTATUS disk_status(BYTE pdrv) {
    (void)pdrv;
    return (fno != NULL) ? 0 : STA_NOINIT;
}

DSTATUS disk_initialize(BYTE pdrv) {
    (void)pdrv;
    if (fno != NULL)
        return 0;

    fno = fopen(OutputFilename, "r+b");
    if (!fno) {
        fno = fopen(OutputFilename, "w+b");
    }

    return (fno != NULL) ? 0 : STA_NOINIT;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
    (void)pdrv;
    if (!fno)
        return RES_NOTRDY;

    if (seek64(fno, (uint64_t)sector * 512ULL) != 0)
        return RES_ERROR;

    if (fread(buff, 512, count, fno) != count)
        return RES_ERROR;

    return RES_OK;
}

#if FF_FS_READONLY == 0
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count) {
    (void)pdrv;
    if (!fno)
        return RES_NOTRDY;

    if (seek64(fno, (uint64_t)sector * 512ULL) != 0)
        return RES_ERROR;

    if (fwrite(buff, 512, count, fno) != count)
        return RES_ERROR;

    return RES_OK;
}
#endif

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
    (void)pdrv;
    switch (cmd) {
    case CTRL_SYNC:
        if (fno && fflush(fno) != 0)
            return RES_ERROR;
        return RES_OK;

    case GET_SECTOR_COUNT:
        *((LBA_t *)buff) = (LBA_t)g_total_sectors;
        return RES_OK;

    case GET_SECTOR_SIZE:
        *((WORD *)buff) = 512;
        return RES_OK;

    case GET_BLOCK_SIZE:
        *((DWORD *)buff) = 1;
        return RES_OK;

    default:
        return RES_PARERR;
    }
}
