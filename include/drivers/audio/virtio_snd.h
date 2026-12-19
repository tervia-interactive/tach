/*
 * drivers/audio/virtio_snd.h - virtio-sound audio driver
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#ifndef _DRIVERS_AUDIO_VIRTIO_SND_H
#define _DRIVERS_AUDIO_VIRTIO_SND_H

#include <kernel/types.h>

/* Bring the controller up (modern PCI virtio). Returns 1 when a
 * virtio-sound device was found and initialized, 0 when none, <0 error. */
int virtio_snd_init(void);
bool virtio_snd_present(void);

/* PCM stream: writes interleaved stereo 16-bit samples at 44.1 kHz.
 * Blocks until the samples are queued (buffered in the TX virtqueue). */
ssize_t audio_write(const void* buffer, size_t count);
/* Synthesized square wave; returns bytes written. */
ssize_t audio_beep(uint32_t freq_hz, uint32_t duration_ms);
/* PCM sample rate/channels/bits in effect. */
uint32_t audio_sample_rate(void);
uint16_t audio_channels(void);
uint16_t audio_bits(void);
uint64_t audio_bytes_played(void);

/* Parse a RIFF/WAVE header; returns header length or -1. */
ssize_t audio_parse_wav(const void* data, size_t size, uint32_t* rate,
                        uint16_t* channels, uint16_t* bits);

/* Mixer channels. */
#define MIXER_MASTER 0
#define MIXER_PCM    1
#define MIXER_MAX    2
int audio_set_volume(int channel, uint8_t volume);
uint8_t audio_get_volume(int channel);

/* devfs glue (/dev/audio, /dev/mixer). */
ssize_t dev_audio_write(const void* buf, size_t count);
ssize_t dev_audio_read(void* buf, size_t count);
int dev_mixer_read(int channel, uint8_t* volume);
int dev_mixer_write(int channel, uint8_t volume);

#endif /* _DRIVERS_AUDIO_VIRTIO_SND_H */
