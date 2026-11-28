#include <stdio.h>
#include <string.h>
#include "PlatformCrypto.h"

static int failures;
static void check(const char *name, const unsigned char *got, const unsigned char *want, int len) {
  if (memcmp(got, want, (size_t)len) != 0) { printf("FAIL %s\n", name); failures++; }
  else printf("ok %s\n", name);
}

// Regression checks for src/platform_crypto_apple.c: NIST AES-GCM vectors plus a
// round trip and a forged-tag rejection. Run with `make test`.
int main(void) {
  unsigned char key[16] = {0};
  unsigned char iv[12] = {0};
  PPLT_CRYPTO_CONTEXT ctx = PltCreateCryptoContext(1);
  if (!ctx) return 2;

  /* NIST GCM test case 1: empty plaintext */
  unsigned char tag[16], out[16];
  int outlen = 0;
  unsigned char empty[1] = {0};
  int ok = PltEncryptMessage(ctx, ALGORITHM_AES_GCM, 0, key, 16, iv, 12, tag, 16, empty, 0, out, &outlen);
  unsigned char want_tag1[16] = {0x58,0xe2,0xfc,0xce,0xfa,0x7e,0x30,0x61,0x36,0x7f,0x1d,0x57,0xa4,0xe7,0x45,0x5a};
  printf("enc empty ok=%d len=%d\n", ok, outlen);
  check("tag empty", tag, want_tag1, 16);

  /* NIST GCM test case 2: one zero block */
  unsigned char plain[16] = {0};
  ok = PltEncryptMessage(ctx, ALGORITHM_AES_GCM, 0, key, 16, iv, 12, tag, 16, plain, 16, out, &outlen);
  unsigned char want_cipher[16] = {0x03,0x88,0xda,0xce,0x60,0xb6,0xa3,0x92,0xf3,0x28,0xc2,0xb9,0x71,0xb2,0xfe,0x78};
  unsigned char want_tag2[16] = {0xab,0x6e,0x47,0xd4,0x2c,0xec,0x13,0xbd,0xf5,0x3a,0x67,0xb2,0x12,0x57,0xbd,0xdf};
  printf("enc block ok=%d len=%d\n", ok, outlen);
  check("cipher block", out, want_cipher, 16);
  check("tag block", tag, want_tag2, 16);

  /* round trip with a different IV length to exercise the general J0 path */
  unsigned char iv8[8] = {1,2,3,4,5,6,7,8};
  unsigned char message[37];
  for (int index = 0; index < 37; index++) {
    message[index] = (unsigned char)('a' + index % 26);
  }
  unsigned char cipher[37], recovered[37];
  ok = PltEncryptMessage(ctx, ALGORITHM_AES_GCM, 0, key, 16, iv8, 8, tag, 16, message, 37, cipher, &outlen);
  int recovered_len = 0;
  PPLT_CRYPTO_CONTEXT dctx = PltCreateCryptoContext(1);
  int dec = PltDecryptMessage(dctx, ALGORITHM_AES_GCM, 0, 0, 1, key, 16, iv8, 8, tag, 16, cipher, 37, recovered, &recovered_len);
  printf("roundtrip enc=%d dec=%d len=%d\n", ok, dec, recovered_len);
  check("roundtrip", recovered, message, 37);

  /* tampered tag must fail */
  tag[0] ^= 1;
  dec = PltDecryptMessage(dctx, ALGORITHM_AES_GCM, 0, 0, 2, key, 16, iv8, 8, tag, 16, cipher, 37, recovered, &recovered_len);
  printf("tampered tag dec=%d (want 0)\n", dec);
  if (dec) failures++;

  printf(failures == 0 ? "ALL OK\n" : "FAILURES\n");
  PltDestroyCryptoContext(ctx);
  PltDestroyCryptoContext(dctx);
  return failures == 0 ? 0 : 1;
}
