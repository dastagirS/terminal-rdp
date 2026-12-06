#include "encoder_internal.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"
#include "nvEncodeAPI.h"

enum {
  kNvencBufferMax = 3,
  kNvencBitstreamMax = 2 * 1024 * 1024,
  kNvencErrorMax = 512,
  kNvencSlicesPerFrame = 4,
  kNvencBytesPerPixelNv12Numerator = 3,
  kNvencBytesPerPixelNv12Denominator = 2,
  kNvencKeyframeIntervalSeconds = 2,
};

typedef int cuda_device_t;
typedef uint64_t cuda_device_pointer_t;

typedef struct {
  int32_t (*initialize)(uint32_t flags);
  int32_t (*device_get)(cuda_device_t *device, int ordinal);
  int32_t (*context_create)(void **context, uint32_t flags, cuda_device_t device);
  int32_t (*context_destroy)(void *context);
  int32_t (*context_set_current)(void *context);
  int32_t (*memory_allocate)(cuda_device_pointer_t *pointer, size_t bytes);
  int32_t (*memory_free)(cuda_device_pointer_t pointer);
  int32_t (*memory_copy_to_device)(cuda_device_pointer_t destination, const void *source,
                                   size_t bytes);
} cuda_api_t;

typedef struct {
  uint32_t major;
  uint32_t minor;
} nvenc_api_version_t;

static const nvenc_api_version_t kApiVersions[] = {
    {13, 1}, {13, 0}, {12, 2}, {12, 1}, {12, 0}, {11, 1}, {11, 0},
};

enum { kStructVersionSafetyBit = 0x80000000u, kApiVersionMinorShift = 24 };

typedef struct {
  void *cuda_library;
  void *encode_library;
  cuda_api_t cuda;
  NV_ENCODE_API_FUNCTION_LIST *api;
  void *session;
  nvenc_api_version_t driver_version;
  bool driver_version_known;
  NV_ENC_TUNING_INFO tuning;
  void *cuda_context;
  cuda_device_pointer_t device_memory[kNvencBufferMax];
  NV_ENC_REGISTERED_PTR registered[kNvencBufferMax];
  NV_ENC_OUTPUT_PTR bitstream;
  nvenc_api_version_t version;
  void *staging;
  size_t frame_bytes;
  uint8_t *output;
  size_t output_capacity;
  uint32_t buffer_index;
  uint32_t width;
  uint32_t height;
  uint32_t fps;
  bool want_keyframe;
  encoder_config_t config;
} nvenc_state_t;

static uint32_t api_version_of(const nvenc_api_version_t *version) {
  return version->major | (version->minor << kApiVersionMinorShift);
}

static uint32_t struct_version(const nvenc_api_version_t *version, uint32_t structure,
                               bool needs_safety_bit) {
  uint32_t value = api_version_of(version) | (structure << 16) | (0x7u << 28);
  return needs_safety_bit ? (value | kStructVersionSafetyBit) : value;
}

static const char *status_text(NVENCSTATUS status) {
  switch (status) {
    case NV_ENC_SUCCESS: return "success";
    case NV_ENC_ERR_NO_ENCODE_DEVICE: return "no encode device";
    case NV_ENC_ERR_UNSUPPORTED_DEVICE: return "unsupported device";
    case NV_ENC_ERR_INVALID_ENCODERDEVICE: return "invalid encoder device";
    case NV_ENC_ERR_INVALID_DEVICE: return "invalid device";
    case NV_ENC_ERR_DEVICE_NOT_EXIST: return "device not present";
    case NV_ENC_ERR_INVALID_PTR: return "invalid pointer";
    case NV_ENC_ERR_INVALID_EVENT: return "invalid event";
    case NV_ENC_ERR_INVALID_PARAM: return "invalid parameter";
    case NV_ENC_ERR_INVALID_CALL: return "invalid call";
    case NV_ENC_ERR_OUT_OF_MEMORY: return "out of memory";
    case NV_ENC_ERR_ENCODER_NOT_INITIALIZED: return "encoder not initialized";
    case NV_ENC_ERR_UNSUPPORTED_PARAM: return "unsupported parameter";
    case NV_ENC_ERR_LOCK_BUSY: return "lock busy";
    case NV_ENC_ERR_NOT_ENOUGH_BUFFER: return "not enough buffer";
    case NV_ENC_ERR_INVALID_VERSION: return "unsupported driver version";
    case NV_ENC_ERR_NEED_MORE_INPUT: return "needs more input";
    case NV_ENC_ERR_GENERIC: return "generic driver error";
    default: return "unknown driver error";
  }
}

