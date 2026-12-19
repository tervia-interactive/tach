/* tach - PCI configuration space and enumeration (x86 mechanism #1) */
#include <hw/pci.h>
#include <hal/io.h>
#include <kernel/string.h>

#define PCI_MAX_DEVICES 64
#define PCI_CONFIG_ENABLE 0x80000000u

static struct pci_device g_devices[PCI_MAX_DEVICES];
static size_t g_device_count;

uint32_t pci_read_config(uint8_t bus, uint8_t slot, uint8_t func,
                         uint8_t offset) {
    uint32_t address = PCI_CONFIG_ENABLE | ((uint32_t)bus << 16) |
                       ((uint32_t)slot << 11) | ((uint32_t)func << 8) |
                       (offset & 0xFCu);
    hal_port_out32(PCI_CONFIG_ADDRESS, address);
    uint32_t value = hal_port_in32(PCI_CONFIG_DATA);
    return value >> ((offset & 3u) * 8u);
}

void pci_write_config(uint8_t bus, uint8_t slot, uint8_t func,
                      uint8_t offset, uint32_t value) {
    uint32_t address = PCI_CONFIG_ENABLE | ((uint32_t)bus << 16) |
                       ((uint32_t)slot << 11) | ((uint32_t)func << 8) |
                       (offset & 0xFCu);
    hal_port_out32(PCI_CONFIG_ADDRESS, address);
    uint32_t shift = (offset & 3u) * 8u;
    uint32_t old = hal_port_in32(PCI_CONFIG_DATA);
    uint32_t mask = ~(0xFFu << shift);
    hal_port_out32(PCI_CONFIG_DATA, (old & mask) |
                   ((value & 0xFFu) << shift));
}

static void pci_add_device(uint8_t bus, uint8_t slot, uint8_t func) {
    uint32_t identity = pci_read_config(bus, slot, func, PCI_VENDOR_ID);
    uint16_t vendor = (uint16_t)(identity & 0xFFFFu);
    if (vendor == 0xFFFFu || g_device_count >= PCI_MAX_DEVICES) return;

    struct pci_device* device = &g_devices[g_device_count++];
    memset(device, 0, sizeof(*device));
    device->vendor_id = vendor;
    device->device_id = (uint16_t)(identity >> 16);
    uint32_t command = pci_read_config(bus, slot, func, PCI_COMMAND);
    device->command = (uint16_t)(command & 0xFFFFu);
    device->status = (uint16_t)(command >> 16);
    uint32_t revision = pci_read_config(bus, slot, func, PCI_REVISION_ID);
    device->revision_id = (uint8_t)(revision & 0xFFu);
    device->prog_if = (uint8_t)((revision >> 8) & 0xFFu);
    device->subclass = (uint8_t)((revision >> 16) & 0xFFu);
    device->class_code = (uint8_t)((revision >> 24) & 0xFFu);
    device->header_type =
        (uint8_t)(pci_read_config(bus, slot, func, PCI_HEADER_TYPE) >> 16);
    device->bus = bus;
    device->slot = slot;
    device->function = func;
    for (int i = 0; i < 6; i++)
        device->bar[i] = pci_read_config(bus, slot, func,
                                         (uint8_t)(PCI_BAR0 + 4 * i));
}

void pci_enumerate_devices(void) {
    g_device_count = 0;
    for (uint32_t bus = 0; bus < 256; bus++) {
        for (uint32_t slot = 0; slot < 32; slot++) {
            uint32_t identity = pci_read_config((uint8_t)bus, (uint8_t)slot,
                                                0, PCI_VENDOR_ID);
            if ((identity & 0xFFFFu) == 0xFFFFu) continue;
            pci_add_device((uint8_t)bus, (uint8_t)slot, 0);
            uint32_t header = pci_read_config((uint8_t)bus, (uint8_t)slot, 0,
                                              PCI_HEADER_TYPE);
            if (!((header >> 16) & 0x80u)) continue;
            for (uint32_t func = 1; func < 8; func++) {
                identity = pci_read_config((uint8_t)bus, (uint8_t)slot,
                                           (uint8_t)func, PCI_VENDOR_ID);
                if ((identity & 0xFFFFu) == 0xFFFFu) continue;
                pci_add_device((uint8_t)bus, (uint8_t)slot, (uint8_t)func);
            }
        }
    }
}

void pci_init(void) {
    pci_enumerate_devices();
}

struct pci_device* pci_find_device(uint16_t vendor_id, uint16_t device_id) {
    for (size_t i = 0; i < g_device_count; i++) {
        if (g_devices[i].vendor_id != vendor_id) continue;
        if (g_devices[i].device_id != device_id) continue;
        return &g_devices[i];
    }
    return NULL;
}

struct pci_device* pci_find_class(uint8_t class_code, uint8_t subclass,
                                  int index) {
    if (index < 0) index = 0;
    for (size_t i = 0; i < g_device_count; i++) {
        if (g_devices[i].class_code != class_code) continue;
        if (g_devices[i].subclass != subclass) continue;
        if (index-- == 0) return &g_devices[i];
    }
    return NULL;
}

size_t pci_device_count(void) { return g_device_count; }

struct pci_device* pci_device_at(size_t index) {
    return index < g_device_count ? &g_devices[index] : NULL;
}
