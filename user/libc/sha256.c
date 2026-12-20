/* sha256.c - SHA-256 (FIPS 180-4) para hash de senha com salt.
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Implementacao compacta para o userland (freestanding): alimenta o
 * estado com blocos de 64 bytes, saida de 32 bytes. Nao usa tabela
 * externa; os rounds seguem a especificacao. `sha256_hex` serializa o
 * digest em 64 caracteres hexadecimais (usado no /etc/passwd no formato
 * tach1$<salt>$<hex>).
 */
#include <tach.h>

typedef unsigned int sha_word;      /* 32 bits */
typedef unsigned long long sha_len; /* comprimento ate 2^61-1 */

#define ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
#define CH(x, y, z)  (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define EP0(x)  (ROTR(x, 2) ^ ROTR(x, 13) ^ ROTR(x, 22))
#define EP1(x)  (ROTR(x, 6) ^ ROTR(x, 11) ^ ROTR(x, 25))
#define SIG0(x) (ROTR(x, 7) ^ ROTR(x, 18) ^ ((x) >> 3))
#define SIG1(x) (ROTR(x, 17) ^ ROTR(x, 19) ^ ((x) >> 10))

static const sha_word K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffaU, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

struct sha256_ctx {
    sha_word state[8];
    sha_len total;               /* bytes processados */
    unsigned char buffer[64];    /* bloco parcial */
    unsigned buffered;
};

static void sha256_init(struct sha256_ctx* ctx) {
    ctx->state[0] = 0x6a09e667u; ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u; ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu; ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu; ctx->state[7] = 0x5be0cd19u;
    ctx->total = 0;
    ctx->buffered = 0;
}

static void sha256_block(struct sha256_ctx* ctx, const unsigned char* p) {
    sha_word w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((sha_word)p[i * 4] << 24) | ((sha_word)p[i * 4 + 1] << 16) |
               ((sha_word)p[i * 4 + 2] << 8) | (sha_word)p[i * 4 + 3];
    for (int i = 16; i < 64; i++)
        w[i] = SIG1(w[i - 2]) + w[i - 7] + SIG0(w[i - 15]) + w[i - 16];

    sha_word a = ctx->state[0], b = ctx->state[1];
    sha_word c = ctx->state[2], d = ctx->state[3];
    sha_word e = ctx->state[4], f = ctx->state[5];
    sha_word g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; i++) {
        sha_word t1 = h + EP1(e) + CH(e, f, g) + K[i] + w[i];
        sha_word t2 = EP0(a) + MAJ(a, b, c);
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b;
    ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f;
    ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_update(struct sha256_ctx* ctx, const unsigned char* data,
                          size_t length) {
    ctx->total += length;
    while (length) {
        size_t take = 64 - ctx->buffered;
        if (take > length) take = length;
        memcpy(ctx->buffer + ctx->buffered, data, take);
        ctx->buffered += (unsigned)take;
        if (ctx->buffered == 64) {
            sha256_block(ctx, ctx->buffer);
            ctx->buffered = 0;
        }
        data += take;
        length -= take;
    }
}

static void sha256_final(struct sha256_ctx* ctx, unsigned char out[32]) {
    /* padding: 0x80, zeros ate 56, comprimento de 64 bits big-endian */
    unsigned char pad[72];
    size_t padlen = (ctx->buffered < 56) ? 56 - ctx->buffered : 120 - ctx->buffered;
    memset(pad, 0, sizeof(pad));
    pad[0] = 0x80;
    sha_len bits = ctx->total * 8;
    unsigned char len[8];
    for (int i = 0; i < 8; i++) len[i] =
        (unsigned char)((bits >> (56 - 8 * i)) & 0xFFu);
    sha256_update(ctx, pad, padlen);
    sha256_update(ctx, len, 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4]     = (unsigned char)(ctx->state[i] >> 24);
        out[i * 4 + 1] = (unsigned char)(ctx->state[i] >> 16);
        out[i * 4 + 2] = (unsigned char)(ctx->state[i] >> 8);
        out[i * 4 + 3] = (unsigned char)(ctx->state[i]);
    }
}

void sha256(const void* data, size_t length, unsigned char digest[32]) {
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, (const unsigned char*)data, length);
    sha256_final(&ctx, digest);
}

static const char hex_digits[] = "0123456789abcdef";

void sha256_hex(const void* data, size_t length, char out[65]) {
    unsigned char digest[32];
    sha256(data, length, digest);
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex_digits[digest[i] >> 4];
        out[i * 2 + 1] = hex_digits[digest[i] & 15];
    }
    out[64] = '\0';
}
