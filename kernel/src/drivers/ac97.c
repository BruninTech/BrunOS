#include "drivers/ac97.h"

#include "arch/idt.h"
#include "arch/io.h"
#include "arch/spinlock.h"
#include "drivers/pci.h"
#include "drivers/pic.h"
#include "drivers/pit.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/pmm.h"

#define AC97_VENDOR_INTEL 0x8086u
#define AC97_DEVICE_ICH   0x2415u

/* Native Audio Mixer (NAM, BAR0) registers */
#define NAM_RESET        0x00u
#define NAM_MASTER_VOL   0x02u
#define NAM_PCM_OUT_VOL  0x18u
#define NAM_EXT_AUDIO_ID 0x28u
#define NAM_EXT_AUDIO_CS 0x2Au
#define NAM_PCM_DAC_RATE 0x2Cu

/* Native Audio Bus Master (NABM, BAR1) registers */
#define NABM_PO_BDBAR    0x10u
#define NABM_PO_CIV      0x14u
#define NABM_PO_LVI      0x15u
#define NABM_PO_SR       0x16u
#define NABM_PO_CR       0x1Bu
#define NABM_GLOB_CNT    0x2Cu
#define NABM_GLOB_STA    0x30u

#define GLOB_CNT_COLD_RST 0x02u
#define GLOB_STA_PRI_RDY  0x100u

#define PO_SR_DCH        0x01u
#define PO_SR_LVBCI      0x04u
#define PO_SR_BCIS       0x08u
#define PO_SR_FIFOE      0x10u
#define PO_SR_MASK       (PO_SR_LVBCI | PO_SR_BCIS | PO_SR_FIFOE)

#define PO_CR_RPBM       0x01u
#define PO_CR_RR         0x02u
#define PO_CR_IOCE       0x10u

#define AC97_BDL_ENTRIES 32u
#define AC97_PREFILL     4u
#define AC97_BDL_IOC     0x8000u

struct ac97_bdl_entry {
    uint32_t addr;
    uint16_t samples; /* number of 16-bit samples (NOT frames) */
    uint16_t flags;
} __attribute__((packed));

static spinlock_t g_ac97_lock = SPINLOCK_INIT;
static bool g_present = false;
static bool g_started = false;
static uint16_t g_nam = 0;
static uint16_t g_nabm = 0;
static uint8_t g_irq = 0;
static uint32_t g_rate = AC97_SAMPLE_RATE;

static uint64_t g_bdl_phys = 0;
static struct ac97_bdl_entry *g_bdl = NULL;
static uint64_t g_buf_phys[AC97_BDL_ENTRIES];
static int16_t *g_buf_virt[AC97_BDL_ENTRIES];
static uint8_t g_next_fill = 0;
static volatile uint64_t g_irq_count = 0;

static void ac97_irq_handler(struct interrupt_frame *frame) {
    (void)frame;
    if (!g_present) return;
    uint16_t sr = inw((uint16_t)(g_nabm + NABM_PO_SR));
    if (sr & PO_SR_MASK) {
        outw((uint16_t)(g_nabm + NABM_PO_SR), (uint16_t)(sr & PO_SR_MASK));
        g_irq_count++;
    }
}