static void *resolve(void *library, const char *symbol) {
  return dlsym(library, symbol);
}

static bool load_libraries(nvenc_state_t *state, char *reason, size_t reason_size) {
  state->cuda_library = dlopen("libcuda.so.1", RTLD_NOW);
  if (state->cuda_library == NULL) {
    snprintf(reason, reason_size, "no NVIDIA driver (libcuda.so.1)");
    return false;
  }
  state->encode_library = dlopen("libnvidia-encode.so.1", RTLD_NOW);
  if (state->encode_library == NULL) {
    snprintf(reason, reason_size, "no NVENC library (libnvidia-encode.so.1)");
    return false;
  }
  return true;
}

static bool resolve_cuda(nvenc_state_t *state, char *reason, size_t reason_size) {
  cuda_api_t *cuda = &state->cuda;
  cuda->initialize = resolve(state->cuda_library, "cuInit");
  cuda->device_get = resolve(state->cuda_library, "cuDeviceGet");
  cuda->context_create = resolve(state->cuda_library, "cuCtxCreate_v2");
  cuda->context_destroy = resolve(state->cuda_library, "cuCtxDestroy_v2");
  cuda->context_set_current = resolve(state->cuda_library, "cuCtxSetCurrent");
  cuda->memory_allocate = resolve(state->cuda_library, "cuMemAlloc_v2");
  cuda->memory_free = resolve(state->cuda_library, "cuMemFree_v2");
  cuda->memory_copy_to_device = resolve(state->cuda_library, "cuMemcpyHtoD_v2");
  if (cuda->initialize == NULL || cuda->device_get == NULL || cuda->context_create == NULL ||
      cuda->context_destroy == NULL || cuda->context_set_current == NULL ||
      cuda->memory_allocate == NULL ||
      cuda->memory_free == NULL || cuda->memory_copy_to_device == NULL) {
    snprintf(reason, reason_size, "NVIDIA driver is missing part of the CUDA API");
    return false;
  }
  return true;
}

static void read_driver_version(nvenc_state_t *state) {
  typedef NVENCSTATUS (*max_version_t)(uint32_t *);
  max_version_t query = resolve(state->encode_library, "NvEncodeAPIGetMaxSupportedVersion");
  uint32_t reported = 0;
  if (query == NULL || query(&reported) != NV_ENC_SUCCESS) {
    return;
  }
  state->driver_version.major = reported >> 4;
  state->driver_version.minor = reported & 0xF;
  state->driver_version_known = true;
}

static bool candidate_allowed(const nvenc_state_t *state, const nvenc_api_version_t *candidate) {
  if (!state->driver_version_known) {
    return true;
  }
  if (candidate->major != state->driver_version.major) {
    return candidate->major < state->driver_version.major;
  }
  return candidate->minor <= state->driver_version.minor;
}

static bool create_function_list(nvenc_state_t *state, const nvenc_api_version_t *version) {
  typedef NVENCSTATUS (*create_instance_t)(NV_ENCODE_API_FUNCTION_LIST *);
  create_instance_t create_instance = resolve(state->encode_library, "NvEncodeAPICreateInstance");
  if (create_instance == NULL) {
    return false;
  }
  NV_ENCODE_API_FUNCTION_LIST *api = calloc(1, sizeof *api);
  if (api == NULL) {
    return false;
  }
  api->version = struct_version(version, 2, false);
  if (create_instance(api) != NV_ENC_SUCCESS) {
    free(api);
    return false;
  }
  state->api = api;
  return true;
}

