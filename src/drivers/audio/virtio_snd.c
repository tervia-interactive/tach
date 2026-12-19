/*
 * drivers/audio/virtio_snd.c - virtio-sound audio driver
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Real virtio-sound (QEMU -device virtio-sound-pci): Virtio 1.0 modern
 * PCI discovery, control queue (PCM set parameters / PCM prepare /
 * PCM release) and a TX virtqueue that carries PCM message headers
 * plus sample data. Exposes /dev/audio (raw PCM write, WAV header
 * stripped automatically) and /dev/mixer (master/PCM volume).
 *
 * The PCM stream is stereo 16-bit 44.1 kHz; the mixer scales samples
 * in software before they are queued. audio_beep synthesizes a square
 * wave (PC-speaker style) through the same stream.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/klog.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <hal/io.h>
#include <hw/pci.h>
#include <mm/vmm.h>
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <drivers/audio/virtio_snd.h>

/* virtio-sound PCI ids: modern non-transitional device. */
#define VIRTIO_VENDOR        0x1AF4
#define VIRTIO_SND_DEVICE    0x1059

#define VIRTIO_CAP_COMMON 1
#define VIRTIO_CAP_NOTIFY 2
#define VIRTIO_CAP_DEVICE 4

#define COMMON_DEVICE_STATUS      0x14
#define COMMON_QUEUE_SELECT       0x16
#define COMMON_QUEUE_SIZE         0x18
#define COMMON_QUEUE_ENABLE       0x1C
#define COMMON_QUEUE_NOTIFY_OFF   0x1E
#define COMMON_QUEUE_DESC         0x20
#define COMMON_QUEUE_DRIVER      0x28
#define COMMON_QUEUE_DEVICE      0x30
#define COMMON_DEVICE_FEATURE_SELECT 0x20
#define COMMON_DEVICE_FEATURE    0x10
#define COMMON_DRIVER_FEATURE_SELECT 0x24
#define COMMON_DRIVER_FEATURE    0x20

/* Common config offsets in the modern layout (spec 4.1.4):
 * feature select 0x00/0x04? In the common cap they are at
 * 0x10 (device features), 0x20/0x24 (driver features select/val). */
#define COMMON_FEATURES_SEL   0x00
#define COMMON_FEATURES_VAL   0x04
#define COMMON_DRIVER_FEAT_SEL 0x08
#define COMMON_DRIVER_FEAT_VAL 0x0C

#define STATUS_ACK      (1u << 1)
#define STATUS_DRIVER  (1u << 2)
#define STATUS_FEATURES (1u << 3)
#define STATUS_DRIVER_OK (1u << 4)
#define STATUS_FAILED   (1u << 7)

#define VIRTQ_DESC_F_NEXT  0x1
#define VIRTQ_DESC_F_WRITE 0x2

#define VIRTIO_SPINS 10000000u

