CC ?= cc
CFLAGS ?= -O3 -Wall -Wextra -D_FILE_OFFSET_BITS=64
SRCS = hdf2emu68.c fatfs/diskio.c fatfs/ff.c fatfs/ffunicode.c

all: hdf2emu68

hdf2emu68: $(SRCS)
	$(CC) $(SRCS) -I fatfs $(CFLAGS) -o $@

macos-universal: $(SRCS)
	clang -arch x86_64 -arch arm64 $(SRCS) -I fatfs $(CFLAGS) -o hdf2emu68

clean:
	rm -f hdf2emu68 hdf2emu68.exe
