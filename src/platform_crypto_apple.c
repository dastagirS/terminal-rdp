// moonlight-common-c's crypto interface, implemented on macOS system libraries.
//
// Upstream (vendor/moonlight-common-c/src/PlatformCrypto.c) requires either
// OpenSSL or MbedTLS. Neither is part of macOS, so this file provides the same
// Plt* symbols using CommonCrypto for AES blocks plus a small AES-GCM layer on
// top. CommonCrypto's own GCM entry points are SPI and return kCCUnimplemented,
// so the authenticated mode is built here from primitive AES blocks.
//
// Upstream's PLT_CRYPTO_CONTEXT carries an EVP_CIPHER_CTX pointer that only the
// upstream implementation ever dereferences. It is reused here as an opaque
// handle for our own cipher state, so no vendored header has to change.

#include <CommonCrypto/CommonCryptor.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "PlatformCrypto.h"

#define AES_BLOCK_SIZE 16
#define GCM_IV_LENGTH_STANDARD 12
#define GCM_TAG_MAX 16
#define CTR_BLOCKS_PER_BATCH 64

typedef struct {
  CCCryptorRef stream;  // AES-CBC streaming state; NULL until first use
  size_t buffered;      // bytes held inside the CBC cryptor, not yet emitted
} AppleCipher;

static uint32_t load_be32(const unsigned char *bytes)
{
  return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) |
         (uint32_t)bytes[3];
}

static void store_be32(unsigned char *bytes, uint32_t value)
{
  bytes[0] = (unsigned char)(value >> 24);
  bytes[1] = (unsigned char)(value >> 16);
  bytes[2] = (unsigned char)(value >> 8);
  bytes[3] = (unsigned char)value;
}

static void store_be64(unsigned char *bytes, uint64_t value)
{
  for (int index = 0; index < 8; index++) {
    bytes[index] = (unsigned char)(value >> (56 - index * 8));
  }
}

// Encrypts whole AES blocks in ECB mode, which is the primitive GCM needs: the
// caller never exposes ECB output as ciphertext, only as keystream or H.
static bool aes_ecb_encrypt(const unsigned char *key, int key_length, const unsigned char *input,
                            size_t length, unsigned char *output)
{
  if (length % AES_BLOCK_SIZE != 0) {
    return false;
  }
  CCCryptorRef cryptor = NULL;
  if (CCCryptorCreate(kCCEncrypt, kCCAlgorithmAES, kCCOptionECBMode, key, (size_t)key_length, NULL,
                      &cryptor) != kCCSuccess) {
    return false;
  }
  size_t written = 0;
  bool ok = CCCryptorUpdate(cryptor, input, length, output, length, &written) == kCCSuccess &&
            written == length;
  CCCryptorRelease(cryptor);
  return ok;
}

// x = x * y in GF(2^128) with GCM's bit ordering. Constant work per call; input
// sizes here are single small control messages, not bulk data.
static void ghash_multiply(unsigned char x[AES_BLOCK_SIZE], const unsigned char y[AES_BLOCK_SIZE])
{
  unsigned char product[AES_BLOCK_SIZE] = {0};
  unsigned char shifted[AES_BLOCK_SIZE];
  memcpy(shifted, y, AES_BLOCK_SIZE);

  for (int bit = 0; bit < 128; bit++) {
    if ((x[bit >> 3] & (0x80 >> (bit & 7))) != 0) {
      for (int index = 0; index < AES_BLOCK_SIZE; index++) {
        product[index] ^= shifted[index];
      }
    }
    bool low_bit = (shifted[AES_BLOCK_SIZE - 1] & 1) != 0;
    for (int index = AES_BLOCK_SIZE - 1; index > 0; index--) {
      shifted[index] = (unsigned char)((shifted[index] >> 1) | (shifted[index - 1] << 7));
    }
    shifted[0] >>= 1;
    if (low_bit) {
      shifted[0] ^= 0xE1;
    }
  }
  memcpy(x, product, AES_BLOCK_SIZE);
}

