# Out-of-tree illumos kernel module build (amd64), gcc.
# Flags follow illumos-gate's Makefile.uts for 64-bit x86 modules.
CC	= gcc
LD	= /usr/bin/ld
CFLAGS	= -D_KERNEL -D_SYSCALL32 -D_DDI_STRICT -m64 -mcmodel=kernel \
	  -mno-red-zone -ffreestanding -nodefaultlibs -fno-strict-aliasing \
	  -fno-optimize-sibling-calls -fno-asynchronous-unwind-tables \
	  -mno-mmx -mno-sse -mno-sse2 -fno-builtin -fno-stack-protector \
	  -O2 -Wall -Wno-unused-function -Werror
DESTDIR	?=

all: evdev

evdev: evdev.o
	$(LD) -r -o $@ evdev.o

evdev.o: evdev.c
	$(CC) $(CFLAGS) -c evdev.c

install: evdev
	install -Dm0755 evdev $(DESTDIR)/usr/kernel/drv/amd64/evdev
	install -Dm0644 evdev.conf $(DESTDIR)/usr/kernel/drv/evdev.conf

clean:
	rm -f evdev evdev.o