static void nvenc_close(void *opaque);
static void *nvenc_open(encoder_config_t config, char *error, size_t error_size);

static bool nvenc_probe(char *reason, size_t reason_size) {
  encoder_config_t config;
  memset(&config, 0, sizeof config);
  config.width = 1280;
  config.height = 720;
  config.fps = 30;
  config.bitrate_kbps = 8000;

  void *state = nvenc_open(config, reason, reason_size);
  if (state == NULL) {
    return false;
  }
  nvenc_close(state);
  return true;
}

static bool configure_encoder(nvenc_state_t *state, nvenc_api_version_t *version, char *error,
                              size_t error_size) {
  static const NV_ENC_TUNING_INFO kTunings[] = {NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY,
                                                NV_ENC_TUNING_INFO_LOW_LATENCY,
                                                NV_ENC_TUNING_INFO_HIGH_QUALITY};
  NV_ENC_PRESET_CONFIG preset;
  NVENCSTATUS status = NV_ENC_ERR_GENERIC;
  bool preset_found = false;
  for (size_t index = 0; index < sizeof kTunings / sizeof kTunings[0]; index++) {
    memset(&preset, 0, sizeof preset);
    preset.version = struct_version(version, 5, true);
    preset.presetCfg.version = struct_version(version, 9, true);
    if (state->api->nvEncGetEncodePresetConfigEx == NULL) {
      break;
    }
    status = state->api->nvEncGetEncodePresetConfigEx(state->session, NV_ENC_CODEC_H264_GUID,
                                                      NV_ENC_PRESET_P1_GUID, kTunings[index],
                                                      &preset);
    log_info("encoder: preset query with tuning %d answered %s", (int)kTunings[index],
             status_text(status));
    if (status == NV_ENC_SUCCESS) {
      state->tuning = kTunings[index];
      preset_found = true;
      break;
    }
  }

  if (!preset_found && state->api->nvEncGetEncodePresetConfig != NULL) {
    memset(&preset, 0, sizeof preset);
    preset.version = struct_version(version, 5, true);
    preset.presetCfg.version = struct_version(version, 9, true);
    status = state->api->nvEncGetEncodePresetConfig(state->session, NV_ENC_CODEC_H264_GUID,
                                                    NV_ENC_PRESET_P1_GUID, &preset);
    log_info("encoder: plain preset query answered %s", status_text(status));
    preset_found = status == NV_ENC_SUCCESS;
    state->tuning = NV_ENC_TUNING_INFO_HIGH_QUALITY;
  }

  if (!preset_found) {
    snprintf(error, error_size, "NVENC preset query failed: %s", status_text(status));
    return false;
  }

  NV_ENC_CONFIG *config = &preset.presetCfg;
  config->version = struct_version(version, 9, true);
  uint32_t keyframe_interval = state->fps * kNvencKeyframeIntervalSeconds;
  config->profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
  config->gopLength = keyframe_interval;
  config->frameIntervalP = 1;
  config->rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
  config->rcParams.averageBitRate = state->config.bitrate_kbps * 1000u;
  config->rcParams.maxBitRate = state->config.bitrate_kbps * 1000u;
  config->rcParams.vbvBufferSize = config->rcParams.averageBitRate / state->fps;
  config->rcParams.vbvInitialDelay = config->rcParams.vbvBufferSize;
  config->rcParams.zeroReorderDelay = 1;
  config->rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
  config->encodeCodecConfig.h264Config.repeatSPSPPS = 1;
  config->encodeCodecConfig.h264Config.idrPeriod = keyframe_interval;
  config->encodeCodecConfig.h264Config.sliceMode = 3;
  config->encodeCodecConfig.h264Config.sliceModeData = kNvencSlicesPerFrame;

  NV_ENC_INITIALIZE_PARAMS initialize;
  memset(&initialize, 0, sizeof initialize);
  initialize.version = struct_version(version, 7, true);
  initialize.encodeGUID = NV_ENC_CODEC_H264_GUID;
  initialize.presetGUID = NV_ENC_PRESET_P1_GUID;
  initialize.encodeWidth = state->width;
  initialize.encodeHeight = state->height;
  initialize.darWidth = state->width;
  initialize.darHeight = state->height;
  initialize.frameRateNum = state->fps;
  initialize.frameRateDen = 1;
  initialize.enablePTD = 1;
  initialize.tuningInfo = state->tuning;
  initialize.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
  initialize.encodeConfig = config;

  status = state->api->nvEncInitializeEncoder(state->session, &initialize);
  if (status != NV_ENC_SUCCESS) {
    snprintf(error, error_size, "NVENC refused %ux%u@%u: %s", state->width, state->height,
             state->fps, status_text(status));
    return false;
  }
  return true;
}