static void ghash_update(unsigned char y[AES_BLOCK_SIZE], const unsigned char h[AES_BLOCK_SIZE],
                         const unsigned char *data, size_t length)
{
  unsigned char block[AES_BLOCK_SIZE];
  while (length >= AES_BLOCK_SIZE) {
    for (int index = 0; index < AES_BLOCK_SIZE; index++) {
      y[index] ^= data[index];
    }
    ghash_multiply(y, h);
    data += AES_BLOCK_SIZE;
    length -= AES_BLOCK_SIZE;
  }
  if (length > 0) {
    memset(block, 0, sizeof(block));
    memcpy(block, data, length);
    for (int index = 0; index < AES_BLOCK_SIZE; index++) {
      y[index] ^= block[index];
    }
    ghash_multiply(y, h);
  }
}

static bool gcm_hash_key(const unsigned char *key, int key_length, unsigned char h[AES_BLOCK_SIZE])
{
  const unsigned char zeros[AES_BLOCK_SIZE] = {0};
  return aes_ecb_encrypt(key, key_length, zeros, AES_BLOCK_SIZE, h);
}

static bool gcm_initial_counter(const unsigned char *iv, int iv_length,
                                const unsigned char h[AES_BLOCK_SIZE],
                                unsigned char j0[AES_BLOCK_SIZE])
{
  if (iv_length == GCM_IV_LENGTH_STANDARD) {
    memcpy(j0, iv, GCM_IV_LENGTH_STANDARD);
    j0[12] = 0;
    j0[13] = 0;
    j0[14] = 0;
    j0[15] = 1;
    return true;
  }
  if (iv_length <= 0) {
    return false;
  }

  // General case: J0 = GHASH(H, IV || zero padding || len(IV) in bits). The
  // padding is implicit because ghash_update zero-fills its final partial block.
  memset(j0, 0, AES_BLOCK_SIZE);
  ghash_update(j0, h, iv, (size_t)iv_length);
  unsigned char lengths[AES_BLOCK_SIZE] = {0};
  store_be64(lengths + 8, (uint64_t)iv_length * 8);
  for (int index = 0; index < AES_BLOCK_SIZE; index++) {
    j0[index] ^= lengths[index];
  }
  ghash_multiply(j0, h);
  return true;
}

// XORs data with the GCM keystream, starting one counter block past J0. In place
// is allowed because the keystream is produced into a separate buffer.
static bool gcm_apply_keystream(const unsigned char *key, int key_length,
                                const unsigned char j0[AES_BLOCK_SIZE], unsigned char *data,
                                size_t length)
{
  unsigned char counter[AES_BLOCK_SIZE];
  memcpy(counter, j0, AES_BLOCK_SIZE);
  uint32_t value = load_be32(counter + 12);

  unsigned char counters[AES_BLOCK_SIZE * CTR_BLOCKS_PER_BATCH];
  unsigned char keystream[AES_BLOCK_SIZE * CTR_BLOCKS_PER_BATCH];

  size_t done = 0;
  while (done < length) {
    size_t remaining_blocks = (length - done + AES_BLOCK_SIZE - 1) / AES_BLOCK_SIZE;
    size_t blocks = remaining_blocks < CTR_BLOCKS_PER_BATCH ? remaining_blocks : CTR_BLOCKS_PER_BATCH;
    for (size_t block = 0; block < blocks; block++) {
      value++;
      store_be32(counter + 12, value);
      memcpy(counters + block * AES_BLOCK_SIZE, counter, AES_BLOCK_SIZE);
    }
    if (!aes_ecb_encrypt(key, key_length, counters, blocks * AES_BLOCK_SIZE, keystream)) {
      return false;
    }
    size_t batch = blocks * AES_BLOCK_SIZE;
    if (batch > length - done) {
      batch = length - done;
    }
    for (size_t index = 0; index < batch; index++) {
      data[done + index] ^= keystream[index];
    }
    done += batch;
  }
  return true;
}

