#ifndef BRUNOS_DRIVERS_PCI_H
#define BRUNOS_DRIVERS_PCI_H

#include <stdbool.h>
#include <stdint.h>

#define PCI_MAX_DEVICES 64

struct pci_device {
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint16_t vendor_id;
    uint16_t device_id;
    uint8_t  class_code;
    uint8_t  subclass;
    uint8_t  prog_if;
    uint8_t  irq_line;
    uint32_t bar[6];
};

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value);
uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_write16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint16_t value);
uint8_t  pci_read8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);

void pci_enumerate_all(void);
int  pci_device_count(void);
bool pci_get_device(int idx, struct pci_device *out);
bool pci_find_device(uint16_t vendor_id, uint16_t device_id, struct pci_device *out);
void pci_enable_io_busmaster(const struct pci_device *dev);
void pci_enable_mem_busmaster(const struct pci_device *dev);
uint64_t pci_read_bar64(const struct pci_device *dev, int bar_idx);

#endif
