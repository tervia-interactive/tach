#include <tach.h>
#include <tachc.h>

typedef signed short int16_t;
typedef unsigned int uint32_t;
typedef unsigned long long uint64_t;

/* play arquivo.wav: envia o WAV para /dev/audio (o driver valida o
 * cabecalho e reproduz 16-bit 44.1 kHz stereo). play -b freq s]
 * dispara um beep no lugar do arquivo. */

static unsigned char g_buf[4096];

int main(int argc, char** argv) {
    if (argc < 2) {
        eprintf("usage: play file.wav | -b freq_hz [duration_ms]\n");
        return 2;
    }
    if (strcmp(argv[1], "-b") == 0) {
        if (argc < 3) {
            eprintf("play: -b needs a frequency\n");
            return 2;
        }
        int freq = atoi(argv[2]);
        int ms = argc > 3 ? atoi(argv[3]) : 150;
        int audio = open("/dev/audio", 1 /* O_WRONLY */);
        if (audio < 0) {
            eprintf("play: /dev/audio not available\n");
            return 1;
        }
        /* a beep e sintetizada pelo driver: escreve um pedido especial
         * "B:freq:ms" no /dev/mixer? nao - usamos ioctl textual do mixer
         * e simplesmente geramos a onda aqui para nao depender disso. */
        /* 44100*ms/1000 == 441*ms/10: aritmetica 32-bit (i686 nao tem
         * divisao 64-bit sem libgcc — mantemos o userland sem -lgcc). */
        size_t total = (size_t)(441u * (uint32_t)ms / 10u);
        size_t period = 44100u / (uint32_t)(freq ? freq : 440);
        if (period == 0) period = 1;
        size_t sent = 0;
        while (sent < total) {
            size_t frames = total - sent;
            if (frames > sizeof(g_buf) / 4) frames = sizeof(g_buf) / 4;
            int16_t* out = (int16_t*)g_buf;
            for (size_t i = 0; i < frames; i++) {
                int16_t sample = ((sent + i) % period) < (period / 2)
                                     ? 8000 : -8000;
                out[i * 2] = sample;
                out[i * 2 + 1] = sample;
            }
            if (write_all(audio, g_buf, frames * 4) < 0) {
                eprintf("play: audio write failed\n");
                return 1;
            }
            sent += frames;
        }
        close(audio);
        puts_fd(1, "beep done\n");
        return 0;
    }
    int src = open(argv[1], 0 /* O_RDONLY */);
    if (src < 0) {
        eprintf("play: %s: cannot open\n", argv[1]);
        return 1;
    }
    int audio = open("/dev/audio", 1);
    if (audio < 0) {
        eprintf("play: /dev/audio not available\n");
        return 1;
    }
    for (;;) {
        ssize_t count = read(src, g_buf, sizeof(g_buf));
        if (count < 0) {
            eprintf("play: %s: read error\n", argv[1]);
            return 1;
        }
        if (count == 0) break;
        if (write_all(audio, g_buf, (size_t)count) < 0) {
            eprintf("play: audio write failed\n");
            return 1;
        }
    }
    close(src);
    close(audio);
    return 0;
}
