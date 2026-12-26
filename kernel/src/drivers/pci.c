#include "drivers/pci.h"

#include "arch/io.h"

#define PCI_CONFIG_ADDR 0x0CF8u
#define PCI_CONFIG_DATA 0x0CFCu

static struct pci_device g_pci_devs[PCI_MAX_DEVICES];
static int g_pci_count = 0;
static bool g_pci_scanned = false;

static uint32_t pci_addr(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return (1u << 31) |
           ((uint32_t)bus << 16) |
           ((uint32_t)(slot & 0x1Fu) << 11) |
           ((uint32_t)(func & 0x07u) << 8) |
           ((uint32_t)offset & 0xFCu);
}

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    outl(PCI_CONFIG_ADDR, pci_addr(bus, slot, func, offset));
    return inl(PCI_CONFIG_DATA);
}

void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value) {
    outl(PCI_CONFIG_ADDR, pci_addr(bus, slot, func, offset));
    outl(PCI_CONFIG_DATA, value);
}

uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t v = pci_read32(bus, slot, func, offset);
    return (uint16_t)((v >> ((offset & 2u) * 8u)) & 0xFFFFu);
}

void pci_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t value) {
    uint32_t v = pci_read32(bus, slot, func, offset);
    uint32_t shift = (uint32_t)(offset & 2u) * 8u;
    v &= ~(0xFFFFu << shift);
    v |= ((uint32_t)value << shift);
    pci_write32(bus, slot, func, offset, v);
}

uint8_t pci_read8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t v = pci_read32(bus, slot, func, offset);
    return (uint8_t)((v >> ((offset & 3u) * 8u)) & 0xFFu);
}

void pci_enumerate_all(void) {
    g_pci_count = 0;
    g_pci_scanned = true;

    for (uint32_t bus = 0; bus < 256u; bus++) {
        for (uint8_t slot = 0; slot < 32u; slot++) {
            uint16_t v0 = pci_read16((uint8_t)bus, slot, 0, 0x00);
            if (v0 == 0xFFFFu) {
                continue;
            }
            uint8_t hdr = pci_read8((uint8_t)bus, slot, 0, 0x0E);
            uint8_t max_func = (hdr & 0x80u) ? 8u : 1u;
            for (uint8_t func = 0; func < max_func; func++) {
                uint16_t v = pci_read16((uint8_t)bus, slot, func, 0x00);
                if (v == 0xFFFFu) {
                    continue;
                }
                if (g_pci_count >= PCI_MAX_DEVICES) {
                    return;
                }
                struct pci_device *d = &g_pci_devs[g_pci_count++];
                d->bus        = (uint8_t)bus;
                d->slot       = slot;
                d->func       = func;
                d->vendor_id  = v;
                d->device_id  = pci_read16((uint8_t)bus, slot, func, 0x02);
                d->prog_if    = pci_read8((uint8_t)bus, slot, func, 0x09);
                d->subclass   = pci_read8((uint8_t)bus, slot, func, 0x0A);
                d->class_code = pci_read8((uint8_t)bus, slot, func, 0x0B);
                d->irq_line   = pci_read8((uint8_t)bus, slot, func, 0x3C);
                for (int i = 0; i < 6; i++) {
                    d->bar[i] = pci_read32((uint8_t)bus, slot, func, (uint8_t)(0x10 + i * 4));
                }
            }
        }
    }
}

int pci_device_count(void) {
    if (!g_pci_scanned) pci_enumerate_all();
    return g_pci_count;
}

bool pci_get_device(int idx, struct pci_device *out) {
    if (!g_pci_scanned) pci_enumerate_all();
    if (idx < 0 || idx >= g_pci_count || out == 0) {
        return false;
    }
    *out = g_pci_devs[idx];
    return true;
}

bool pci_find_device(uint16_t vendor_id, uint16_t device_id, struct pci_device *out) {
    if (!g_pci_scanned) pci_enumerate_all();
    for (int i = 0; i < g_pci_count; i++) {
        if (g_pci_devs[i].vendor_id == vendor_id && g_pci_devs[i].device_id == device_id) {
            if (out != 0) *out = g_pci_devs[i];
            return true;
        }
    }
    return false;
}

void pci_enable_io_busmaster(const struct pci_device *dev) {
    if (dev == 0) return;
    uint16_t cmd = pci_read16(dev->bus, dev->slot, dev->func, 0x04);
    cmd |= (1u << 0) | (1u << 2); /* I/O Space + Bus Master */
    cmd &= (uint16_t)~(1u << 10); /* Clear Interrupt Disable */
    pci_write16(dev->bus, dev->slot, dev->func, 0x04, cmd);
}

void pci_enable_mem_busmaster(const struct pci_device *dev) {
    if (dev == 0) return;
    uint16_t cmd = pci_read16(dev->bus, dev->slot, dev->func, 0x04);
    cmd |= (1u << 1) | (1u << 2); /* Memory Space + Bus Master */
    cmd &= (uint16_t)~(1u << 10); /* Clear Interrupt Disable */
    pci_write16(dev->bus, dev->slot, dev->func, 0x04, cmd);
}

uint64_t pci_read_bar64(const struct pci_device *dev, int bar_idx) {
    if (dev == 0 || bar_idx < 0 || bar_idx > 5) return 0;
    uint32_t lo = dev->bar[bar_idx];
    if (lo & 1u) {
        return (uint64_t)(lo & ~0x3u); /* I/O BAR */
    }
    uint32_t type = (lo >> 1) & 0x3u;
    uint64_t addr = (uint64_t)(lo & ~0xFu);
    if (type == 2u && bar_idx < 5) {
        uint32_t hi = dev->bar[bar_idx + 1];
        addr |= ((uint64_t)hi << 32);
    }
    return addr;
}
