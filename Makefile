CC := /usr/bin/clang
LD := /usr/bin/ld.lld
AS := nasm

KERNEL_ELF := build/brunos64.elf
INITRD_TAR := build/initrd.tar
INITRD_ROOT := build/initrd_root
DOOM_WAD := DOOM.WAD
DISK_IMG := brunos64-disk.img
ISO := build/brunos64.iso
ISO_ROOT := build/iso_root
SHELL_ISO := build/brunos64-shell.iso
SHELL_ISO_ROOT := build/iso_shell_root
TEST_ISO := build/brunos64-test.iso
TEST_ISO_ROOT := build/iso_test_root
LIMINE_DIR := vendor/limine
LIMINE_TOOL := $(LIMINE_DIR)/limine

KERNEL_SRCS := $(shell find kernel/src -type f -name '*.c' | sort)
KERNEL_OBJS := $(patsubst kernel/src/%.c,build/obj/kernel/%.o,$(KERNEL_SRCS))
KERNEL_ASM_SRCS := $(shell find kernel/src -type f -name '*.asm' | sort)
KERNEL_ASM_OBJS := $(patsubst kernel/src/%.asm,build/obj/kernel/%.asm.o,$(KERNEL_ASM_SRCS))

CFLAGS := --target=x86_64-elf -Wall -Wextra -Werror -std=gnu11 -g -O2 \
          -ffreestanding -fno-stack-protector -fno-stack-check -fno-lto -fno-PIC \
          -m64 -march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 -mno-red-zone \
          -mcmodel=kernel -Ikernel/include

ASFLAGS := -f elf64 -g -F dwarf

LDFLAGS := -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -T kernel/linker.ld

USER_CFLAGS := --target=x86_64-elf -Wall -Wextra -Werror -std=gnu11 -g -O2 \
               -ffreestanding -fno-stack-protector -fno-stack-check -fno-lto -fno-PIC \
               -m64 -march=x86-64 -msse -msse2 -mno-red-zone \
               -Iuser/libc/include

USER_LDFLAGS := -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -T user/linker.ld

USER_LIBC_SRCS := $(shell find user/libc/src -type f -name '*.c' | sort)
USER_LIBC_OBJS := $(patsubst user/libc/src/%.c,build/obj/user/libc/%.o,$(USER_LIBC_SRCS))
USER_CRT0_OBJ := build/obj/user/libc/crt0.asm.o

USER_TEST_NAMES := hello float_a float_b crash_div0 crash_kmem bad_syscall argv_echo fd_leak_crash fs_test gui_crash gui_hung stdin_echo audio_mix_test
USER_TEST_ELFS := $(patsubst %,build/user/tests/%.elf,$(USER_TEST_NAMES))

USER_APP_NAMES := brunsh spin gui_demo gui_paint terminal filemgr editor about doom_launcher timeset hwinfo inputdiag
USER_APP_ELFS := $(patsubst %,build/user/apps/%.elf,$(USER_APP_NAMES))

DOOM_SRC_NAMES := dummy am_map doomdef doomstat dstrings d_event d_items d_iwad d_loop d_main \
                  d_mode d_net f_finale f_wipe g_game hu_lib hu_stuff info i_cdmus i_endoom \
                  i_joystick i_scale i_sound i_system i_timer memio m_argv m_bbox m_cheat \
                  m_config m_controls m_fixed m_menu m_misc m_random p_ceilng p_doors p_enemy \
                  p_floor p_inter p_lights p_map p_maputl p_mobj p_plats p_pspr p_saveg p_setup \
                  p_sight p_spec p_switch p_telept p_tick p_user r_bsp r_data r_draw r_main \
                  r_plane r_segs r_sky r_things sha1 sounds statdump st_lib st_stuff s_sound \
                  tables v_video wi_stuff w_checksum w_file w_main w_wad z_zone w_file_stdc \
                  i_input i_video doomgeneric
DOOM_OBJS := $(patsubst %,build/obj/doom/%.o,$(DOOM_SRC_NAMES))
DOOM_PORT_OBJ := build/obj/user/apps/doom/doomgeneric_brunos.o
DOOM_KEYMAP_OBJ := build/obj/user/apps/doom/keymap.o
DOOM_SOUND_OBJ := build/obj/user/apps/doom/sound_brunos.o
DOOM_ELF := build/user/apps/doom.elf