static bool allocate_buffers(nvenc_state_t *state, char *error, size_t error_size) {
  state->frame_bytes = (size_t)state->width * state->height * kNvencBytesPerPixelNv12Numerator /
                       kNvencBytesPerPixelNv12Denominator;
  state->staging = malloc(state->frame_bytes);
  if (state->staging == NULL) {
    snprintf(error, error_size, "out of memory for the NVENC staging buffer");
    return false;
  }
  state->output_capacity = kNvencBitstreamMax;
  state->output = malloc(state->output_capacity);
  if (state->output == NULL) {
    snprintf(error, error_size, "out of memory for the NVENC bitstream buffer");
    return false;
  }

  for (int index = 0; index < kNvencBufferMax; index++) {
    int32_t result = state->cuda.memory_allocate(&state->device_memory[index], state->frame_bytes);
    if (result != 0) {
      snprintf(error, error_size, "CUDA allocation failed with %d", result);
      return false;
    }

    NV_ENC_REGISTER_RESOURCE resource;
    memset(&resource, 0, sizeof resource);
    resource.version = struct_version(&state->version, 5, false);
    resource.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
    resource.width = state->width;
    resource.height = state->height;
    resource.pitch = state->width;
    resource.resourceToRegister = (void *)(uintptr_t)state->device_memory[index];
    resource.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
    resource.bufferUsage = NV_ENC_INPUT_IMAGE;
    NVENCSTATUS status = state->api->nvEncRegisterResource(state->session, &resource);
    if (status != NV_ENC_SUCCESS) {
      snprintf(error, error_size, "NVENC could not register a CUDA buffer: %s", status_text(status));
      return false;
    }
    state->registered[index] = resource.registeredResource;
  }

  NV_ENC_CREATE_BITSTREAM_BUFFER create;
  memset(&create, 0, sizeof create);
  create.version = struct_version(&state->version, 1, false);
  create.size = kNvencBitstreamMax;
  NVENCSTATUS status = state->api->nvEncCreateBitstreamBuffer(state->session, &create);
  if (status != NV_ENC_SUCCESS) {
    snprintf(error, error_size, "NVENC could not create a bitstream buffer: %s",
             status_text(status));
    return false;
  }
  state->bitstream = create.bitstreamBuffer;
  return true;
}

