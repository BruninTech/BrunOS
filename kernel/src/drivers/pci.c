#include "drivers/pci.h"

#include "arch/io.h"

#define PCI_CONFIG_ADDR 0x0CF8u
#define PCI_CONFIG_DATA 0x0CFCu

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

bool pci_find_device(uint16_t vendor_id, uint16_t device_id, struct pci_device *out) {
    for (uint8_t bus = 0; bus < 32; bus++) {
        for (uint8_t slot = 0; slot < 32; slot++) {
            uint16_t v0 = pci_read16(bus, slot, 0, 0x00);
            if (v0 == 0xFFFFu) {
                continue;
            }
            uint8_t hdr = pci_read8(bus, slot, 0, 0x0E);
            uint8_t max_func = (hdr & 0x80u) ? 8u : 1u;
            for (uint8_t func = 0; func < max_func; func++) {
                uint16_t v = pci_read16(bus, slot, func, 0x00);
                if (v == 0xFFFFu) {
                    continue;
                }
                uint16_t d = pci_read16(bus, slot, func, 0x02);
                if (v == vendor_id && d == device_id) {
                    if (out != 0) {
                        out->bus = bus;
                        out->slot = slot;
                        out->func = func;
                        out->vendor_id = v;
                        out->device_id = d;
                        out->class_code = pci_read8(bus, slot, func, 0x0B);
                        out->subclass = pci_read8(bus, slot, func, 0x0A);
                        out->irq_line = pci_read8(bus, slot, func, 0x3C);
                        for (int i = 0; i < 6; i++) {
                            out->bar[i] = pci_read32(bus, slot, func, (uint8_t)(0x10 + i * 4));
                        }
                    }
                    return true;
                }
            }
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