MUSIC_MAIN_OBJ := build/obj/user/apps/music/main.o
MUSIC_MP3_OBJ := build/obj/user/apps/music/mp3_impl.o
MUSIC_ELF := build/user/apps/music.elf

MINIMP3_CFLAGS := --target=x86_64-elf -std=gnu11 -g -O2 \
                  -ffreestanding -fno-stack-protector -fno-stack-check -fno-lto -fno-PIC \
                  -m64 -march=x86-64 -msse -msse2 -mno-red-zone \
                  -Wall -Wno-unused -Wno-sign-compare -Wno-shift-negative-value \
                  -Iuser/libc/include -Ivendor/minimp3

WALLPAPER_MAIN_OBJ := build/obj/user/apps/wallpaper/main.o
WALLPAPER_STB_OBJ := build/obj/user/apps/wallpaper/stb_impl.o
WALLPAPER_ELF := build/user/apps/wallpaper.elf

STB_CFLAGS := --target=x86_64-elf -std=gnu11 -g -O2 \
              -ffreestanding -fno-stack-protector -fno-stack-check -fno-lto -fno-PIC \
              -m64 -march=x86-64 -msse -msse2 -mno-red-zone \
              -Wall -Wno-unused -Wno-sign-compare -Wno-shift-negative-value \
              -Iuser/libc/include -Ivendor/stb

DOOM_CFLAGS := --target=x86_64-elf -std=gnu11 -g -O2 \
               -ffreestanding -fno-stack-protector -fno-stack-check -fno-lto -fno-PIC \
               -m64 -march=x86-64 -msse -msse2 -mno-red-zone \
               -Wall -Wno-unused -Wno-sign-compare -Wno-missing-braces -Wno-pointer-sign \
               -Wno-char-subscripts -Wno-switch -Wno-format -Wno-format-security \
               -Wno-implicit-fallthrough -Wno-cast-align -Wno-deprecated-declarations \
               -Wno-tautological-compare -Wno-strict-aliasing -Wno-parentheses \
               -Wno-incompatible-pointer-types-discards-qualifiers \
               -D__BRUNOS__ -DFEATURE_SOUND -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 \
               -Iuser/libc/include -Ivendor/doomgeneric

INITRD_STATIC_FILES := $(shell find initrd -type f | sort)

USB_IMG := build/brunos64-usb.img
USB_ROOT := build/usb_root

.PHONY: all run debug test clean add-music grow-disk usb

all: $(ISO)

$(LIMINE_TOOL): $(LIMINE_DIR)/limine.c
	$(MAKE) -C $(LIMINE_DIR) CC=cc

build/obj/kernel/%.o: kernel/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

build/obj/kernel/%.asm.o: kernel/src/%.asm
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) $< -o $@

$(KERNEL_ELF): $(KERNEL_OBJS) $(KERNEL_ASM_OBJS) kernel/linker.ld
	@mkdir -p $(dir $@)
	$(LD) $(LDFLAGS) $(KERNEL_OBJS) $(KERNEL_ASM_OBJS) -o $@

$(USER_CRT0_OBJ): user/libc/src/crt0.asm
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) $< -o $@

build/obj/user/libc/%.o: user/libc/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

build/obj/user/tests/%.o: user/tests/%.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

build/user/tests/%.elf: build/obj/user/tests/%.o $(USER_CRT0_OBJ) $(USER_LIBC_OBJS) user/linker.ld
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) $(USER_CRT0_OBJ) $< $(USER_LIBC_OBJS) -o $@

build/obj/user/apps/%.o: user/apps/%/main.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

build/user/apps/%.elf: build/obj/user/apps/%.o $(USER_CRT0_OBJ) $(USER_LIBC_OBJS) user/linker.ld
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) $(USER_CRT0_OBJ) $< $(USER_LIBC_OBJS) -o $@

build/obj/doom/%.o: vendor/doomgeneric/%.c
	@mkdir -p $(dir $@)
	$(CC) $(DOOM_CFLAGS) -c $< -o $@

$(DOOM_PORT_OBJ): user/apps/doom/doomgeneric_brunos.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 -Ivendor/doomgeneric -c $< -o $@

$(DOOM_KEYMAP_OBJ): user/apps/doom/keymap.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(DOOM_SOUND_OBJ): user/apps/doom/sound_brunos.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -D__BRUNOS__ -DFEATURE_SOUND -Ivendor/doomgeneric -c $< -o $@