struct virtq_desc {
    uint64_t address;
    uint32_t length;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

struct virtq_avail {
    uint16_t flags;
    uint16_t index;
    uint16_t ring[];
} __attribute__((packed));

struct virtq_used_element {
    uint32_t id;
    uint32_t length;
} __attribute__((packed));

struct virtq_used {
    uint16_t flags;
    uint16_t index;
    struct virtq_used_element ring[];
} __attribute__((packed));

/* virtio-sound virtqueue indices (device spec): 0 = control, 1 = event,
 * 2 = TX queue 0 (pcm), 3 = RX queue 0. */
#define SND_Q_CONTROL 0
#define SND_Q_TX       2

/* Control queue messages (virtio-sound spec 5.14.6). */
struct snd_msg_hdr {
    uint32_t code;              /* VIRTIO_SND_S_* */
    uint32_t control_code;      /* VIRTIO_SND_PCM_MSG_* or R_PCM_* */
    struct {
        uint32_t latency;
        uint32_t format;
        uint32_t rate;          /* VIRTIO_SND_PCM_RATE_44100 = 9 */
        uint32_t channels;
        uint32_t buffer;
    } params;
    uint32_t stream;            /* stream id */
} __attribute__((packed));

#define VIRTIO_SND_S_OK            0x00000000u
#define VIRTIO_SND_S_BAD_MSG       0x00000001u
#define VIRTIO_SND_S_NOT_SUPP      0x00000002u

#define VIRTIO_SND_R_PCM_SET_PARAMS 0x1101u
#define VIRTIO_SND_R_PCM_PREPARE   0x1102u
#define VIRTIO_SND_R_PCM_RELEASE  0x1103u
#define VIRTIO_SND_R_PCM_START    0x1104u
#define VIRTIO_SND_R_PCM_STOP     0x1105u

/* PCM header for TX buffers (virtio-sound spec 5.14.6.2). */
struct snd_pcm_xfer_hdr {
    uint32_t stream;            /* stream id */
} __attribute__((packed));

#define VIRTIO_SND_FMT_S16 2      /* VIRTIO_SND_PCM_FMT_S16 */
#define VIRTIO_SND_RATE_44100 9    /* VIRTIO_SND_PCM_RATE_44100 */

#define AUDIO_RATE     44100
#define AUDIO_CHANNELS 2
#define AUDIO_BITS     16
#define AUDIO_BLOCK_ALIGN (AUDIO_CHANNELS * AUDIO_BITS / 8)   /* 4 */

#define CHUNK_SAMPLES 1024         /* frames per transfer */
#define CHUNK_BYTES   (CHUNK_SAMPLES * AUDIO_BLOCK_ALIGN)

struct snd_queue {
    struct virtq_desc* descriptors;
    struct virtq_avail* available;
    volatile struct virtq_used* used;
    uint16_t size;
    uint16_t last_used;
};

struct wav_header {
    char riff[4];
    uint32_t file_size;
    char wave[4];
    char fmt[4];
    uint32_t fmt_size;
    uint16_t format;
    uint16_t channels;
    uint32_t sample_rate;
    uint32_t byte_rate;
    uint16_t block_align;
    uint16_t bits_per_sample;
    char data[4];
    uint32_t data_size;
} __attribute__((packed));

static struct {
    bool present;
    volatile uint8_t* common;
    volatile uint8_t* notify;
    uint32_t notify_multiplier;
    struct snd_queue control;
    struct snd_queue tx;
    uint8_t volume[MIXER_MAX];    /* 0..255, default ~200 */
    uint64_t bytes_played;
    /* WAV state machine for /dev/audio convenience writes */
    bool wav_header_pending;
    size_t wav_skip;
    uint32_t stream;
} g_snd;

/* ------------------------------------------------------------- helpers */

static uint8_t common_read8(size_t offset) {
    return g_snd.common[offset];
}
static void common_write8(size_t offset, uint8_t value) {
    g_snd.common[offset] = value;
}
static uint32_t common_read32(size_t offset) {
    return *(volatile uint32_t*)(g_snd.common + offset);
}
static void common_write32(size_t offset, uint32_t value) {
    *(volatile uint32_t*)(g_snd.common + offset) = value;
}
static void common_write64(size_t offset, uint64_t value) {
    common_write32(offset, (uint32_t)value);
    common_write32(offset + 4, (uint32_t)(value >> 32));
}

static void notify_queue(uint16_t queue_index, uint16_t notify_offset) {
    (void)queue_index;
    *(volatile uint16_t*)(g_snd.notify +
        g_snd.notify_multiplier * notify_offset) = 0;
}

/* --------------------------------------------------------- PCI discover */

static int find_capability(struct pci_device* pci, uint8_t wanted_type,
                           uint8_t* bar, uint32_t* offset, uint32_t* length,
                           uint32_t* extra) {
    uint32_t status = pci_read_config(pci->bus, pci->slot, pci->function,
                                      PCI_STATUS);
    if (!(status & (1u << 4))) return -ENODEV;
    uint8_t capability = (uint8_t)(pci_read_config(pci->bus, pci->slot,
        pci->function, 0x34) & 0xFCu);
    for (int guard = 0; capability && guard < 48; guard++) {
        uint8_t id = (uint8_t)pci_read_config(pci->bus, pci->slot,
            pci->function, capability);
        uint8_t next = (uint8_t)pci_read_config(pci->bus, pci->slot,
            pci->function, capability + 1);
        if (id == 0x09) {                      /* vendor-specific cap */
            uint8_t type = (uint8_t)pci_read_config(pci->bus, pci->slot,
                pci->function, capability + 3);
            if (type == wanted_type) {
                *bar = (uint8_t)pci_read_config(pci->bus, pci->slot,
                    pci->function, capability + 4);
                *offset = pci_read_config(pci->bus, pci->slot, pci->function,
                    capability + 8);
                *length = pci_read_config(pci->bus, pci->slot, pci->function,
                    capability + 12);
                if (extra)
                    *extra = pci_read_config(pci->bus, pci->slot,
                        pci->function, capability + 16);
                return 0;
            }
        }
        capability = (uint8_t)(next & 0xFCu);
    }
    return -ENODEV;
}

static uint64_t pci_bar_address(struct pci_device* pci, uint8_t bar) {
    uint64_t address = pci->bar[bar] & ~0xFu;
    if ((pci->bar[bar] & 0x4u) && bar + 1 < 6)
        address |= (uint64_t)pci->bar[bar + 1] << 32;
    return address;
}

static int map_region(uint64_t address, uint32_t length) {
    uintptr_t base = (uintptr_t)address;
    for (uintptr_t page = base & ~(uintptr_t)(PAGE_SIZE - 1);
         page < base + length; page += PAGE_SIZE) {
        int result = vmm_map(vmm_kernel_context(), (void*)page,
                             (phys_addr_t)page,
                             VMM_PRESENT | VMM_WRITABLE | VMM_NOCACHE);
        if (result < 0) return result;
    }
    return 0;
}

/* ------------------------------------------------------------ queue set */

static int setup_queue(uint16_t index, struct snd_queue* q) {
    *(volatile uint16_t*)(g_snd.common + COMMON_QUEUE_SELECT) = index;
    uint16_t size = (uint16_t)(common_read32(COMMON_QUEUE_SIZE) & 0xFFFFu);
    if (!size || size < 8) return -ENODEV;
    q->size = size;
    q->last_used = 0;

    size_t descriptor_bytes = (size_t)size * sizeof(struct virtq_desc);
    size_t available_bytes = 6 + (size_t)size * 2;
    uintptr_t used_offset = (descriptor_bytes + available_bytes + 4095) &
                            ~(uintptr_t)4095;
    size_t used_bytes = 6 + (size_t)size * sizeof(struct virtq_used_element);
    size_t pages = (used_offset + used_bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    void* memory = pmm_alloc_pages(pages);
    if (!memory) return -ENOMEM;
    memset(memory, 0, pages * PAGE_SIZE);

    q->descriptors = (struct virtq_desc*)memory;
    q->available = (struct virtq_avail*)((uint8_t*)memory +
                                          descriptor_bytes);
    q->used = (volatile struct virtq_used*)((uint8_t*)memory + used_offset);

    common_write64(COMMON_QUEUE_DESC, (uint64_t)(uintptr_t)q->descriptors);
    common_write64(COMMON_QUEUE_DRIVER, (uint64_t)(uintptr_t)q->available);
    common_write64(COMMON_QUEUE_DEVICE, (uint64_t)(uintptr_t)q->used);
    common_write32(COMMON_QUEUE_ENABLE, 1);
    return 0;
}

static uint16_t queue_notify_offset(uint16_t index) {
    *(volatile uint16_t*)(g_snd.common + COMMON_QUEUE_SELECT) = index;
    return (uint16_t)common_read32(COMMON_QUEUE_NOTIFY_OFF);
}

/* ----------------------------------------------------- control messages */

static int control_msg(uint32_t control_code, uint32_t latency, uint32_t format,
                       uint32_t rate, uint32_t channels, uint32_t stream) {
    struct snd_msg_hdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.code = VIRTIO_SND_S_OK;
    msg.control_code = control_code;
    msg.params.latency = latency;
    msg.params.format = format;
    msg.params.rate = rate;
    msg.params.channels = channels;
    msg.stream = stream;

    struct snd_queue* q = &g_snd.control;
    /* desc 0: the message; desc 1: status write-back */
    static uint32_t status;
    status = 0xFFFFFFFFu;
    q->descriptors[0].address = (uint64_t)(uintptr_t)&msg;
    q->descriptors[0].length = sizeof(msg);
    q->descriptors[0].flags = VIRTQ_DESC_F_NEXT;
    q->descriptors[0].next = 1;
    q->descriptors[1].address = (uint64_t)(uintptr_t)&status;
    q->descriptors[1].length = 4;
    q->descriptors[1].flags = VIRTQ_DESC_F_WRITE;
    q->descriptors[1].next = 0;

    uint16_t slot = q->available->index % q->size;
    q->available->ring[slot] = 0;
    __sync_synchronize();
    q->available->index++;
    __sync_synchronize();
    notify_queue(SND_Q_CONTROL, queue_notify_offset(SND_Q_CONTROL));

    for (uint32_t spin = 0; spin < VIRTIO_SPINS; spin++) {
        __sync_synchronize();
        if (q->used->index != q->last_used) {
            q->last_used = q->used->index;
            return status == VIRTIO_SND_S_OK ? 0 : -EIO;
        }
    }
    return -ETIMEOUT;
}

/* --------------------------------------------------------------- PCM TX */

/* Queue one PCM chunk (header + samples) on the TX queue and wait for
 * the device to consume it. Returns 0 or -errno. */
static int pcm_send(const void* samples, uint32_t bytes) {
    struct snd_queue* q = &g_snd.tx;

    static struct snd_pcm_xfer_hdr hdr;    /* stream id */
    hdr.stream = g_snd.stream;
    static int16_t scaled[CHUNK_SAMPLES * AUDIO_CHANNELS];
    const int16_t* in = samples;

    /* mixer: master then PCM volume, applied in 8.8 fixed point */
    uint32_t master = (uint32_t)g_snd.volume[MIXER_MASTER] + 1u;
    uint32_t pcm_v = (uint32_t)g_snd.volume[MIXER_PCM] + 1u;
    uint32_t frames = bytes / AUDIO_BLOCK_ALIGN;
    if (frames > CHUNK_SAMPLES) frames = CHUNK_SAMPLES;
    for (uint32_t i = 0; i < frames * AUDIO_CHANNELS; i++) {
        int32_t s = in[i];
        s = (s * master) >> 8;
        s = (s * pcm_v) >> 8;
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        scaled[i] = (int16_t)s;
    }
    uint32_t payload = frames * AUDIO_BLOCK_ALIGN;

    q->descriptors[0].address = (uint64_t)(uintptr_t)&hdr;
    q->descriptors[0].length = sizeof(hdr);
    q->descriptors[0].flags = VIRTQ_DESC_F_NEXT;
    q->descriptors[0].next = 1;
    q->descriptors[1].address = (uint64_t)(uintptr_t)scaled;
    q->descriptors[1].length = payload;
    q->descriptors[1].flags = 0;
    q->descriptors[1].next = 0;

    uint16_t slot = q->available->index % q->size;
    q->available->ring[slot] = 0;
    __sync_synchronize();
    q->available->index++;
    __sync_synchronize();
    notify_queue(SND_Q_TX, queue_notify_offset(SND_Q_TX));

    for (uint32_t spin = 0; spin < VIRTIO_SPINS; spin++) {
        __sync_synchronize();
        if (q->used->index != q->last_used) {
            q->last_used = q->used->index;
            return 0;
        }
    }
    return -ETIMEOUT;
}

/* ------------------------------------------------------------ interface */

ssize_t audio_write(const void* buffer, size_t count) {
    if (!buffer || !count) return -EINVAL;
    if (!g_snd.present) return -ENODEV;

    /* convenience: strip a RIFF/WAV header when the caller writes a
     * whole file through /dev/audio */
    const uint8_t* in = buffer;
    size_t remaining = count;
    if (!g_snd.bytes_played && count >= sizeof(struct wav_header) &&
        memcmp(in, "RIFF", 4) == 0 && memcmp(in + 8, "WAVE", 4) == 0) {
        const struct wav_header* wav = (const struct wav_header*)in;
        size_t header = sizeof(*wav);
        if (memcmp(wav->fmt, "fmt ", 4) != 0 ||
            memcmp(wav->data, "data", 4) != 0) {
            klog_warn("audio", "unsupported WAV layout");
            return -EINVAL;
        }
        if (wav->format != 1 || wav->channels != AUDIO_CHANNELS ||
            wav->bits_per_sample != AUDIO_BITS ||
            wav->sample_rate != AUDIO_RATE) {
            klog_warn("audio", "WAV must be PCM 16-bit %u Hz stereo",
                      AUDIO_RATE);
            return -EINVAL;
        }
        in += header;
        remaining = count - header;
    }

    size_t offset = 0;
    while (offset < remaining) {
        size_t chunk = remaining - offset;
        if (chunk > CHUNK_BYTES) chunk = CHUNK_BYTES;
        int result = pcm_send(in + offset, (uint32_t)chunk);
        if (result < 0) return result;
        g_snd.bytes_played += chunk;
        offset += chunk;
    }
    return (ssize_t)count;
}

ssize_t dev_audio_write(const void* buf, size_t count) {
    return audio_write(buf, count);
}

ssize_t dev_audio_read(void* buf, size_t count) {
    (void)buf;
    (void)count;
    return -ENOSYS;                     /* capture not implemented yet */
}

int dev_mixer_read(int channel, uint8_t* volume) {
    if (!volume) return -EINVAL;
    if (channel < 0 || channel >= MIXER_MAX) return -EINVAL;
    *volume = audio_get_volume(channel);
    return 0;
}

int dev_mixer_write(int channel, uint8_t volume) {
    return audio_set_volume(channel, volume);
}

int audio_set_volume(int channel, uint8_t volume) {
    if (channel < 0 || channel >= MIXER_MAX) return -EINVAL;
    g_snd.volume[channel] = volume;
    return 0;
}

uint8_t audio_get_volume(int channel) {
    return (channel >= 0 && channel < MIXER_MAX) ? g_snd.volume[channel] : 0;
}

uint32_t audio_sample_rate(void) { return AUDIO_RATE; }
uint16_t audio_channels(void) { return AUDIO_CHANNELS; }
uint16_t audio_bits(void) { return AUDIO_BITS; }
uint64_t audio_bytes_played(void) { return g_snd.bytes_played; }

ssize_t audio_beep(uint32_t freq_hz, uint32_t duration_ms) {
    if (freq_hz == 0 || freq_hz > 20000) return -EINVAL;
    size_t total_samples = (size_t)((uint64_t)AUDIO_RATE * duration_ms / 1000);
    size_t period = AUDIO_RATE / freq_hz;
    if (period == 0) period = 1;
    static int16_t buffer[CHUNK_SAMPLES * AUDIO_CHANNELS];
    size_t offset = 0;
    while (offset < total_samples) {
        size_t frames = total_samples - offset;
        if (frames > CHUNK_SAMPLES) frames = CHUNK_SAMPLES;
        for (size_t i = 0; i < frames; i++) {
            int16_t sample = ((offset + i) % period) < (period / 2)
                                 ? 8000 : -8000;
            buffer[i * 2] = sample;
            buffer[i * 2 + 1] = sample;
        }
        int result = pcm_send(buffer, (uint32_t)(frames * AUDIO_BLOCK_ALIGN));
        if (result < 0) return result;
        g_snd.bytes_played += frames * AUDIO_BLOCK_ALIGN;
        offset += frames;
    }
    return (ssize_t)(total_samples * AUDIO_BLOCK_ALIGN);
}

ssize_t audio_parse_wav(const void* data, size_t size, uint32_t* rate,
                        uint16_t* channels, uint16_t* bits) {
    if (!data || size < sizeof(struct wav_header)) return -EINVAL;
    const struct wav_header* wav = (const struct wav_header*)data;
    if (memcmp(wav->riff, "RIFF", 4) != 0 ||
        memcmp(wav->wave, "WAVE", 4) != 0) return -EINVAL;
    if (wav->format != 1) return -EINVAL;
    if (rate) *rate = wav->sample_rate;
    if (channels) *channels = wav->channels;
    if (bits) *bits = wav->bits_per_sample;
    return sizeof(struct wav_header);
}

bool virtio_snd_present(void) { return g_snd.present; }

/* ------------------------------------------------------- devfs devices */

static int snd_audio_open(struct vnode* vn, int flags) {
    (void)vn;
    if (!g_snd.present) return -ENODEV;
    if (flags & 3 /* O_RDWR|O_WRONLY is 1|2 */) return 0;
    return 0;
}

static ssize_t snd_audio_write(struct vnode* vn, const void* buf,
                              size_t count, int64_t offset) {
    (void)vn;
    if (offset != 0 && offset != (int64_t)g_snd.bytes_played) return -EINVAL;
    return audio_write(buf, count);
}

static ssize_t snd_audio_read(struct vnode* vn, void* buf, size_t count,
                              int64_t offset) {
    (void)vn; (void)buf; (void)count; (void)offset;
    return -ENOSYS;                     /* capture not implemented yet */
}

static int snd_audio_close(struct vnode* vn) { (void)vn; return 0; }

/* /dev/mixer: ioctl-style via write of "channel:volume\n" and read of
 * "channel volume\n" strings (a real ioctl() syscall does not exist yet). */
static int mixer_parse(const char* text, int* channel, uint8_t* volume) {
    /* "N:V" or "N V" (decimal) */
    if (!text || !channel || !volume) return -EINVAL;
    int ch = 0, vol = 0;
    const char* p = text;
    if (*p < '0' || *p > '9') return -EINVAL;
    while (*p >= '0' && *p <= '9') ch = ch * 10 + (*p++ - '0');
    if (*p != ':' && *p != ' ' && *p != '\t') return -EINVAL;
    p++;
    if (*p < '0' || *p > '9') return -EINVAL;
    while (*p >= '0' && *p <= '9') vol = vol * 10 + (*p++ - '0');
    if (*p != '\n' && *p != '\0') return -EINVAL;
    if (ch >= MIXER_MAX || vol > 255) return -EINVAL;
    *channel = ch;
    *volume = (uint8_t)vol;
    return 0;
}

static ssize_t snd_mixer_write(struct vnode* vn, const void* buf,
                               size_t count, int64_t offset) {
    (void)vn;
    (void)offset;
    if (!buf || count == 0 || count > 31) return -EINVAL;
    char text[32];
    memcpy(text, buf, count);
    text[count] = '\0';
    int channel;
    uint8_t volume;
    if (mixer_parse(text, &channel, &volume) < 0) return -EINVAL;
    return audio_set_volume(channel, volume) < 0 ? -EINVAL : (ssize_t)count;
}

static ssize_t snd_mixer_read(struct vnode* vn, void* buf, size_t count,
                              int64_t offset) {
    (void)vn; (void)offset;
    if (count < 32) return -EINVAL;
    char* out = buf;
    size_t at = 0;
    for (int ch = 0; ch < MIXER_MAX; ch++) {
        uint8_t vol = audio_get_volume(ch);
        /* manual "ch:vol\n" */
        if (ch > 0) { if (at < count) out[at++] = '\n'; }
        if (at >= count) return -EINVAL;
        out[at++] = (char)('0' + ch);
        out[at++] = ':';
        if (vol == 0) {
            out[at++] = '0';
        } else {
            char digits[4];
            int n = 0;
            uint32_t v = vol;
            while (v) { digits[n++] = (char)('0' + v % 10u); v /= 10u; }
            while (n-- > 0 && at < count) out[at++] = digits[n];
        }
    }
    out[at++] = '\n';
    return (ssize_t)at;
}

static struct vnode_ops g_audio_ops = {
    .open = snd_audio_open,
    .close = snd_audio_close,
    .read = snd_audio_read,
    .write = snd_audio_write,
};

static struct vnode_ops g_mixer_ops = {
    .write = snd_mixer_write,
    .read = snd_mixer_read,
};

/* ------------------------------------------------------------- PCI init */

int virtio_snd_init(void) {
    struct pci_device* controller = NULL;
    for (size_t i = 0; i < pci_device_count(); i++) {
        struct pci_device* candidate = pci_device_at(i);
        if (!candidate || candidate->vendor_id != VIRTIO_VENDOR) continue;
        if (candidate->device_id == VIRTIO_SND_DEVICE)
            controller = candidate;
    }
    if (!controller) return 0;

    uint32_t command = pci_read_config(controller->bus, controller->slot,
                                       controller->function, PCI_COMMAND);
    pci_write_config(controller->bus, controller->slot, controller->function,
                     PCI_COMMAND, (command & 0xFFFFu) | 0x6u);

    uint8_t common_bar, notify_bar;
    uint32_t common_offset, common_length, notify_offset, notify_length;
    uint32_t notify_multiplier = 0;
    if (find_capability(controller, VIRTIO_CAP_COMMON, &common_bar,
                        &common_offset, &common_length, NULL) < 0)
        return -ENODEV;
    if (find_capability(controller, VIRTIO_CAP_NOTIFY, &notify_bar,
                        &notify_offset, &notify_length,
                        &notify_multiplier) < 0)
        return -ENODEV;

    uint64_t common_address = pci_bar_address(controller, common_bar) +
                              common_offset;
    uint64_t notify_address = pci_bar_address(controller, notify_bar) +
                              notify_offset;
    int result = map_region(common_address, common_length);
    if (result < 0) return result;
    result = map_region(notify_address, notify_length);
    if (result < 0) return result;

    memset(&g_snd, 0, sizeof(g_snd));
    g_snd.volume[MIXER_MASTER] = 200;
    g_snd.volume[MIXER_PCM] = 220;
    g_snd.common = (volatile uint8_t*)(uintptr_t)common_address;
    g_snd.notify = (volatile uint8_t*)(uintptr_t)notify_address;
    g_snd.notify_multiplier = notify_multiplier;

    /* reset and negotiate */
    common_write8(COMMON_DEVICE_STATUS, 0);
    for (uint32_t spin = 0; spin < VIRTIO_SPINS; spin++)
        if (common_read8(COMMON_DEVICE_STATUS) == 0) break;
    common_write8(COMMON_DEVICE_STATUS, STATUS_ACK);
    common_write8(COMMON_DEVICE_STATUS, STATUS_ACK | STATUS_DRIVER);
    /* feature select 0: nothing needed; claim VERSION_1 */
    common_write32(COMMON_DRIVER_FEATURE_SELECT, 0);
    common_write32(COMMON_DRIVER_FEATURE, 0);
    common_write8(COMMON_DEVICE_STATUS,
                  STATUS_ACK | STATUS_DRIVER | STATUS_FEATURES);
    if (!(common_read8(COMMON_DEVICE_STATUS) & STATUS_FEATURES))
        return -ENODEV;

    /* control queue + TX queue */
    result = setup_queue(SND_Q_CONTROL, &g_snd.control);
    if (result < 0) return result;
    result = setup_queue(SND_Q_TX, &g_snd.tx);
    if (result < 0) return result;

    common_write8(COMMON_DEVICE_STATUS,
                  STATUS_ACK | STATUS_DRIVER | STATUS_FEATURES |
                  STATUS_DRIVER_OK);

    /* configure stream 0: 16-bit 44.1 kHz stereo PCM */
    g_snd.stream = 0;
    result = control_msg(VIRTIO_SND_R_PCM_SET_PARAMS, 0 /* latency */,
                         VIRTIO_SND_FMT_S16, VIRTIO_SND_RATE_44100,
                         AUDIO_CHANNELS, g_snd.stream);
    if (result < 0) {
        klog_warn("audio", "PCM set parameters failed: %d", result);
        return result;
    }
    result = control_msg(VIRTIO_SND_R_PCM_PREPARE, 0, 0, 0, 0, g_snd.stream);
    if (result < 0) {
        klog_warn("audio", "PCM prepare failed: %d", result);
        return result;
    }
    result = control_msg(VIRTIO_SND_R_PCM_START, 0, 0, 0, 0, g_snd.stream);
    if (result < 0) {
        klog_warn("audio", "PCM start failed: %d", result);
        return result;
    }

    g_snd.present = true;
    (void)devfs_register_device("audio", &g_audio_ops);
    (void)devfs_register_device("mixer", &g_mixer_ops);
    klog_info("audio", "virtio-sound: PCM stream 0 running, /dev/audio "
              "and /dev/mixer registered (%u Hz, %u ch, %u-bit)",
              AUDIO_RATE, AUDIO_CHANNELS, AUDIO_BITS);
    return 1;
}
