#ifndef SOLIN_PKG_ED25519_H
#define SOLIN_PKG_ED25519_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Ed25519 arithmetic and SHA-512 adapted from the public-domain TweetNaCl
 * 20140427 release (https://tweetnacl.cr.yp.to/20140427/tweetnacl.c).
 * Verification uses RFC 8032's exact group equation and canonical scalars,
 * and accepts only non-identity public keys in the prime-order subgroup.
 */
typedef int64_t ed25519_field[16];

static bool ed25519_equal(const unsigned char a[32], const unsigned char b[32])
{
    unsigned difference = 0;
    for (unsigned i = 0; i < 32; ++i)
        difference |= a[i] ^ b[i];
    return difference == 0;
}

static const ed25519_field ed25519_zero,
    ed25519_one = {1}, ed25519_d = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
                                    0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203},
    ed25519_d2 = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
                  0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406},
    ed25519_base_x = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
                      0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169},
    ed25519_base_y = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                      0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666},
    ed25519_sqrt_minus_one = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
                              0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83};

static uint64_t ed25519_load_be64(const unsigned char *x)
{
    uint64_t i, u = 0;
    for (i = 0; i < 8; ++i)
        u = (u << 8) | x[i];
    return u;
}

static void ed25519_store_be64(unsigned char *x, uint64_t u)
{
    int i;
    for (i = 7; i >= 0; --i) {
        x[i] = u;
        u >>= 8;
    }
}

static void ed25519_field_copy(ed25519_field r, const ed25519_field a)
{
    int i;
    for (i = 0; i < 16; ++i)
        r[i] = a[i];
}

static void ed25519_field_carry(ed25519_field o)
{
    int i;
    int64_t c;
    for (i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536;
    }
}

