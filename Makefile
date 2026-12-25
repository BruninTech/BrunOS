CC := clang
LD := ld.lld

KERNEL_ELF := build/brunos64.elf
ISO := build/brunos64.iso
ISO_ROOT := build/iso_root
LIMINE_DIR := vendor/limine
LIMINE_TOOL := $(LIMINE_DIR)/limine

KERNEL_SRCS := $(shell find kernel/src -type f -name '*.c' | sort)
KERNEL_OBJS := $(patsubst kernel/src/%.c,build/obj/kernel/%.o,$(KERNEL_SRCS))

CFLAGS := --target=x86_64-elf -Wall -Wextra -Werror -std=gnu11 -g -O2 \
          -ffreestanding -fno-stack-protector -fno-stack-check -fno-lto -fno-PIC \
          -m64 -march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 -mno-red-zone \
          -mcmodel=kernel -Ikernel/include

LDFLAGS := -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -T kernel/linker.ld

.PHONY: all run debug test clean

all: $(ISO)

$(LIMINE_TOOL): $(LIMINE_DIR)/limine.c
	$(MAKE) -C $(LIMINE_DIR) CC=cc

build/obj/kernel/%.o: kernel/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(KERNEL_ELF): $(KERNEL_OBJS) kernel/linker.ld
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) $(KERNEL_OBJS) -o $@

$(ISO): $(KERNEL_ELF) boot/limine.conf $(LIMINE_TOOL)
	rm -rf $(ISO_ROOT)
	mkdir -p $(ISO_ROOT)/boot/limine
	cp $(KERNEL_ELF) $(ISO_ROOT)/boot/brunos64.elf
	cp boot/limine.conf $(ISO_ROOT)/boot/limine/limine.conf
	cp $(LIMINE_DIR)/limine-bios.sys $(ISO_ROOT)/boot/limine/limine-bios.sys
	cp $(LIMINE_DIR)/limine-bios-cd.bin $(ISO_ROOT)/boot/limine/limine-bios-cd.bin
	xorriso -as mkisofs -R -r -J \
		-b boot/limine/limine-bios-cd.bin \
		-no-emul-boot -boot-load-size 4 -boot-info-table \
		--protective-msdos-label \
		$(ISO_ROOT) -o $(ISO)
	$(LIMINE_TOOL) bios-install $(ISO)

run: $(ISO)
	qemu-system-x86_64 -m 512M -cdrom $(ISO) -serial stdio -no-reboot

debug: $(ISO)
	qemu-system-x86_64 -m 512M -cdrom $(ISO) -serial stdio \
		-d int,cpu_reset -no-reboot -no-shutdown -s -S

test: $(ISO)
	./scripts/test_qemu.sh

clean:
	rm -rf build serial.log /tmp/brunos-mon.sock