$(DOOM_ELF): $(DOOM_PORT_OBJ) $(DOOM_KEYMAP_OBJ) $(DOOM_SOUND_OBJ) $(DOOM_OBJS) $(USER_CRT0_OBJ) $(USER_LIBC_OBJS) user/linker.ld
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) $(USER_CRT0_OBJ) $(DOOM_PORT_OBJ) $(DOOM_KEYMAP_OBJ) $(DOOM_SOUND_OBJ) $(DOOM_OBJS) $(USER_LIBC_OBJS) -o $@

$(MUSIC_MP3_OBJ): user/apps/music/mp3_impl.c vendor/minimp3/minimp3.h
	@mkdir -p $(dir $@)
	$(CC) $(MINIMP3_CFLAGS) -c $< -o $@

$(MUSIC_MAIN_OBJ): user/apps/music/main.c vendor/minimp3/minimp3.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -Ivendor/minimp3 -c $< -o $@

$(MUSIC_ELF): $(MUSIC_MAIN_OBJ) $(MUSIC_MP3_OBJ) $(USER_CRT0_OBJ) $(USER_LIBC_OBJS) user/linker.ld
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) $(USER_CRT0_OBJ) $(MUSIC_MAIN_OBJ) $(MUSIC_MP3_OBJ) $(USER_LIBC_OBJS) -o $@

$(WALLPAPER_STB_OBJ): user/apps/wallpaper/stb_impl.c vendor/stb/stb_image.h
	@mkdir -p $(dir $@)
	$(CC) $(STB_CFLAGS) -c $< -o $@

$(WALLPAPER_MAIN_OBJ): user/apps/wallpaper/main.c vendor/stb/stb_image.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -Ivendor/stb -c $< -o $@

$(WALLPAPER_ELF): $(WALLPAPER_MAIN_OBJ) $(WALLPAPER_STB_OBJ) $(USER_CRT0_OBJ) $(USER_LIBC_OBJS) user/linker.ld
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) $(USER_CRT0_OBJ) $(WALLPAPER_MAIN_OBJ) $(WALLPAPER_STB_OBJ) $(USER_LIBC_OBJS) -o $@

$(INITRD_TAR): $(USER_TEST_ELFS) $(USER_APP_ELFS) $(DOOM_ELF) $(WALLPAPER_ELF) $(MUSIC_ELF) $(INITRD_STATIC_FILES)
	rm -rf $(INITRD_ROOT)
	mkdir -p $(INITRD_ROOT)/bin $(INITRD_ROOT)/tests
	cp -r initrd/. $(INITRD_ROOT)/
	cp $(USER_APP_ELFS) $(DOOM_ELF) $(WALLPAPER_ELF) $(MUSIC_ELF) $(INITRD_ROOT)/bin/
	cp $(USER_TEST_ELFS) $(INITRD_ROOT)/tests/
	tar --format=ustar -cf $(INITRD_TAR) -C $(INITRD_ROOT) .

$(ISO): $(KERNEL_ELF) $(INITRD_TAR) boot/limine.conf $(LIMINE_TOOL)
	@if [ ! -f "$(DOOM_WAD)" ]; then \
		echo "ERROR: $(DOOM_WAD) not found in project root. Please place DOOM.WAD there and retry." >&2; \
		exit 1; \
	fi
	rm -rf $(ISO_ROOT)
	mkdir -p $(ISO_ROOT)/boot/limine
	cp $(KERNEL_ELF) $(ISO_ROOT)/boot/brunos64.elf
	cp $(INITRD_TAR) $(ISO_ROOT)/boot/initrd.tar
	cp $(DOOM_WAD) $(ISO_ROOT)/DOOM.WAD
	cp boot/limine.conf $(ISO_ROOT)/boot/limine/limine.conf
	cp $(LIMINE_DIR)/limine-bios.sys $(ISO_ROOT)/boot/limine/limine-bios.sys
	cp $(LIMINE_DIR)/limine-bios-cd.bin $(ISO_ROOT)/boot/limine/limine-bios-cd.bin
	xorriso -as mkisofs -R -r -J \
		-b boot/limine/limine-bios-cd.bin \
		-no-emul-boot -boot-load-size 4 -boot-info-table \
		--protective-msdos-label \
		$(ISO_ROOT) -o $(ISO)
	$(LIMINE_TOOL) bios-install $(ISO)

