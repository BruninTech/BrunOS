#include "arch/gdt.h"

#include "lib/string.h"

struct gdt_entry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
} __attribute__((packed));

struct tss_descriptor {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
    uint32_t base_upper;
    uint32_t reserved;
} __attribute__((packed));

struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

struct tss64 {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist1;
    uint64_t ist2;
    uint64_t ist3;
    uint64_t ist4;
    uint64_t ist5;
    uint64_t ist6;
    uint64_t ist7;
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iopb_offset;
} __attribute__((packed));

struct gdt_table {
    struct gdt_entry      entries[5];
    struct tss_descriptor tss;
} __attribute__((packed));

extern void gdt_load(const struct gdt_ptr *gdtr);
extern void tss_load(uint16_t selector);

static struct gdt_table g_gdt __attribute__((aligned(16)));
static struct tss64 g_tss __attribute__((aligned(16)));
static uint8_t g_df_stack[16384] __attribute__((aligned(16)));

static void gdt_set_entry(int index, uint8_t access, uint8_t gran) {
    g_gdt.entries[index].limit_low   = 0;
    g_gdt.entries[index].base_low    = 0;
    g_gdt.entries[index].base_mid    = 0;
    g_gdt.entries[index].access      = access;
    g_gdt.entries[index].granularity = gran;
    g_gdt.entries[index].base_high   = 0;
}

static void gdt_set_tss(uint64_t base, uint32_t limit) {
    g_gdt.tss.limit_low   = (uint16_t)(limit & 0xFFFF);
    g_gdt.tss.base_low    = (uint16_t)(base & 0xFFFF);
    g_gdt.tss.base_mid    = (uint8_t)((base >> 16) & 0xFF);
    g_gdt.tss.access      = 0x89; /* Present, 64-bit TSS (Available) */
    g_gdt.tss.granularity = (uint8_t)((limit >> 16) & 0x0F);
    g_gdt.tss.base_high   = (uint8_t)((base >> 24) & 0xFF);
    g_gdt.tss.base_upper  = (uint32_t)(base >> 32);
    g_gdt.tss.reserved    = 0;
}

void gdt_init(void) {
    memset(&g_gdt, 0, sizeof(g_gdt));
    memset(&g_tss, 0, sizeof(g_tss));

    gdt_set_entry(0, 0x00, 0x00); /* 0x00: Null */
    gdt_set_entry(1, 0x9A, 0x20); /* 0x08: Kernel 64-bit code */
    gdt_set_entry(2, 0x92, 0x00); /* 0x10: Kernel 64-bit data */
    gdt_set_entry(3, 0xF2, 0x00); /* 0x18: User 64-bit data */
    gdt_set_entry(4, 0xFA, 0x20); /* 0x20: User 64-bit code */

    g_tss.ist1 = (uint64_t)(g_df_stack + sizeof(g_df_stack));
    g_tss.iopb_offset = sizeof(g_tss);
    gdt_set_tss((uint64_t)&g_tss, (uint32_t)(sizeof(g_tss) - 1));

    struct gdt_ptr gdtr = {
        .limit = (uint16_t)(sizeof(g_gdt) - 1),
        .base  = (uint64_t)&g_gdt
    };

    gdt_load(&gdtr);
    tss_load(GDT_TSS);
}

void gdt_set_rsp0(uint64_t rsp0) {
    g_tss.rsp0 = rsp0;
}