void ac97_init(void) {
    g_present = false;
    g_started = false;
    g_irq_count = 0;

    struct pci_device dev;
    if (!pci_find_device(AC97_VENDOR_INTEL, AC97_DEVICE_ICH, &dev)) {
        kprintf("[INFO] No AC97 audio device found\n");
        return;
    }

    uint16_t nam = (uint16_t)(dev.bar[0] & ~0x3u);
    uint16_t nabm = (uint16_t)(dev.bar[1] & ~0x3u);
    if ((dev.bar[0] & 1u) == 0 || (dev.bar[1] & 1u) == 0 || nam == 0 || nabm == 0) {
        kprintf("[WARN] AC97 found with invalid I/O BARs (BAR0=0x%x BAR1=0x%x)\n",
                dev.bar[0], dev.bar[1]);
        return;
    }

    pci_enable_io_busmaster(&dev);

    /* Cold reset AC97 link with pre-sti-safe bounded polling (~100 ms max). */
    outl((uint16_t)(nabm + NABM_GLOB_CNT), GLOB_CNT_COLD_RST);
    bool ready = false;
    for (uint32_t ms = 0; ms < 100u; ms++) {
        if (inl((uint16_t)(nabm + NABM_GLOB_STA)) & GLOB_STA_PRI_RDY) {
            ready = true;
            break;
        }
        pit_delay_ms_poll(1u);
    }
    if (!ready) {
        kprintf("[WARN] AC97 primary codec not ready after cold reset (timed out)\n");
        return;
    }

    /* Reset codec & unmute Master / PCM Out to 0 dB */
    outw((uint16_t)(nam + NAM_RESET), 0x0000u);
    io_wait();
    outw((uint16_t)(nam + NAM_MASTER_VOL), 0x0000u);
    outw((uint16_t)(nam + NAM_PCM_OUT_VOL), 0x0000u);

    uint16_t ext_id = inw((uint16_t)(nam + NAM_EXT_AUDIO_ID));
    g_rate = AC97_SAMPLE_RATE;
    if (ext_id & 1u) {
        uint16_t cs = inw((uint16_t)(nam + NAM_EXT_AUDIO_CS));
        outw((uint16_t)(nam + NAM_EXT_AUDIO_CS), (uint16_t)(cs | 1u));
        outw((uint16_t)(nam + NAM_PCM_DAC_RATE), (uint16_t)AC97_SAMPLE_RATE);
        uint16_t actual = inw((uint16_t)(nam + NAM_PCM_DAC_RATE));
        if (actual >= 8000u) {
            g_rate = actual;
        }
    }

    /* Allocate BDL (1 page) + 32 DMA buffers strictly below 4 GiB physical (32-bit BDL addr). */
    uint64_t hhdm = pmm_hhdm_offset();
    g_bdl_phys = pmm_alloc_page_low32_zeroed();
    if (g_bdl_phys == 0 || g_bdl_phys > 0xFFFFFFFFULL) {
        if (g_bdl_phys != 0) pmm_free_page(g_bdl_phys);
        g_bdl_phys = 0;
        kprintf("[WARN] AC97 failed to allocate 32-bit DMA BDL page\n");
        return;
    }
    g_bdl = (struct ac97_bdl_entry *)(uintptr_t)(hhdm + g_bdl_phys);

    for (uint32_t i = 0; i < AC97_BDL_ENTRIES; i++) {
        uint64_t p = pmm_alloc_page_low32_zeroed();
        if (p == 0 || p > 0xFFFFFFFFULL) {
            if (p != 0) pmm_free_page(p);
            for (uint32_t j = 0; j < i; j++) {
                pmm_free_page(g_buf_phys[j]);
                g_buf_phys[j] = 0;
                g_buf_virt[j] = NULL;
            }
            pmm_free_page(g_bdl_phys);
            g_bdl_phys = 0;
            g_bdl = NULL;
            kprintf("[WARN] AC97 failed to allocate 32-bit DMA buffer page %u\n", i);
            return;
        }
        g_buf_phys[i] = p;
        g_buf_virt[i] = (int16_t *)(uintptr_t)(hhdm + p);
        g_bdl[i].addr = (uint32_t)p;
        g_bdl[i].samples = (uint16_t)(AC97_BUF_FRAMES * 2u); /* 2048 16-bit samples */
        g_bdl[i].flags = AC97_BDL_IOC;
    }

    /* Reset PCM Out channel with bounded pre-sti-safe timeout (~50 ms max). */
    outb((uint16_t)(nabm + NABM_PO_CR), PO_CR_RR);
    bool rr_done = false;
    for (uint32_t ms = 0; ms < 50u; ms++) {
        if ((inb((uint16_t)(nabm + NABM_PO_CR)) & PO_CR_RR) == 0) {
            rr_done = true;
            break;
        }
        pit_delay_ms_poll(1u);
    }
    if (!rr_done) {
        kprintf("[WARN] AC97 PCM Out reset timed out; disabling audio\n");
        for (uint32_t j = 0; j < AC97_BDL_ENTRIES; j++) {
            pmm_free_page(g_buf_phys[j]);
            g_buf_phys[j] = 0;
            g_buf_virt[j] = NULL;
        }
        pmm_free_page(g_bdl_phys);
        g_bdl_phys = 0;
        g_bdl = NULL;
        return;
    }
    outw((uint16_t)(nabm + NABM_PO_SR), PO_SR_MASK);
    outl((uint16_t)(nabm + NABM_PO_BDBAR), (uint32_t)g_bdl_phys);

    g_nam = nam;
    g_nabm = nabm;
    g_irq = dev.irq_line;
    g_next_fill = 0;
    g_present = true;

    if (g_irq > 0 && g_irq < 16 && g_irq != 1 && g_irq != 12) {
        pic_register_irq(g_irq, ac97_irq_handler);
        pic_unmask_irq(g_irq);
    }

    kprintf("[OK] AC97 audio ready (PCI %u:%u.%u, NAM=0x%x NABM=0x%x IRQ=%u, %u Hz stereo S16)\n",
            dev.bus, dev.slot, dev.func, g_nam, g_nabm, (unsigned)g_irq, g_rate);
}

