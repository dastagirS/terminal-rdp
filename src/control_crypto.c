#include "control_crypto.h"

#include <string.h>

enum {
  kKeyBytes = 16,
  kKeyHexLength = 32,
  kTagBytes = 16,
  kHeaderBytes = 4,
  kJumboHeaderBytes = 6,
  kSequenceBytes = 4,
  kLegacyIvBytes = 16,
  kGcmIvBytes = 12,
  kEncryptedType = 0x0001,
  kJumboEncryptedType = 0x0002,
  kClientControlMark = 'C',
};

static int hex_value(char digit)
{
  if (digit >= '0' && digit <= '9') {
    return digit - '0';
  }
  if (digit >= 'a' && digit <= 'f') {
    return digit - 'a' + 10;
  }
  if (digit >= 'A' && digit <= 'F') {
    return digit - 'A' + 10;
  }
  return -1;
}

bool control_crypto_parse_key(const char *rikey_hex, unsigned char key[16])
{
  if (rikey_hex == NULL || strlen(rikey_hex) != kKeyHexLength) {
    return false;
  }
  for (size_t index = 0; index < kKeyBytes; index++) {
    int high = hex_value(rikey_hex[index * 2]);
    int low = hex_value(rikey_hex[index * 2 + 1]);
    if (high < 0 || low < 0) {
      return false;
    }
    key[index] = (unsigned char)((high << 4) | low);
  }
  return true;
}

#ifdef __linux__

#include <openssl/evp.h>

static unsigned int read_u16_le(const uint8_t *source)
{
  return (unsigned int)source[0] | ((unsigned int)source[1] << 8);
}

static unsigned int read_u32_le(const uint8_t *source)
{
  return (unsigned int)source[0] | ((unsigned int)source[1] << 8) | ((unsigned int)source[2] << 16) |
         ((unsigned int)source[3] << 24);
}


static bool decrypt_gcm(const unsigned char key[16], const unsigned char *iv, size_t iv_size,
                        const uint8_t *cipher, size_t cipher_size, const uint8_t *tag,
                        uint8_t *plain, size_t capacity, size_t *written)
{
  if (cipher_size > capacity) {
    return false;
  }
  EVP_CIPHER_CTX *context = EVP_CIPHER_CTX_new();
  if (context == NULL) {
    return false;
  }
  bool ok = false;
  int length = 0;
  int extra = 0;
  if (EVP_DecryptInit_ex(context, EVP_aes_128_gcm(), NULL, NULL, NULL) == 1 &&
      EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_GCM_SET_IVLEN, (int)iv_size, NULL) == 1 &&
      EVP_DecryptInit_ex(context, NULL, NULL, key, iv) == 1 &&
      EVP_DecryptUpdate(context, plain, &length, cipher, (int)cipher_size) == 1 &&
      EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_GCM_SET_TAG, kTagBytes, (void *)tag) == 1 &&
      EVP_DecryptFinal_ex(context, plain + length, &extra) == 1) {
    *written = (size_t)(length + extra);
    ok = true;
  }
  EVP_CIPHER_CTX_free(context);
  return ok;
}

size_t control_crypto_decrypt(const char *rikey_hex, const uint8_t *packet, size_t size,
                              uint8_t *plain, size_t capacity)
{
  unsigned char key[kKeyBytes];
  if (!control_crypto_parse_key(rikey_hex, key)) {
    return 0;
  }
  if (packet == NULL || plain == NULL || size < kHeaderBytes + kSequenceBytes + kTagBytes) {
    return 0;
  }

  unsigned int type = read_u16_le(packet);
  size_t header = 0;
  size_t declared = 0;
  if (type == kEncryptedType) {
    header = kHeaderBytes;
    declared = read_u16_le(packet + 2);
  } else if (type == kJumboEncryptedType) {
    header = kJumboHeaderBytes;
    if (size < header + kSequenceBytes + kTagBytes) {
      return 0;
    }
    declared = read_u32_le(packet + 2);
  } else {
    return 0;
  }

  if (declared < kSequenceBytes + kTagBytes || header + declared > size) {
    return 0;
  }

  unsigned int sequence = read_u32_le(packet + header);
  const uint8_t *tag = packet + header + kSequenceBytes;
  const uint8_t *body = tag + kTagBytes;
  size_t cipher_size = declared - kSequenceBytes - kTagBytes;

  unsigned char legacy_iv[kLegacyIvBytes];
  memset(legacy_iv, 0, sizeof legacy_iv);
  legacy_iv[0] = (unsigned char)(sequence & 0xFF);
  size_t written = 0;
  if (decrypt_gcm(key, legacy_iv, kLegacyIvBytes, body, cipher_size, tag, plain, capacity,
                  &written)) {
    return written;
  }

  unsigned char gcm_iv[kGcmIvBytes];
  memset(gcm_iv, 0, sizeof gcm_iv);
  gcm_iv[0] = (unsigned char)(sequence & 0xFF);
  gcm_iv[1] = (unsigned char)((sequence >> 8) & 0xFF);
  gcm_iv[2] = (unsigned char)((sequence >> 16) & 0xFF);
  gcm_iv[3] = (unsigned char)((sequence >> 24) & 0xFF);
  gcm_iv[10] = kClientControlMark;
  gcm_iv[11] = kClientControlMark;
  if (decrypt_gcm(key, gcm_iv, kGcmIvBytes, body, cipher_size, tag, plain, capacity, &written)) {
    return written;
  }
  return 0;
}

#else

size_t control_crypto_decrypt(const char *rikey_hex, const uint8_t *packet, size_t size,
                              uint8_t *plain, size_t capacity)
{
  (void)rikey_hex;
  (void)packet;
  (void)size;
  (void)plain;
  (void)capacity;
  return 0;
}

#endif