$(SHELL_ISO): $(ISO)
	rm -rf $(SHELL_ISO_ROOT)
	mkdir -p $(SHELL_ISO_ROOT)/boot/limine
	cp $(ISO_ROOT)/boot/brunos64.elf $(SHELL_ISO_ROOT)/boot/brunos64.elf
	cp $(ISO_ROOT)/boot/initrd.tar $(SHELL_ISO_ROOT)/boot/initrd.tar
	cp $(ISO_ROOT)/DOOM.WAD $(SHELL_ISO_ROOT)/DOOM.WAD
	sed 's/^default_entry: 1/default_entry: 2/' $(ISO_ROOT)/boot/limine/limine.conf > $(SHELL_ISO_ROOT)/boot/limine/limine.conf
	cp $(LIMINE_DIR)/limine-bios.sys $(SHELL_ISO_ROOT)/boot/limine/limine-bios.sys
	cp $(LIMINE_DIR)/limine-bios-cd.bin $(SHELL_ISO_ROOT)/boot/limine/limine-bios-cd.bin
	xorriso -as mkisofs -R -r -J \
		-b boot/limine/limine-bios-cd.bin \
		-no-emul-boot -boot-load-size 4 -boot-info-table \
		--protective-msdos-label \
		$(SHELL_ISO_ROOT) -o $(SHELL_ISO)
	$(LIMINE_TOOL) bios-install $(SHELL_ISO)

$(TEST_ISO): $(ISO)
	rm -rf $(TEST_ISO_ROOT)
	mkdir -p $(TEST_ISO_ROOT)/boot/limine
	cp $(ISO_ROOT)/boot/brunos64.elf $(TEST_ISO_ROOT)/boot/brunos64.elf
	cp $(ISO_ROOT)/boot/initrd.tar $(TEST_ISO_ROOT)/boot/initrd.tar
	cp $(ISO_ROOT)/DOOM.WAD $(TEST_ISO_ROOT)/DOOM.WAD
	sed 's/^default_entry: 1/default_entry: 3/' $(ISO_ROOT)/boot/limine/limine.conf > $(TEST_ISO_ROOT)/boot/limine/limine.conf
	cp $(LIMINE_DIR)/limine-bios.sys $(TEST_ISO_ROOT)/boot/limine/limine-bios.sys
	cp $(LIMINE_DIR)/limine-bios-cd.bin $(TEST_ISO_ROOT)/boot/limine/limine-bios-cd.bin
	xorriso -as mkisofs -R -r -J \
		-b boot/limine/limine-bios-cd.bin \
		-no-emul-boot -boot-load-size 4 -boot-info-table \
		--protective-msdos-label \
		$(TEST_ISO_ROOT) -o $(TEST_ISO)
	$(LIMINE_TOOL) bios-install $(TEST_ISO)

QEMU_ACCEL ?= $(shell if [ -r /dev/kvm ] && [ -w /dev/kvm ]; then echo "-accel kvm -cpu host"; else echo "-accel tcg"; fi)
QEMU_AUDIO ?= $(shell ./scripts/qemu_audio_flags.sh)

add-music: export BRUNOS_SONGS_ENV = $(value SONGS)
add-music:
	@if [ -z "$$BRUNOS_SONGS_ENV" ]; then echo "Usage: make add-music SONGS=\"file1.mp3\"  (or a folder, or './scripts/add_music.sh file1 file2 ...')" >&2; exit 1; fi
	@DISK_IMG="$(DISK_IMG)" ./scripts/add_music.sh --from-env

grow-disk:
	@if [ -z "$(SIZE)" ]; then echo "Usage: make grow-disk SIZE=2G" >&2; exit 1; fi
	@DISK_IMG="$(DISK_IMG)" ./scripts/grow_disk.sh "$(SIZE)"

run: $(ISO)
	./scripts/ensure_disk.sh $(DISK_IMG)
	qemu-system-x86_64 $(QEMU_ACCEL) -m 512M -cdrom $(ISO) \
		-drive file=$(DISK_IMG),format=raw,if=ide,index=0,media=disk \
		$(QEMU_AUDIO) -boot d -serial stdio -no-reboot

debug: $(ISO)
	./scripts/ensure_disk.sh $(DISK_IMG)
	qemu-system-x86_64 -m 512M -cdrom $(ISO) \
		-drive file=$(DISK_IMG),format=raw,if=ide,index=0,media=disk \
		$(QEMU_AUDIO) -boot d -serial stdio -d int,cpu_reset -no-reboot -no-shutdown -s -S

