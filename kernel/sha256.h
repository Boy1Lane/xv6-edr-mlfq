// SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104) for the xv6 kernel.
// Freestanding implementation used by the EDR subsystem for executable
// identity verification and whitelist integrity checks.

typedef struct sha256_ctx {
  uint32 state[8];
  uint64 bitlen;
  uint8 data[64];
  uint datalen;
} sha256_ctx;

void sha256_init(sha256_ctx *ctx);
void sha256_update(sha256_ctx *ctx, const void *data, uint len);
void sha256_final(sha256_ctx *ctx, uint8 out[32]);
void hmac_sha256(const void *key, uint keylen, const void *msg, uint msglen, uint8 out[32]);
int ct_memcmp(const void *a, const void *b, uint len);
