#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ant_content_decoder ant_content_decoder_t;

typedef enum {
  ANT_CONTENT_ENCODING_NONE,
  ANT_CONTENT_ENCODING_GZIP,
  ANT_CONTENT_ENCODING_DEFLATE,
  ANT_CONTENT_ENCODING_BROTLI,
} ant_content_encoding_t;

typedef enum {
  ANT_CONTENT_DECODER_CHUNK,
  ANT_CONTENT_DECODER_NEED_INPUT,
  ANT_CONTENT_DECODER_DONE,
  ANT_CONTENT_DECODER_ERROR,
} ant_content_decoder_step_t;

ant_content_encoding_t Ant_ContentDecoder_EncodingOf(const char *content_encoding);
ant_content_decoder_t *Ant_ContentDecoder_Create(ant_content_encoding_t encoding);
void Ant_ContentDecoder_Destroy(ant_content_decoder_t *decoder);

bool Ant_ContentDecoder_Push(ant_content_decoder_t *decoder, const uint8_t *data, size_t len);
void Ant_ContentDecoder_End(ant_content_decoder_t *decoder);
bool Ant_ContentDecoder_Settled(const ant_content_decoder_t *decoder);

ant_content_decoder_step_t Ant_ContentDecoder_Read(
  ant_content_decoder_t *decoder, uint8_t *out, size_t cap, size_t *len
);
