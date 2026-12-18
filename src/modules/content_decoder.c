#include <compat.h> // IWYU pragma: keep

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>
#include <brotli/decode.h>

#include "modules/content_decoder.h"
#include "streams/brotli.h"

typedef enum {
  DECODE_MORE,
  DECODE_END,
  DECODE_BAD,
} decode_result_t;

struct ant_content_decoder {
  z_stream zlib;
  BrotliDecoderState *brotli;

  uint8_t *pending;
  size_t pending_len;
  size_t pending_head;
  size_t pending_cap;

  ant_content_decoder_step_t settled;
  bool saw_input;
  bool ended;
};

static bool ContentDecoder_EncodingIs(const char *encoding, const char *name) {
  return encoding && strcasecmp(encoding, name) == 0;
}

ant_content_encoding_t Ant_ContentDecoder_EncodingOf(const char *content_encoding) {
  if (ContentDecoder_EncodingIs(content_encoding, "gzip")) return ANT_CONTENT_ENCODING_GZIP;
  if (ContentDecoder_EncodingIs(content_encoding, "x-gzip")) return ANT_CONTENT_ENCODING_GZIP;
  if (ContentDecoder_EncodingIs(content_encoding, "deflate")) return ANT_CONTENT_ENCODING_DEFLATE;
  if (ContentDecoder_EncodingIs(content_encoding, "br")) return ANT_CONTENT_ENCODING_BROTLI;
  return ANT_CONTENT_ENCODING_NONE;
}

ant_content_decoder_t *Ant_ContentDecoder_Create(ant_content_encoding_t encoding) {
  ant_content_decoder_t *decoder = calloc(1, sizeof(*decoder));
  if (!decoder) return NULL;

  if (encoding == ANT_CONTENT_ENCODING_BROTLI) {
    brotli_decoder_tables_init();
    decoder->brotli = BrotliDecoderCreateInstance(NULL, NULL, NULL);
    if (decoder->brotli) return decoder;
  } else {
    int bits = encoding == ANT_CONTENT_ENCODING_GZIP ? 16 + MAX_WBITS : MAX_WBITS;
    if (inflateInit2(&decoder->zlib, bits) == Z_OK) return decoder;
  }

  free(decoder);
  return NULL;
}

static void ContentDecoder_DropPending(ant_content_decoder_t *decoder) {
  free(decoder->pending);
  decoder->pending = NULL;
  decoder->pending_len = 0;
  decoder->pending_head = 0;
  decoder->pending_cap = 0;
}

void Ant_ContentDecoder_Destroy(ant_content_decoder_t *decoder) {
  if (!decoder) return;
  if (decoder->brotli) BrotliDecoderDestroyInstance(decoder->brotli);
  else inflateEnd(&decoder->zlib);
  ContentDecoder_DropPending(decoder);
  free(decoder);
}

bool Ant_ContentDecoder_Settled(const ant_content_decoder_t *decoder) {
  return decoder->settled != ANT_CONTENT_DECODER_CHUNK;
}

bool Ant_ContentDecoder_Push(ant_content_decoder_t *decoder, const uint8_t *data, size_t len) {
  if (len == 0 || Ant_ContentDecoder_Settled(decoder)) return true;
  decoder->saw_input = true;

  if (decoder->pending_head > 0 && decoder->pending_head >= decoder->pending_len) {
    memmove(decoder->pending, decoder->pending + decoder->pending_head, decoder->pending_len);
    decoder->pending_head = 0;
  }

  size_t used = decoder->pending_head + decoder->pending_len;
  if (len > SIZE_MAX - used) return false;

  if (used + len > decoder->pending_cap) {
    size_t cap = decoder->pending_cap ? decoder->pending_cap : 4096;
    while (cap < used + len) {
      if (cap > SIZE_MAX / 2) return false;
      cap *= 2;
    }

    uint8_t *next = realloc(decoder->pending, cap);
    if (!next) return false;
    decoder->pending = next;
    decoder->pending_cap = cap;
  }

  memcpy(decoder->pending + used, data, len);
  decoder->pending_len += len;
  return true;
}

void Ant_ContentDecoder_End(ant_content_decoder_t *decoder) {
  decoder->ended = true;
}

static decode_result_t ContentDecoder_Inflate(
  ant_content_decoder_t *decoder, uint8_t *out, size_t cap, size_t *used, size_t *len
) {
  size_t available = decoder->pending_len > UINT32_MAX ? UINT32_MAX : decoder->pending_len;

  decoder->zlib.next_in = decoder->pending + decoder->pending_head;
  decoder->zlib.avail_in = (uInt)available;
  decoder->zlib.next_out = out;
  decoder->zlib.avail_out = (uInt)cap;

  int rc = inflate(&decoder->zlib, Z_NO_FLUSH);
  *used = available - decoder->zlib.avail_in;
  *len = cap - decoder->zlib.avail_out;

  if (rc == Z_STREAM_END) return DECODE_END;
  return rc == Z_OK || rc == Z_BUF_ERROR ? DECODE_MORE : DECODE_BAD;
}

static decode_result_t ContentDecoder_Brotli(
  ant_content_decoder_t *decoder, uint8_t *out, size_t cap, size_t *used, size_t *len
) {
  size_t avail_in = decoder->pending_len;
  size_t avail_out = cap;

  const uint8_t *next_in = decoder->pending + decoder->pending_head;
  uint8_t *next_out = out;

  BrotliDecoderResult rc = BrotliDecoderDecompressStream(
    decoder->brotli, &avail_in, &next_in, &avail_out, &next_out, NULL
  );

  *used = decoder->pending_len - avail_in;
  *len = cap - avail_out;

  if (rc == BROTLI_DECODER_RESULT_SUCCESS) return DECODE_END;
  return rc == BROTLI_DECODER_RESULT_ERROR ? DECODE_BAD : DECODE_MORE;
}

static ant_content_decoder_step_t ContentDecoder_Settle(ant_content_decoder_t *decoder, ant_content_decoder_step_t step) {
  decoder->settled = step;
  ContentDecoder_DropPending(decoder);
  return step;
}

ant_content_decoder_step_t Ant_ContentDecoder_Read(
  ant_content_decoder_t *decoder, uint8_t *out, size_t cap, size_t *len
) {
  *len = 0;
  if (Ant_ContentDecoder_Settled(decoder)) return decoder->settled;

  for (;;) {
    size_t used = 0;
    decode_result_t result = decoder->brotli
      ? ContentDecoder_Brotli(decoder, out, cap, &used, len)
      : ContentDecoder_Inflate(decoder, out, cap, &used, len);

    decoder->pending_head += used;
    decoder->pending_len -= used;
    if (decoder->pending_len == 0) decoder->pending_head = 0;

    if (result == DECODE_BAD) return ContentDecoder_Settle(decoder, ANT_CONTENT_DECODER_ERROR);
    if (result == DECODE_END) {
      ContentDecoder_Settle(decoder, ANT_CONTENT_DECODER_DONE);
      return *len > 0 ? ANT_CONTENT_DECODER_CHUNK : ANT_CONTENT_DECODER_DONE;
    }

    if (*len > 0) return ANT_CONTENT_DECODER_CHUNK;
    if (used > 0 && decoder->pending_len > 0) continue;
    if (!decoder->ended) return ANT_CONTENT_DECODER_NEED_INPUT;

    return ContentDecoder_Settle(
      decoder, decoder->saw_input ? ANT_CONTENT_DECODER_ERROR : ANT_CONTENT_DECODER_DONE
    );
  }
}
