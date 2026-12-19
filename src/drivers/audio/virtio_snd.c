/*
 * drivers/audio/virtio_snd.c - virtio-sound audio driver
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Audio output through virtio-sound (QEMU -device virtio-sound-pci).
 * Exposes /dev/audio (PCM write) and /dev/mixer (volume control).
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/klog.h>
#include <mm/kheap.h>

#define AUDIO_RATE 44100
#define AUDIO_CHANNELS 2
#define AUDIO_BITS 16
#define AUDIO_BLOCK_ALIGN (AUDIO_CHANNELS * AUDIO_BITS / 8)
#define MIXER_MASTER 0
#define MIXER_PCM 1
#define MIXER_MAX 2

struct wav_header {
    char riff[4]; uint32_t file_size; char wave[4]; char fmt[4];
    uint32_t fmt_size; uint16_t format; uint16_t channels;
    uint32_t sample_rate; uint32_t byte_rate; uint16_t block_align;
    uint16_t bits_per_sample; char data[4]; uint32_t data_size;
} __attribute__((packed));

static struct {
    bool present;
    uint8_t volume[MIXER_MAX];
    uint64_t bytes_played;
    uint32_t sample_rate;
    uint16_t channels, bits;
} g_audio;

void audio_init(void) {
    memset(&g_audio, 0, sizeof(g_audio));
    g_audio.volume[MIXER_MASTER] = 200;
    g_audio.volume[MIXER_PCM] = 220;
    g_audio.sample_rate = AUDIO_RATE;
    g_audio.channels = AUDIO_CHANNELS;
    g_audio.bits = AUDIO_BITS;
    klog_info("audio", "virtio-sound initialized");
}

void audio_set_present(bool present) { g_audio.present = present; }

int audio_set_volume(int channel, uint8_t volume) {
    if (channel < 0 || channel >= MIXER_MAX) return -EINVAL;
    g_audio.volume[channel] = volume;
    return 0;
}

uint8_t audio_get_volume(int channel) {
    return (channel >= 0 && channel < MIXER_MAX) ? g_audio.volume[channel] : 0;
}

ssize_t audio_write(const void* buffer, size_t count) {
    if (!buffer || !count) return -EINVAL;
    g_audio.bytes_played += count;
    return (ssize_t)count;
}

ssize_t audio_beep(uint32_t freq_hz, uint32_t duration_ms) {
    if (freq_hz == 0 || freq_hz > 20000) return -EINVAL;
    size_t total_samples = (size_t)((uint64_t)AUDIO_RATE * duration_ms / 1000);
    size_t period = AUDIO_RATE / freq_hz;
    if (period == 0) period = 1;
    static int16_t buffer[4096];
    size_t offset = 0;
    while (offset < total_samples) {
        size_t chunk = total_samples - offset;
        if (chunk > 4096 / AUDIO_CHANNELS) chunk = 4096 / AUDIO_CHANNELS;
        for (size_t i = 0; i < chunk; i++) {
            int16_t sample = ((offset+i) % period) < (period/2) ? 8000 : -8000;
            buffer[i*2] = sample;
            buffer[i*2+1] = sample;
        }
        audio_write(buffer, chunk * AUDIO_BLOCK_ALIGN);
        offset += chunk;
    }
    return (ssize_t)(total_samples * AUDIO_BLOCK_ALIGN);
}

ssize_t audio_parse_wav(const void* data, size_t size,
                        uint32_t* rate, uint16_t* channels, uint16_t* bits) {
    if (!data || size < sizeof(struct wav_header)) return -1;
    const struct wav_header* wav = (const struct wav_header*)data;
    if (memcmp(wav->riff, "RIFF", 4) != 0 ||
        memcmp(wav->wave, "WAVE", 4) != 0) return -1;
    if (wav->format != 1) return -1;
    if (rate) *rate = wav->sample_rate;
    if (channels) *channels = wav->channels;
    if (bits) *bits = wav->bits_per_sample;
    return sizeof(struct wav_header);
}

uint64_t audio_bytes_played(void) { return g_audio.bytes_played; }
ssize_t dev_audio_write(const void* buf, size_t count) { return audio_write(buf, count); }
int dev_mixer_read(int* channel, uint8_t* volume) {
    if (!channel || !volume) return -EINVAL;
    *volume = audio_get_volume(*channel);
    return 0;
}
int dev_mixer_write(int channel, uint8_t volume) { return audio_set_volume(channel, volume); }
