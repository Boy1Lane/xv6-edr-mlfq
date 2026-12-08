// Host unit test suite for kernel/sha256.c (FIPS 180-4 SHA-256,
// RFC 4231 HMAC-SHA256, and constant-time comparison).

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../kernel/types.h"
#include "../kernel/sha256.h"

static void hex_to_bytes(const char *hex, uint8 *out, uint len) {
  for (uint i = 0; i < len; i++) {
    unsigned int b = 0;
    sscanf(hex + 2 * i, "%2x", &b);
    out[i] = (uint8)b;
  }
}

static void test_sha256_vector(const void *msg, uint len, const char *expected) {
  uint8 got[32], want[32];
  sha256_ctx ctx;

  sha256_init(&ctx);
  sha256_update(&ctx, msg, len);
  sha256_final(&ctx, got);

  hex_to_bytes(expected, want, 32);
  assert(memcmp(got, want, 32) == 0);
}

static void test_hmac_vector(const void *key, uint klen, const void *msg, uint mlen,
                             const char *expected) {
  uint8 got[32], want[32];

  hmac_sha256(key, klen, msg, mlen, got);
  hex_to_bytes(expected, want, 32);
  assert(memcmp(got, want, 32) == 0);
}

int main(void) {
  // FIPS 180-4 SHA-256 test vectors
  test_sha256_vector("", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  test_sha256_vector("abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  test_sha256_vector("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56,
                     "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

  // Streaming / partial-block split equivalence
  {
    const char *long_msg = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
                           "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    uint8 got[32], want[32];
    sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, long_msg, 17);
    sha256_update(&ctx, long_msg + 17, 65);
    sha256_update(&ctx, long_msg + 82, (uint)strlen(long_msg) - 82);
    sha256_final(&ctx, got);
    hex_to_bytes("cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1", want, 32);
    assert(memcmp(got, want, 32) == 0);
  }

  // RFC 4231 HMAC-SHA256 Test Case 1
  {
    uint8 key[20];
    memset(key, 0x0b, sizeof(key));
    test_hmac_vector(key, 20, "Hi There", 8,
                     "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
  }

  // RFC 4231 Test Case 2 ("Jefe")
  test_hmac_vector("Jefe", 4, "what do ya want for nothing?", 28,
                   "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

  // RFC 4231 Test Case 3 (0xaa x 20, 0xdd x 50)
  {
    uint8 key[20], data[50];
    memset(key, 0xaa, sizeof(key));
    memset(data, 0xdd, sizeof(data));
    test_hmac_vector(key, 20, data, 50,
                     "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
  }

  // RFC 4231 Test Case 6 (131-byte key > 64-byte block size)
  {
    uint8 key[131];
    const char *msg = "Test Using Larger Than Block-Size Key - Hash Key First";
    memset(key, 0xaa, sizeof(key));
    test_hmac_vector(key, 131, msg, (uint)strlen(msg),
                     "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
  }

  // Constant-time comparison checks
  {
    const uint8 a[32] = {1, 2, 3, 4};
    uint8 b[32] = {1, 2, 3, 4};
    assert(ct_memcmp(a, b, 32) == 0);
    b[0] ^= 1;
    assert(ct_memcmp(a, b, 32) != 0);
    b[0] ^= 1;
    b[31] ^= 0x80;
    assert(ct_memcmp(a, b, 32) != 0);
  }

  printf("test_crypto: all SHA-256, RFC 4231 HMAC-SHA256, and ct_memcmp tests PASSED\n");
  return 0;
}