bool ac97_present(void) {
    return g_present;
}

uint32_t ac97_sample_rate(void) {
    return g_rate;
}

uint64_t ac97_irq_count(void) {
    return g_irq_count;
}

void ac97_start(void) {
    if (!g_present || g_started) return;
    uint64_t irq = spin_lock_irqsave(&g_ac97_lock);
    for (uint32_t i = 0; i < AC97_PREFILL; i++) {
        memset(g_buf_virt[i], 0, PAGE_SIZE);
    }
    g_next_fill = (uint8_t)AC97_PREFILL;
    outw((uint16_t)(g_nabm + NABM_PO_SR), PO_SR_MASK);
    outb((uint16_t)(g_nabm + NABM_PO_LVI), (uint8_t)(AC97_PREFILL - 1u));
    outb((uint16_t)(g_nabm + NABM_PO_CR), (uint8_t)(PO_CR_RPBM | PO_CR_IOCE));
    g_started = true;
    spin_unlock_irqrestore(&g_ac97_lock, irq);
}

void ac97_service(ac97_fill_fn_t fill_cb) {
    if (!g_present || !g_started || fill_cb == NULL) return;

    uint64_t irq = spin_lock_irqsave(&g_ac97_lock);
    uint8_t civ = (uint8_t)(inb((uint16_t)(g_nabm + NABM_PO_CIV)) & 31u);
    uint16_t sr = inw((uint16_t)(g_nabm + NABM_PO_SR));

    if (sr & PO_SR_DCH) {
        outw((uint16_t)(g_nabm + NABM_PO_SR), PO_SR_MASK);
        uint8_t idx = civ;
        for (uint32_t i = 0; i < AC97_PREFILL; i++) {
            fill_cb(g_buf_virt[idx], AC97_BUF_FRAMES);
            idx = (uint8_t)((idx + 1u) & 31u);
        }
        g_next_fill = idx;
        outb((uint16_t)(g_nabm + NABM_PO_LVI), (uint8_t)((idx - 1u) & 31u));
        outb((uint16_t)(g_nabm + NABM_PO_CR), (uint8_t)(PO_CR_RPBM | PO_CR_IOCE));
        spin_unlock_irqrestore(&g_ac97_lock, irq);
        return;
    }

    if (sr & PO_SR_MASK) {
        outw((uint16_t)(g_nabm + NABM_PO_SR), (uint16_t)(sr & PO_SR_MASK));
    }

    uint32_t queued = (uint32_t)((g_next_fill - civ) & 31u);
    while (queued < AC97_PREFILL) {
        uint8_t idx = g_next_fill;
        fill_cb(g_buf_virt[idx], AC97_BUF_FRAMES);
        outb((uint16_t)(g_nabm + NABM_PO_LVI), idx);
        g_next_fill = (uint8_t)((idx + 1u) & 31u);
        queued++;
    }
    spin_unlock_irqrestore(&g_ac97_lock, irq);
}
