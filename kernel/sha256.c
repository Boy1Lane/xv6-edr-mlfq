// Freestanding SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104).
// Self-contained: requires only types.h and sha256.h.

#include "types.h"
#include "sha256.h"

#define ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
#define CH(x, y, z) (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define EP0(x) (ROTR(x, 2) ^ ROTR(x, 13) ^ ROTR(x, 22))
#define EP1(x) (ROTR(x, 6) ^ ROTR(x, 11) ^ ROTR(x, 25))
#define SIG0(x) (ROTR(x, 7) ^ ROTR(x, 18) ^ ((x) >> 3))
#define SIG1(x) (ROTR(x, 17) ^ ROTR(x, 19) ^ ((x) >> 10))

static const uint32 k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static void sha256_zero(void *ptr, uint len) {
  volatile uint8 *p = (volatile uint8 *)ptr;
  for (uint i = 0; i < len; i++)
    p[i] = 0;
}

static void sha256_copy(uint8 *dst, const uint8 *src, uint len) {
  for (uint i = 0; i < len; i++)
    dst[i] = src[i];
}

static void sha256_transform(sha256_ctx *ctx, const uint8 data[64]) {
  uint32 m[64];
  uint32 a, b, c, d, e, f, g, h, t1, t2;
  int i;

  for (i = 0; i < 16; i++)
    m[i] = ((uint32)data[i * 4] << 24) | ((uint32)data[i * 4 + 1] << 16) |
           ((uint32)data[i * 4 + 2] << 8) | (uint32)data[i * 4 + 3];
  for (; i < 64; i++)
    m[i] = SIG1(m[i - 2]) + m[i - 7] + SIG0(m[i - 15]) + m[i - 16];

  a = ctx->state[0];
  b = ctx->state[1];
  c = ctx->state[2];
  d = ctx->state[3];
  e = ctx->state[4];
  f = ctx->state[5];
  g = ctx->state[6];
  h = ctx->state[7];

  for (i = 0; i < 64; i++) {
    t1 = h + EP1(e) + CH(e, f, g) + k[i] + m[i];
    t2 = EP0(a) + MAJ(a, b, c);
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }

  ctx->state[0] += a;
  ctx->state[1] += b;
  ctx->state[2] += c;
  ctx->state[3] += d;
  ctx->state[4] += e;
  ctx->state[5] += f;
  ctx->state[6] += g;
  ctx->state[7] += h;
}

void sha256_init(sha256_ctx *ctx) {
  ctx->datalen = 0;
  ctx->bitlen = 0;
  ctx->state[0] = 0x6a09e667;
  ctx->state[1] = 0xbb67ae85;
  ctx->state[2] = 0x3c6ef372;
  ctx->state[3] = 0xa54ff53a;
  ctx->state[4] = 0x510e527f;
  ctx->state[5] = 0x9b05688c;
  ctx->state[6] = 0x1f83d9ab;
  ctx->state[7] = 0x5be0cd19;
}

void sha256_update(sha256_ctx *ctx, const void *vdata, uint len) {
  const uint8 *data = (const uint8 *)vdata;

  if (len == 0)
    return;

  if (ctx->datalen > 0) {
    uint space = 64 - ctx->datalen;
    if (len >= space) {
      sha256_copy(ctx->data + ctx->datalen, data, space);
      sha256_transform(ctx, ctx->data);
      ctx->bitlen += 512;
      ctx->datalen = 0;
      data += space;
      len -= space;
    } else {
      sha256_copy(ctx->data + ctx->datalen, data, len);
      ctx->datalen += len;
      return;
    }
  }

  while (len >= 64) {
    sha256_transform(ctx, data);
    ctx->bitlen += 512;
    data += 64;
    len -= 64;
  }

  if (len > 0) {
    sha256_copy(ctx->data, data, len);
    ctx->datalen = len;
  }
}

void sha256_final(sha256_ctx *ctx, uint8 out[32]) {
  uint i = ctx->datalen;

  // Pad: 0x80, zeros, then 64-bit big-endian bit length.
  if (ctx->datalen < 56) {
    ctx->data[i++] = 0x80;
    while (i < 56)
      ctx->data[i++] = 0x00;
  } else {
    ctx->data[i++] = 0x80;
    while (i < 64)
      ctx->data[i++] = 0x00;
    sha256_transform(ctx, ctx->data);
    for (uint z = 0; z < 56; z++)
      ctx->data[z] = 0x00;
  }

  ctx->bitlen += (uint64)ctx->datalen * 8;
  for (int j = 0; j < 8; j++)
    ctx->data[63 - j] = (uint8)(ctx->bitlen >> (j * 8));
  sha256_transform(ctx, ctx->data);

  for (int j = 0; j < 4; j++) {
    for (i = 0; i < 8; i++)
      out[i * 4 + j] = (uint8)(ctx->state[i] >> (24 - j * 8));
  }

  sha256_zero(ctx, sizeof(*ctx));
}

void hmac_sha256(const void *key, uint keylen, const void *msg, uint msglen, uint8 out[32]) {
  uint8 k_pad[64];
  uint8 ipad[64];
  uint8 opad[64];
  uint8 inner_hash[32];
  sha256_ctx ctx;

  sha256_zero(k_pad, sizeof(k_pad));
  if (keylen > 64) {
    sha256_init(&ctx);
    sha256_update(&ctx, key, keylen);
    sha256_final(&ctx, k_pad);
  } else if (keylen > 0) {
    sha256_copy(k_pad, (const uint8 *)key, keylen);
  }

  for (uint i = 0; i < 64; i++) {
    ipad[i] = k_pad[i] ^ 0x36;
    opad[i] = k_pad[i] ^ 0x5c;
  }

  sha256_init(&ctx);
  sha256_update(&ctx, ipad, sizeof(ipad));
  sha256_update(&ctx, msg, msglen);
  sha256_final(&ctx, inner_hash);

  sha256_init(&ctx);
  sha256_update(&ctx, opad, sizeof(opad));
  sha256_update(&ctx, inner_hash, sizeof(inner_hash));
  sha256_final(&ctx, out);

  sha256_zero(k_pad, sizeof(k_pad));
  sha256_zero(ipad, sizeof(ipad));
  sha256_zero(opad, sizeof(opad));
  sha256_zero(inner_hash, sizeof(inner_hash));
}

int ct_memcmp(const void *a, const void *b, uint len) {
  const volatile uint8 *pa = (const volatile uint8 *)a;
  const volatile uint8 *pb = (const volatile uint8 *)b;
  uint8 diff = 0;

  for (uint i = 0; i < len; i++)
    diff |= (uint8)(pa[i] ^ pb[i]);
  return diff != 0;
}