// Writes the full 16-byte tag for ciphertext. Verification is a separate step so
// encryption cannot silently depend on the caller's output buffer contents.
static bool gcm_tag_bytes(const unsigned char *key, int key_length,
                          const unsigned char j0[AES_BLOCK_SIZE],
                          const unsigned char h[AES_BLOCK_SIZE], const unsigned char *ciphertext,
                          size_t length, unsigned char tag[GCM_TAG_MAX])
{
  unsigned char y[AES_BLOCK_SIZE] = {0};
  ghash_update(y, h, ciphertext, length);

  unsigned char lengths[AES_BLOCK_SIZE] = {0};
  store_be64(lengths + 8, (uint64_t)length * 8);
  for (int index = 0; index < AES_BLOCK_SIZE; index++) {
    y[index] ^= lengths[index];
  }
  ghash_multiply(y, h);

  unsigned char mask[AES_BLOCK_SIZE];
  if (!aes_ecb_encrypt(key, key_length, j0, AES_BLOCK_SIZE, mask)) {
    return false;
  }
  for (int index = 0; index < AES_BLOCK_SIZE; index++) {
    tag[index] = (unsigned char)(y[index] ^ mask[index]);
  }
  return true;
}

// Constant-time comparison: a timing-variable tag check would leak forgery
// attempts to anyone who can inject control packets.
static bool gcm_tag_matches(const unsigned char computed[GCM_TAG_MAX],
                            const unsigned char *tag, size_t tag_length)
{
  unsigned char difference = 0;
  for (size_t index = 0; index < tag_length; index++) {
    difference |= (unsigned char)(computed[index] ^ tag[index]);
  }
  return difference == 0;
}

PPLT_CRYPTO_CONTEXT PltCreateCryptoContext(unsigned char replay_window_count)
{
  size_t size = sizeof(PLT_CRYPTO_CONTEXT) + (size_t)replay_window_count * sizeof(REPLAY_WINDOW);
  PPLT_CRYPTO_CONTEXT ctx = calloc(1, size);
  if (ctx == NULL) {
    return NULL;
  }
  AppleCipher *cipher = calloc(1, sizeof(*cipher));
  if (cipher == NULL) {
    free(ctx);
    return NULL;
  }
  ctx->replayWindowCount = replay_window_count;
  ctx->ctx = (EVP_CIPHER_CTX *)(void *)cipher;
  return ctx;
}

void PltDestroyCryptoContext(PPLT_CRYPTO_CONTEXT ctx)
{
  if (ctx == NULL) {
    return;
  }
  AppleCipher *cipher = (AppleCipher *)(void *)ctx->ctx;
  if (cipher != NULL) {
    if (cipher->stream != NULL) {
      CCCryptorRelease(cipher->stream);
    }
    free(cipher);
  }
  free(ctx);
}

static bool cbc_stream(PPLT_CRYPTO_CONTEXT ctx, bool encrypting, int flags, unsigned char *key,
                       int key_length, unsigned char *iv, unsigned char *input, int input_length,
                       unsigned char *output, int *output_length)
{
  AppleCipher *cipher = (AppleCipher *)(void *)ctx->ctx;
  if (key_length != AES_BLOCK_SIZE) {
    return false;
  }

  if (cipher->stream == NULL) {
    CCOperation operation = encrypting ? kCCEncrypt : kCCDecrypt;
    if (CCCryptorCreate(operation, kCCAlgorithmAES, 0, key, (size_t)key_length, iv, &cipher->stream) !=
        kCCSuccess) {
      return false;
    }
    cipher->buffered = 0;
  } else if (flags & CIPHER_FLAG_RESET_IV) {
    if (CCCryptorReset(cipher->stream, iv) != kCCSuccess) {
      return false;
    }
    cipher->buffered = 0;
  }

  size_t capacity = (size_t)ROUND_TO_PKCS7_PADDED_LEN(input_length);
  size_t written = 0;
  if (CCCryptorUpdate(cipher->stream, input, (size_t)input_length, output, capacity, &written) !=
      kCCSuccess) {
    return false;
  }
  cipher->buffered = (cipher->buffered + (size_t)input_length) % AES_BLOCK_SIZE;

  // The cryptor runs without padding to match upstream's OpenSSL usage: callers
  // either pre-pad (CIPHER_FLAG_PAD_TO_BLOCK_SIZE) or ask us to finish the block
  // (CIPHER_FLAG_FINISH) with PKCS7 padding.
  if (flags & CIPHER_FLAG_FINISH) {
    if (encrypting) {
      unsigned char padding[AES_BLOCK_SIZE];
      size_t padding_length = AES_BLOCK_SIZE - cipher->buffered;
      memset(padding, (int)padding_length, padding_length);
      size_t padding_written = 0;
      if (CCCryptorUpdate(cipher->stream, padding, padding_length, output + written,
                          capacity - written, &padding_written) != kCCSuccess) {
        return false;
      }
      written += padding_written;
    } else if (written > 0) {
      size_t padding_length = output[written - 1];
      if (padding_length == 0 || padding_length > AES_BLOCK_SIZE || padding_length > written) {
        return false;
      }
      for (size_t index = 0; index < padding_length; index++) {
        if (output[written - 1 - index] != padding_length) {
          return false;
        }
      }
      written -= padding_length;
    }
    cipher->buffered = 0;
  }

  *output_length = (int)written;
  return true;
}