usb: $(KERNEL_ELF) $(INITRD_TAR) boot/limine-usb.conf $(LIMINE_TOOL)
	rm -rf $(USB_ROOT)
	mkdir -p $(USB_ROOT)/boot/limine
	cp $(KERNEL_ELF) $(USB_ROOT)/boot/brunos64.elf
	cp $(INITRD_TAR) $(USB_ROOT)/boot/initrd.tar
	@if [ -f "$(DOOM_WAD)" ]; then \
		cp "$(DOOM_WAD)" $(USB_ROOT)/DOOM.WAD; \
		cp boot/limine-usb.conf $(USB_ROOT)/boot/limine/limine.conf; \
	else \
		echo "NOTE: DOOM.WAD not found; building USB image without DOOM.WAD."; \
		grep -v 'DOOM\.WAD' boot/limine-usb.conf > $(USB_ROOT)/boot/limine/limine.conf; \
	fi
	cp $(LIMINE_DIR)/limine-bios.sys $(USB_ROOT)/boot/limine/limine-bios.sys
	cp $(LIMINE_DIR)/limine-bios-cd.bin $(USB_ROOT)/boot/limine/limine-bios-cd.bin
	@BAD=$$(find $(USB_ROOT) -type f \( -iname 'wall.png' -o -iname '*.mp3' -o -iname '*.wav' -o -iname '*.ogg' -o -iname '*.flac' -o -iname '*.m4a' -o -iname '*.aac' -o -iname '*.opus' -o -iname '*.wma' -o -iname '*.mid' -o -iname '*.midi' \)); \
	if [ -n "$$BAD" ]; then \
		echo "ERROR: Forbidden personal media found in $(USB_ROOT): $$BAD" >&2; exit 1; \
	fi
	xorriso -as mkisofs -R -r -J \
		-b boot/limine/limine-bios-cd.bin \
		-no-emul-boot -boot-load-size 4 -boot-info-table \
		--protective-msdos-label \
		$(USB_ROOT) -o $(USB_IMG)
	$(LIMINE_TOOL) bios-install $(USB_IMG)
	@python3 -c 'import sys; p=sys.argv[1]; f=open(p,"r+b"); mbr=bytearray(f.read(512)); assert mbr[510:512]==b"\x55\xaa", "Missing MBR 0x55AA signature!"; mbr[446]=0x80 if mbr[446]==0x00 else mbr[446]; f.seek(0); f.write(mbr); f.close(); print(f"[OK] Verified MBR boot signature (0x55AA) and active flag (0x{mbr[446]:02x}) on {p}")' $(USB_IMG)
	@echo ""
	@echo "====================================================================="
	@echo "  BrunOS 64 USB image ready: $(USB_IMG)"
	@echo "  (wall.png and music files are NOT included.)"
	@echo ""
	@echo "  To write it to a Legacy BIOS USB flash drive (BE VERY CAREFUL):"
	@echo "    1. Plug in your USB stick and find its device name (e.g. /dev/sdb):"
	@echo "         lsblk -o NAME,SIZE,TRAN,MODEL,MOUNTPOINTS"
	@echo "    2. Unmount any auto-mounted partitions on that stick:"
	@echo "         sudo umount /dev/sdX*"
	@echo "    3. Write the image (REPLACES EVERYTHING on /dev/sdX!):"
	@echo "         sudo dd if=$(USB_IMG) of=/dev/sdX bs=4M status=progress conv=fsync && sync"
	@echo "    4. Reboot, enter BIOS/Boot Menu, and boot the USB in Legacy/CSM mode."
	@echo "       Try 'Safe Mode' if a PC hangs on disk or audio, or 'Hardware Info'"
	@echo "       to photograph your CPU, RAM, and PCI device IDs."
	@echo "====================================================================="

test: $(ISO) $(SHELL_ISO) $(TEST_ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ISO=$(TEST_ISO) ./scripts/test_qemu.sh
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_brunsh.sh $(SHELL_ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_disk.sh $(SHELL_ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_gui.sh $(ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_desktop_switch.sh $(ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_nested_shell.sh $(ISO) $(SHELL_ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_doom.sh $(ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_wallpaper.sh $(ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_audio.sh $(ISO) $(SHELL_ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_fixes.sh $(ISO) $(SHELL_ISO)
	QEMU_ACCEL="$(QEMU_ACCEL)" ./scripts/test_usb_compat.sh $(ISO)

clean:
	rm -rf build serial.log /tmp/brunos-mon.sock