static void *nvenc_open(encoder_config_t config, char *error, size_t error_size) {
  nvenc_state_t *state = calloc(1, sizeof *state);
  if (state == NULL) {
    snprintf(error, error_size, "out of memory");
    return NULL;
  }
  state->config = config;
  state->width = config.width;
  state->height = config.height;
  state->fps = config.fps == 0 ? 30 : config.fps;

  char reason[kNvencErrorMax];
  reason[0] = '\0';
  if (!load_libraries(state, reason, sizeof reason)) {
    snprintf(error, error_size, "%s", reason);
    nvenc_close(state);
    return NULL;
  }
  if (!resolve_cuda(state, reason, sizeof reason)) {
    snprintf(error, error_size, "%s", reason);
    nvenc_close(state);
    return NULL;
  }

  int32_t result = state->cuda.initialize(0);
  if (result != 0) {
    snprintf(error, error_size, "CUDA failed to start with %d", result);
    nvenc_close(state);
    return NULL;
  }
  cuda_device_t device = 0;
  if (state->cuda.device_get(&device, 0) != 0) {
    snprintf(error, error_size, "no CUDA device");
    nvenc_close(state);
    return NULL;
  }
  if (state->cuda.context_create(&state->cuda_context, 0, device) != 0) {
    snprintf(error, error_size, "cannot create a CUDA context");
    nvenc_close(state);
    return NULL;
  }

  // A driver can accept a too-new API version and only refuse the first real
  // call, so every candidate is proved with a preset query before it is kept.
  read_driver_version(state);
  if (state->driver_version_known) {
    log_info("encoder: driver reports NVENC API %u.%u", state->driver_version.major,
             state->driver_version.minor);
  }

  bool session_open = false;
  char last_reason[kNvencErrorMax];
  last_reason[0] = '\0';
  for (size_t index = 0; index < sizeof kApiVersions / sizeof kApiVersions[0]; index++) {
    nvenc_api_version_t candidate = kApiVersions[index];
    if (!candidate_allowed(state, &candidate)) {
      continue;
    }
    if (!create_function_list(state, &candidate)) {
      log_info("encoder: nvenc %u.%u was refused before a session opened", candidate.major,
               candidate.minor);
      continue;
    }

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS session;
    memset(&session, 0, sizeof session);
    session.version = struct_version(&candidate, 1, false);
    session.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    session.device = state->cuda_context;
    session.apiVersion = api_version_of(&candidate);
    NVENCSTATUS status = state->api->nvEncOpenEncodeSessionEx(&session, &state->session);
    if (status != NV_ENC_SUCCESS) {
      snprintf(last_reason, sizeof last_reason, "API %u.%u refused the session: %s", candidate.major,
               candidate.minor, status_text(status));
      log_info("encoder: nvenc %u.%u refused the session: %s", candidate.major, candidate.minor,
               status_text(status));
      state->session = NULL;
      free(state->api);
      state->api = NULL;
      continue;
    }

    if (!configure_encoder(state, &candidate, last_reason, sizeof last_reason)) {
      log_info("encoder: nvenc %u.%u refused the configuration: %s", candidate.major,
               candidate.minor, last_reason);
      state->api->nvEncDestroyEncoder(state->session);
      state->session = NULL;
      free(state->api);
      state->api = NULL;
      continue;
    }

    state->version = candidate;
    session_open = true;
    break;
  }

  if (!session_open) {
    snprintf(error, error_size,
             "no NVENC API version this driver accepts opened an encoder (last: %s)",
             last_reason[0] != '\0' ? last_reason : "no candidate was offered");
    nvenc_close(state);
    return NULL;
  }

  if (!allocate_buffers(state, error, error_size)) {
    nvenc_close(state);
    return NULL;
  }
  state->want_keyframe = true;
  state->tuning = NV_ENC_TUNING_INFO_HIGH_QUALITY;
  log_info("encoder: nvenc via driver API %u.%u, %ux%u@%u, %u kbps", state->version.major,
           state->version.minor, state->width, state->height, state->fps, config.bitrate_kbps);
  return state;
}

