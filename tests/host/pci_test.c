/*
 * tests/host/pci_test.c
 * Host test for PCI configuration-space access and enumeration, using a
 * fake port 0xCF8/0xCFC backend with one AHCI-like device.
 */
#include <kernel/types.h>
#include <kernel/string.h>
#include <hw/pci.h>
#include <hal/io.h>

static uint32_t g_config_address;

void hal_port_out32(uint16_t port, uint32_t value) {
    if (port == PCI_CONFIG_ADDRESS) g_config_address = value;
}

uint32_t hal_port_in32(uint16_t port) {
    if (port != PCI_CONFIG_DATA) return 0;
    uint32_t address = g_config_address;
    uint32_t bus = (address >> 16) & 0xFFu;
    uint32_t slot = (address >> 11) & 0x1Fu;
    uint32_t func = (address >> 8) & 0x7u;
    uint32_t offset = address & 0xFCu;
    if (bus != 0 || slot != 3 || func != 0) return 0xFFFFFFFFu;
    switch (offset) {
        case 0x00: return 0x56781234u; /* vendor 0x1234, device 0x5678 */
        case 0x04: return 0x00000007u; /* IO | MEM | bus master */
        case 0x08: return 0x01060117u; /* class 01, subclass 06, prog_if 01 */
        case 0x0C: return 0x00000000u;
        case 0x24: return 0xFEBF0000u; /* BAR5 (AHCI ABAR) */
        default: return 0;
    }
}

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)

int main(void) {
    pci_init();
    CHECK(pci_device_count() == 1);
    struct pci_device* device = pci_device_at(0);
    CHECK(device != NULL);
    CHECK(pci_device_at(1) == NULL);
    CHECK(device->vendor_id == 0x1234);
    CHECK(device->device_id == 0x5678);
    CHECK(device->bus == 0 && device->slot == 3 && device->function == 0);
    CHECK(device->class_code == PCI_CLASS_STORAGE);
    CHECK(device->subclass == PCI_CLASS_STORAGE_SATA);
    CHECK(device->prog_if == 0x01);
    CHECK(device->bar[5] == 0xFEBF0000u);

    CHECK(pci_find_device(0x1234, 0x5678) == device);
    CHECK(pci_find_device(0x1234, 0x9999) == NULL);
    CHECK(pci_find_class(PCI_CLASS_STORAGE, PCI_CLASS_STORAGE_SATA, 0)
          == device);
    CHECK(pci_find_class(PCI_CLASS_STORAGE, PCI_CLASS_STORAGE_SATA, 1)
          == NULL);

    /* Byte-granular writes go to the right byte lane of the config dword. */
    g_config_address = 0;
    pci_write_config(0, 3, 0, PCI_COMMAND, 0x06);
    CHECK(g_config_address == (0x80000000u | (3u << 11) | 0x04u));
    return 0;
}