bool PltEncryptMessage(PPLT_CRYPTO_CONTEXT ctx, int algorithm, int flags, unsigned char *key,
                       int key_length, unsigned char *iv, int iv_length, unsigned char *tag,
                       int tag_length, unsigned char *input, int input_length,
                       unsigned char *output, int *output_length)
{
  if (key_length != AES_BLOCK_SIZE) {
    return false;
  }

  if (algorithm == ALGORITHM_AES_GCM) {
    if (tag == NULL || tag_length <= 0 || tag_length > GCM_TAG_MAX) {
      return false;
    }
    unsigned char h[AES_BLOCK_SIZE];
    unsigned char j0[AES_BLOCK_SIZE];
    if (!gcm_hash_key(key, key_length, h) || !gcm_initial_counter(iv, iv_length, h, j0)) {
      return false;
    }
    memcpy(output, input, (size_t)input_length);
    if (!gcm_apply_keystream(key, key_length, j0, output, (size_t)input_length)) {
      return false;
    }
    unsigned char computed[GCM_TAG_MAX];
    if (!gcm_tag_bytes(key, key_length, j0, h, output, (size_t)input_length, computed)) {
      return false;
    }
    memcpy(tag, computed, (size_t)tag_length);
    *output_length = input_length;
    return true;
  }

  if (algorithm == ALGORITHM_AES_CBC) {
    if (tag != NULL || tag_length != 0) {
      return false;
    }
    return cbc_stream(ctx, true, flags, key, key_length, iv, input, input_length, output,
                      output_length);
  }

  return false;
}

static bool is_replayed(PPLT_CRYPTO_CONTEXT ctx, int algorithm, int flags,
                        unsigned char replay_window_index, unsigned int sequence_number)
{
  if (algorithm == ALGORITHM_AES_CBC || (flags & CIPHER_FLAG_NO_REPLAY_CHECK)) {
    return false;
  }
  if (replay_window_index >= ctx->replayWindowCount) {
    return true;
  }

  PREPLAY_WINDOW window = &ctx->replayWindows[replay_window_index];
  if (!window->decryptedAuthedMessage) {
    return false;
  }

  uint32_t difference = sequence_number - window->lastDecryptedAuthedSeqNum;
  if (difference > 0 && difference < 0x80000000U) {
    return false;
  }
  if (difference == 0) {
    return true;
  }

  uint32_t offset = window->lastDecryptedAuthedSeqNum - sequence_number;
  if (offset >= REPLAY_WINDOW_SIZE) {
    return true;
  }
  return (window->replayWindow[offset / 64] & ((uint64_t)1 << (offset % 64))) != 0;
}

