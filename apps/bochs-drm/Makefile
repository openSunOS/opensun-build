# Out-of-tree illumos kernel module build (amd64), gcc; flags as illumos-evdev.
CC	= gcc
LD	= /usr/bin/ld
CFLAGS	= -D_KERNEL -D_SYSCALL32 -m64 -mcmodel=kernel \
	  -mno-red-zone -ffreestanding -nodefaultlibs -fno-strict-aliasing \
	  -fno-optimize-sibling-calls -fno-asynchronous-unwind-tables \
	  -mno-mmx -mno-sse -mno-sse2 -fno-builtin -fno-stack-protector \
	  -O2 -Wall -Wno-unused-function -Werror
DESTDIR	?=

all: bochsdrm

# -N: modules whose symbols it uses beyond genunix/unix.
bochsdrm: bochsdrm.o
	$(LD) -r -dy -N fs/specfs -o $@ bochsdrm.o

bochsdrm.o: bochsdrm.c
	$(CC) $(CFLAGS) -c bochsdrm.c

install: bochsdrm
	install -Dm0755 bochsdrm $(DESTDIR)/usr/kernel/drv/amd64/bochsdrm
	install -Dm0644 bochsdrm.conf $(DESTDIR)/usr/kernel/drv/bochsdrm.conf

clean:
	rm -f bochsdrm bochsdrm.o
