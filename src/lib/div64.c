/* lib/div64.c - divisao 64-bit por software para alvos sem libgcc 32-bit.
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * O i686 nao tem divisao nativa de 64 bits: o gcc emite chamadas a
 * __udivdi3/__udivmoddi4 (normalmente resolvidas pela libgcc). Toolchains
 * sem a libgcc 32-bit (gcc parcialmente multilib) ficariam sem simbolo —
 * este arquivo fornece as rotinas dentro do proprio kernel, via
 * shift-and-subtract de 64 bits (so usa shifts/comparacoes/subtracoes,
 * que o i386 faz inline). O x86_64 divide 64-bit na CPU e nao chama nada
 * daqui; por isso o arquivo inteiro e' guardado por __i386__.
 */
#if defined(__i386__)

#include <kernel/types.h>

static void udivmod64(uint64_t numerator, uint64_t denominator,
                      uint64_t* quotient, uint64_t* remainder) {
    if (denominator == 0) {
        /* o kernel nunca deve dividir por zero; devolver o maximo em vez
         * de travar mantem o resto do boot vivo para o log apontar o erro */
        if (quotient) *quotient = ~(uint64_t)0;
        if (remainder) *remainder = numerator;
        return;
    }
    if (denominator > numerator) {
        if (quotient) *quotient = 0;
        if (remainder) *remainder = numerator;
        return;
    }
    /* divisao longa: o maior deslocamento seguro e' hb(num)-hb(den) —
     * com esse limite o divisor deslocado nunca passa de 64 bits (nao ha
     * wrap silencioso a subtrair). */
    int hb_numerator = -1, hb_denominator = -1;
    for (uint64_t v = numerator; v; v >>= 1) hb_numerator++;
    for (uint64_t v = denominator; v; v >>= 1) hb_denominator++;
    uint64_t q = 0;
    for (int i = hb_numerator - hb_denominator; i >= 0; i--) {
        uint64_t candidate = denominator << i;
        if (candidate <= numerator) {
            numerator -= candidate;
            q |= (uint64_t)1 << i;
        }
    }
    if (quotient) *quotient = q;
    if (remainder) *remainder = numerator;
}

uint64_t __udivdi3(uint64_t a, uint64_t b) {
    uint64_t q;
    udivmod64(a, b, &q, NULL);
    return q;
}

uint64_t __umoddi3(uint64_t a, uint64_t b) {
    uint64_t r;
    udivmod64(a, b, NULL, &r);
    return r;
}

uint64_t __udivmoddi4(uint64_t a, uint64_t b, uint64_t* rem) {
    uint64_t q, r;
    udivmod64(a, b, &q, &r);
    if (rem) *rem = r;
    return q;
}

static int64_t sdivmod64(int64_t a, int64_t b, int64_t* rem) {
    int negative = 0;
    uint64_t na = (uint64_t)a, nb = (uint64_t)b;
    if (a < 0) { negative ^= 1; na = (uint64_t)(-(a + 1)) + 1; }
    if (b < 0) { negative ^= 1; nb = (uint64_t)(-(b + 1)) + 1; }
    uint64_t q, r;
    udivmod64(na, nb, &q, &r);
    int64_t result = negative ? -(int64_t)(q - 1) - 1 : (int64_t)q;
    if (rem) *rem = a - result * b;
    return result;
}

int64_t __divdi3(int64_t a, int64_t b) { return sdivmod64(a, b, NULL); }

int64_t __moddi4(int64_t a, int64_t b) {
    int64_t r;
    (void)sdivmod64(a, b, &r);
    return r;
}

#endif /* __i386__ */