static void shift_replay_window(PREPLAY_WINDOW window, uint32_t shift)
{
  if (shift >= REPLAY_WINDOW_SIZE) {
    memset(window->replayWindow, 0, sizeof(window->replayWindow));
    window->replayWindow[0] = 1;
    return;
  }

  unsigned int word_shift = shift / 64;
  unsigned int bit_shift = shift % 64;
  for (int index = REPLAY_WINDOW_WORDS - 1; index >= 0; index--) {
    uint64_t value = 0;
    if ((unsigned int)index >= word_shift) {
      value = window->replayWindow[index - word_shift] << bit_shift;
      if (bit_shift > 0 && (unsigned int)index > word_shift) {
        value |= window->replayWindow[index - word_shift - 1] >> (64 - bit_shift);
      }
    }
    window->replayWindow[index] = value;
  }
  window->replayWindow[0] |= 1;
}

static void record_decryption(PPLT_CRYPTO_CONTEXT ctx, int flags, unsigned char replay_window_index,
                              unsigned int sequence_number)
{
  if ((flags & CIPHER_FLAG_NO_REPLAY_CHECK) != 0) {
    return;
  }
  if (replay_window_index >= ctx->replayWindowCount) {
    return;
  }

  PREPLAY_WINDOW window = &ctx->replayWindows[replay_window_index];
  if (!window->decryptedAuthedMessage) {
    window->decryptedAuthedMessage = true;
    window->lastDecryptedAuthedSeqNum = sequence_number;
    memset(window->replayWindow, 0, sizeof(window->replayWindow));
    window->replayWindow[0] = 1;
    return;
  }

  uint32_t difference = sequence_number - window->lastDecryptedAuthedSeqNum;
  if (difference > 0 && difference < 0x80000000U) {
    shift_replay_window(window, difference);
    window->lastDecryptedAuthedSeqNum = sequence_number;
  } else if (difference >= 0x80000000U) {
    uint32_t offset = window->lastDecryptedAuthedSeqNum - sequence_number;
    if (offset < REPLAY_WINDOW_SIZE) {
      window->replayWindow[offset / 64] |= ((uint64_t)1 << (offset % 64));
    }
  }
}

bool PltDecryptMessage(PPLT_CRYPTO_CONTEXT ctx, int algorithm, int flags,
                       unsigned char replay_window_index, unsigned int sequence_number,
                       unsigned char *key, int key_length, unsigned char *iv, int iv_length,
                       unsigned char *tag, int tag_length, unsigned char *input, int input_length,
                       unsigned char *output, int *output_length)
{
  if (key_length != AES_BLOCK_SIZE) {
    return false;
  }
  if (is_replayed(ctx, algorithm, flags, replay_window_index, sequence_number)) {
    return false;
  }

  if (algorithm == ALGORITHM_AES_GCM) {
    if (tag == NULL || tag_length <= 0 || tag_length > GCM_TAG_MAX) {
      return false;
    }
    unsigned char h[AES_BLOCK_SIZE];
    unsigned char j0[AES_BLOCK_SIZE];
    if (!gcm_hash_key(key, key_length, h) || !gcm_initial_counter(iv, iv_length, h, j0)) {
      return false;
    }
    // Authenticate the ciphertext before releasing any plaintext.
    unsigned char computed[GCM_TAG_MAX];
    if (!gcm_tag_bytes(key, key_length, j0, h, input, (size_t)input_length, computed) ||
        !gcm_tag_matches(computed, tag, (size_t)tag_length)) {
      return false;
    }
    memcpy(output, input, (size_t)input_length);
    if (!gcm_apply_keystream(key, key_length, j0, output, (size_t)input_length)) {
      return false;
    }
    *output_length = input_length;
  } else if (algorithm == ALGORITHM_AES_CBC) {
    if (!cbc_stream(ctx, false, flags, key, key_length, iv, input, input_length, output,
                    output_length)) {
      return false;
    }
  } else {
    return false;
  }

  record_decryption(ctx, flags, replay_window_index, sequence_number);
  return true;
}

void PltGenerateRandomData(unsigned char *data, int length)
{
  arc4random_buf(data, (size_t)length);
}