static bool nvenc_encode(void *opaque, const uint8_t *bgra, size_t bgra_stride,
                         const uint8_t **data, size_t *size, bool *keyframe) {
  nvenc_state_t *state = opaque;
  *data = NULL;
  *size = 0;
  *keyframe = false;

  int32_t result = state->cuda.context_set_current(state->cuda_context);
  if (result != 0) {
    log_warn("encoder: CUDA refused the context on this thread with %d", result);
    return false;
  }
  encoder_bgra_to_nv12(bgra, bgra_stride, state->staging, state->width, state->height);

  uint32_t slot = state->buffer_index % kNvencBufferMax;
  state->buffer_index++;
  result =
      state->cuda.memory_copy_to_device(state->device_memory[slot], state->staging, state->frame_bytes);
  if (result != 0) {
    log_warn("encoder: CUDA upload failed with %d", result);
    return false;
  }

  NV_ENC_MAP_INPUT_RESOURCE map;
  memset(&map, 0, sizeof map);
  map.version = struct_version(&state->version, 4, false);
  map.registeredResource = state->registered[slot];
  NVENCSTATUS status = state->api->nvEncMapInputResource(state->session, &map);
  if (status != NV_ENC_SUCCESS) {
    log_warn("encoder: NVENC could not map the frame: %s", status_text(status));
    return false;
  }

  NV_ENC_PIC_PARAMS picture;
  memset(&picture, 0, sizeof picture);
  picture.version = struct_version(&state->version, 7, true);
  picture.inputWidth = state->width;
  picture.inputHeight = state->height;
  picture.inputPitch = state->width;
  picture.inputBuffer = map.mappedResource;
  picture.outputBitstream = state->bitstream;
  picture.bufferFmt = NV_ENC_BUFFER_FORMAT_NV12;
  picture.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
  if (state->want_keyframe) {
    picture.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR;
    state->want_keyframe = false;
  }

  bool encoded = true;
  status = state->api->nvEncEncodePicture(state->session, &picture);
  if (status == NV_ENC_ERR_NEED_MORE_INPUT) {
    encoded = false;
  } else if (status != NV_ENC_SUCCESS) {
    log_warn("encoder: NVENC encode failed: %s", status_text(status));
    encoded = false;
  }
  state->api->nvEncUnmapInputResource(state->session, map.mappedResource);
  if (!encoded) {
    return false;
  }

  NV_ENC_LOCK_BITSTREAM lock;
  memset(&lock, 0, sizeof lock);
  lock.version = struct_version(&state->version, 2, true);
  lock.outputBitstream = state->bitstream;
  status = state->api->nvEncLockBitstream(state->session, &lock);
  if (status != NV_ENC_SUCCESS) {
    log_warn("encoder: NVENC could not lock the bitstream: %s", status_text(status));
    return false;
  }

  bool copied = false;
  if (lock.bitstreamSizeInBytes > 0 && lock.bitstreamSizeInBytes <= state->output_capacity) {
    memcpy(state->output, lock.bitstreamBufferPtr, lock.bitstreamSizeInBytes);
    *data = state->output;
    *size = lock.bitstreamSizeInBytes;
    *keyframe = lock.pictureType == NV_ENC_PIC_TYPE_IDR || lock.pictureType == NV_ENC_PIC_TYPE_I;
    copied = true;
  }
  status = state->api->nvEncUnlockBitstream(state->session, state->bitstream);
  if (status != NV_ENC_SUCCESS) {
    log_warn("encoder: NVENC could not unlock the bitstream: %s", status_text(status));
    return false;
  }
  return copied;
}

static void nvenc_close(void *opaque) {
  nvenc_state_t *state = opaque;
  if (state == NULL) {
    return;
  }
  if (state->session != NULL && state->api != NULL) {
    for (int index = 0; index < kNvencBufferMax; index++) {
      if (state->registered[index] != NULL) {
        state->api->nvEncUnregisterResource(state->session, state->registered[index]);
      }
    }
    if (state->bitstream != NULL) {
      state->api->nvEncDestroyBitstreamBuffer(state->session, state->bitstream);
    }
    state->api->nvEncDestroyEncoder(state->session);
  }
  if (state->cuda_context != NULL) {
    state->cuda.context_destroy(state->cuda_context);
  }
  for (int index = 0; index < kNvencBufferMax; index++) {
    if (state->device_memory[index] != 0) {
      state->cuda.memory_free(state->device_memory[index]);
    }
  }
  free(state->output);
  free(state->staging);
  free(state->api);
  if (state->encode_library != NULL) {
    dlclose(state->encode_library);
  }
  if (state->cuda_library != NULL) {
    dlclose(state->cuda_library);
  }
  free(state);
}

const encoder_backend_t encoder_backend_nvenc = {
    .name = "nvenc",
    .probe = nvenc_probe,
    .open = nvenc_open,
    .encode = nvenc_encode,
    .close = nvenc_close,
};