static void ed25519_field_swap(ed25519_field p, ed25519_field q, int b)
{
    int64_t t, i, c = ~(b - 1);
    for (i = 0; i < 16; ++i) {
        t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void ed25519_field_encode(unsigned char *o, const ed25519_field n)
{
    int i, j, b;
    ed25519_field m, t;
    for (i = 0; i < 16; ++i)
        t[i] = n[i];
    ed25519_field_carry(t);
    ed25519_field_carry(t);
    ed25519_field_carry(t);
    for (j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        ed25519_field_swap(t, m, 1 - b);
    }
    for (i = 0; i < 16; ++i) {
        o[2 * i] = t[i] & 0xff;
        o[2 * i + 1] = t[i] >> 8;
    }
}

static int ed25519_field_differ(const ed25519_field a, const ed25519_field b)
{
    unsigned char c[32], d[32];
    ed25519_field_encode(c, a);
    ed25519_field_encode(d, b);
    return !ed25519_equal(c, d);
}

static unsigned char ed25519_field_parity(const ed25519_field a)
{
    unsigned char d[32];
    ed25519_field_encode(d, a);
    return d[0] & 1;
}

static void ed25519_field_decode(ed25519_field o, const unsigned char *n)
{
    int i;
    for (i = 0; i < 16; ++i)
        o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void ed25519_field_add(ed25519_field o, const ed25519_field a, const ed25519_field b)
{
    int i;
    for (i = 0; i < 16; ++i)
        o[i] = a[i] + b[i];
}

static void ed25519_field_sub(ed25519_field o, const ed25519_field a, const ed25519_field b)
{
    int i;
    for (i = 0; i < 16; ++i)
        o[i] = a[i] - b[i];
}

static void ed25519_field_mul(ed25519_field o, const ed25519_field a, const ed25519_field b)
{
    int64_t i, j, t[31];
    for (i = 0; i < 31; ++i)
        t[i] = 0;
    for (i = 0; i < 16; ++i)
        for (j = 0; j < 16; ++j)
            t[i + j] += a[i] * b[j];
    for (i = 0; i < 15; ++i)
        t[i] += 38 * t[i + 16];
    for (i = 0; i < 16; ++i)
        o[i] = t[i];
    ed25519_field_carry(o);
    ed25519_field_carry(o);
}

static void ed25519_field_square(ed25519_field o, const ed25519_field a)
{
    ed25519_field_mul(o, a, a);
}

static void ed25519_field_inverse(ed25519_field o, const ed25519_field i)
{
    ed25519_field c;
    int a;
    for (a = 0; a < 16; ++a)
        c[a] = i[a];
    for (a = 253; a >= 0; a--) {
        ed25519_field_square(c, c);
        if (a != 2 && a != 4)
            ed25519_field_mul(c, c, i);
    }
    for (a = 0; a < 16; ++a)
        o[a] = c[a];
}

static void ed25519_field_pow2523(ed25519_field o, const ed25519_field i)
{
    ed25519_field c;
    int a;
    for (a = 0; a < 16; ++a)
        c[a] = i[a];
    for (a = 250; a >= 0; a--) {
        ed25519_field_square(c, c);
        if (a != 1)
            ed25519_field_mul(c, c, i);
    }
    for (a = 0; a < 16; ++a)
        o[a] = c[a];
}

static uint64_t ed25519_sha_rotate(uint64_t x, int c)
{
    return (x >> c) | (x << (64 - c));
}
static uint64_t ed25519_sha_choose(uint64_t x, uint64_t y, uint64_t z)
{
    return (x & y) ^ (~x & z);
}
static uint64_t ed25519_sha_majority(uint64_t x, uint64_t y, uint64_t z)
{
    return (x & y) ^ (x & z) ^ (y & z);
}
static uint64_t ed25519_sha_sum0(uint64_t x)
{
    return ed25519_sha_rotate(x, 28) ^ ed25519_sha_rotate(x, 34) ^ ed25519_sha_rotate(x, 39);
}
static uint64_t ed25519_sha_sum1(uint64_t x)
{
    return ed25519_sha_rotate(x, 14) ^ ed25519_sha_rotate(x, 18) ^ ed25519_sha_rotate(x, 41);
}
static uint64_t ed25519_sha_sigma0(uint64_t x)
{
    return ed25519_sha_rotate(x, 1) ^ ed25519_sha_rotate(x, 8) ^ (x >> 7);
}
static uint64_t ed25519_sha_sigma1(uint64_t x)
{
    return ed25519_sha_rotate(x, 19) ^ ed25519_sha_rotate(x, 61) ^ (x >> 6);
}

static const uint64_t ed25519_sha_constants[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL};

static void ed25519_sha_blocks(unsigned char *x, const unsigned char *m, uint64_t n)
{
    uint64_t z[8], b[8], a[8], w[16], t;
    int i, j;

    for (i = 0; i < 8; ++i)
        z[i] = a[i] = ed25519_load_be64(x + 8 * i);

    while (n >= 128) {
        for (i = 0; i < 16; ++i)
            w[i] = ed25519_load_be64(m + 8 * i);

        for (i = 0; i < 80; ++i) {
            for (j = 0; j < 8; ++j)
                b[j] = a[j];
            t = a[7] + ed25519_sha_sum1(a[4]) + ed25519_sha_choose(a[4], a[5], a[6]) +
                ed25519_sha_constants[i] + w[i % 16];
            b[7] = t + ed25519_sha_sum0(a[0]) + ed25519_sha_majority(a[0], a[1], a[2]);
            b[3] += t;
            for (j = 0; j < 8; ++j)
                a[(j + 1) % 8] = b[j];
            if (i % 16 == 15)
                for (j = 0; j < 16; ++j)
                    w[j] += w[(j + 9) % 16] + ed25519_sha_sigma0(w[(j + 1) % 16]) +
                            ed25519_sha_sigma1(w[(j + 14) % 16]);
        }

        for (i = 0; i < 8; ++i) {
            a[i] += z[i];
            z[i] = a[i];
        }

        m += 128;
        n -= 128;
    }

    for (i = 0; i < 8; ++i)
        ed25519_store_be64(x + 8 * i, z[i]);
}

static const unsigned char ed25519_sha_initial[64] = {
    0x6a, 0x09, 0xe6, 0x67, 0xf3, 0xbc, 0xc9, 0x08, 0xbb, 0x67, 0xae, 0x85, 0x84, 0xca, 0xa7, 0x3b,
    0x3c, 0x6e, 0xf3, 0x72, 0xfe, 0x94, 0xf8, 0x2b, 0xa5, 0x4f, 0xf5, 0x3a, 0x5f, 0x1d, 0x36, 0xf1,
    0x51, 0x0e, 0x52, 0x7f, 0xad, 0xe6, 0x82, 0xd1, 0x9b, 0x05, 0x68, 0x8c, 0x2b, 0x3e, 0x6c, 0x1f,
    0x1f, 0x83, 0xd9, 0xab, 0xfb, 0x41, 0xbd, 0x6b, 0x5b, 0xe0, 0xcd, 0x19, 0x13, 0x7e, 0x21, 0x79};

static void ed25519_sha512(unsigned char *out, const unsigned char *m, uint64_t n)
{
    unsigned char h[64], x[256];
    uint64_t i, b = n;

    for (i = 0; i < 64; ++i)
        h[i] = ed25519_sha_initial[i];

    ed25519_sha_blocks(h, m, n);
    m += n;
    n &= 127;
    m -= n;

    for (i = 0; i < 256; ++i)
        x[i] = 0;
    for (i = 0; i < n; ++i)
        x[i] = m[i];
    x[n] = 128;

    n = 256 - 128 * (n < 112);
    x[n - 9] = b >> 61;
    ed25519_store_be64(x + n - 8, b << 3);
    ed25519_sha_blocks(h, x, n);

    for (i = 0; i < 64; ++i)
        out[i] = h[i];
}

static void ed25519_point_add(ed25519_field p[4], ed25519_field q[4])
{
    ed25519_field a, b, c, d, t, e, f, g, h;

    ed25519_field_sub(a, p[1], p[0]);
    ed25519_field_sub(t, q[1], q[0]);
    ed25519_field_mul(a, a, t);
    ed25519_field_add(b, p[0], p[1]);
    ed25519_field_add(t, q[0], q[1]);
    ed25519_field_mul(b, b, t);
    ed25519_field_mul(c, p[3], q[3]);
    ed25519_field_mul(c, c, ed25519_d2);
    ed25519_field_mul(d, p[2], q[2]);
    ed25519_field_add(d, d, d);
    ed25519_field_sub(e, b, a);
    ed25519_field_sub(f, d, c);
    ed25519_field_add(g, d, c);
    ed25519_field_add(h, b, a);

    ed25519_field_mul(p[0], e, f);
    ed25519_field_mul(p[1], h, g);
    ed25519_field_mul(p[2], g, f);
    ed25519_field_mul(p[3], e, h);
}

static void ed25519_point_swap(ed25519_field p[4], ed25519_field q[4], unsigned char b)
{
    int i;
    for (i = 0; i < 4; ++i)
        ed25519_field_swap(p[i], q[i], b);
}

static void ed25519_point_encode(unsigned char *r, ed25519_field p[4])
{
    ed25519_field tx, ty, zi;
    ed25519_field_inverse(zi, p[2]);
    ed25519_field_mul(tx, p[0], zi);
    ed25519_field_mul(ty, p[1], zi);
    ed25519_field_encode(r, ty);
    r[31] ^= ed25519_field_parity(tx) << 7;
}

static void ed25519_point_scale(ed25519_field p[4], ed25519_field q[4], const unsigned char *s)
{
    int i;
    ed25519_field_copy(p[0], ed25519_zero);
    ed25519_field_copy(p[1], ed25519_one);
    ed25519_field_copy(p[2], ed25519_one);
    ed25519_field_copy(p[3], ed25519_zero);
    for (i = 255; i >= 0; --i) {
        unsigned char b = (s[i / 8] >> (i & 7)) & 1;
        ed25519_point_swap(p, q, b);
        ed25519_point_add(q, p);
        ed25519_point_add(p, p);
        ed25519_point_swap(p, q, b);
    }
}

static void ed25519_base_scale(ed25519_field p[4], const unsigned char *s)
{
    ed25519_field q[4];
    ed25519_field_copy(q[0], ed25519_base_x);
    ed25519_field_copy(q[1], ed25519_base_y);
    ed25519_field_copy(q[2], ed25519_one);
    ed25519_field_mul(q[3], ed25519_base_x, ed25519_base_y);
    ed25519_point_scale(p, q, s);
}

static const unsigned char ed25519_order[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0x10};

static void ed25519_scalar_mod_order(unsigned char *r, int64_t x[64])
{
    int64_t carry, i, j;
    for (i = 63; i >= 32; --i) {
        carry = 0;
        for (j = i - 32; j < i - 12; ++j) {
            x[j] += carry - 16 * x[i] * ed25519_order[j - (i - 32)];
            carry = (x[j] + 128) >> 8;
            x[j] -= carry * 256;
        }
        x[j] += carry;
        x[i] = 0;
    }
    carry = 0;
    for (j = 0; j < 32; ++j) {
        x[j] += carry - (x[31] >> 4) * ed25519_order[j];
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (j = 0; j < 32; ++j)
        x[j] -= carry * ed25519_order[j];
    for (i = 0; i < 32; ++i) {
        x[i + 1] += x[i] >> 8;
        r[i] = x[i] & 255;
    }
}

static void ed25519_scalar_reduce(unsigned char *r)
{
    int64_t x[64], i;
    for (i = 0; i < 64; ++i)
        x[i] = (uint64_t)r[i];
    for (i = 0; i < 64; ++i)
        r[i] = 0;
    ed25519_scalar_mod_order(r, x);
}

static int ed25519_point_decode_negative(ed25519_field r[4], const unsigned char p[32])
{
    ed25519_field t, chk, num, den, den2, den4, den6;
    ed25519_field_copy(r[2], ed25519_one);
    ed25519_field_decode(r[1], p);
    ed25519_field_square(num, r[1]);
    ed25519_field_mul(den, num, ed25519_d);
    ed25519_field_sub(num, num, r[2]);
    ed25519_field_add(den, r[2], den);

    ed25519_field_square(den2, den);
    ed25519_field_square(den4, den2);
    ed25519_field_mul(den6, den4, den2);
    ed25519_field_mul(t, den6, num);
    ed25519_field_mul(t, t, den);

    ed25519_field_pow2523(t, t);
    ed25519_field_mul(t, t, num);
    ed25519_field_mul(t, t, den);
    ed25519_field_mul(t, t, den);
    ed25519_field_mul(r[0], t, den);

    ed25519_field_square(chk, r[0]);
    ed25519_field_mul(chk, chk, den);
    if (ed25519_field_differ(chk, num))
        ed25519_field_mul(r[0], r[0], ed25519_sqrt_minus_one);

    ed25519_field_square(chk, r[0]);
    ed25519_field_mul(chk, chk, den);
    if (ed25519_field_differ(chk, num))
        return -1;

    if (ed25519_field_parity(r[0]) == (p[31] >> 7))
        ed25519_field_sub(r[0], ed25519_zero, r[0]);

    ed25519_field_mul(r[3], r[0], r[1]);
    return 0;
}

static bool ed25519_scalar_canonical(const unsigned char scalar[32])
{
    for (int i = 31; i >= 0; --i) {
        if (scalar[i] != ed25519_order[i])
            return scalar[i] < ed25519_order[i];
    }
    return false;
}

static bool ed25519_public_key_point(const unsigned char key[32], ed25519_field negative[4])
{
    if (ed25519_point_decode_negative(negative, key))
        return false;

    /* Re-encode the input to require y < 2^255 - 19 and reject negative zero. */
    unsigned char encoded[32];
    ed25519_field point[4], multiple[4];
    memcpy(point, negative, sizeof(point));
    ed25519_field_sub(point[0], ed25519_zero, point[0]);
    ed25519_point_encode(encoded, point);
    static const unsigned char identity[32] = {1};
    if (!ed25519_equal(key, encoded) || ed25519_equal(key, identity))
        return false;

    memcpy(point, negative, sizeof(point));
    ed25519_point_scale(multiple, point, ed25519_order);
    ed25519_point_encode(encoded, multiple);
    return ed25519_equal(encoded, identity);
}

static inline bool pkg_ed25519_key_valid(const unsigned char key[32])
{
    ed25519_field point[4];
    return ed25519_public_key_point(key, point);
}

/* The caller places the message after 64 bytes reserved for encoded R and A. */
static inline bool pkg_ed25519_verify(const unsigned char key[32],
                                      const unsigned char signature[64], unsigned char *workspace,
                                      unsigned long message_size)
{
    ed25519_field result[4], point[4];
    if (!ed25519_scalar_canonical(signature + 32) || !ed25519_public_key_point(key, point))
        return false;

    unsigned char hash[64], encoded[32];
    memcpy(workspace, signature, 32);
    memcpy(workspace + 32, key, 32);
    ed25519_sha512(hash, workspace, 64 + message_size);
    ed25519_scalar_reduce(hash);

    /* R is accepted only if it matches the canonical encoding of [S]B - [H]A. */
    ed25519_point_scale(result, point, hash);
    ed25519_base_scale(point, signature + 32);
    ed25519_point_add(result, point);
    ed25519_point_encode(encoded, result);
    return ed25519_equal(encoded, signature);
}

#endif
