#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
enum { WORD_BYTES=97, DICT_CHOICES=16, DICT_GLYPH=28 };
bool device_homophones_open(const uint8_t *bytes,size_t size);
bool device_dict_start(void);
bool device_dict_open(const uint8_t *bytes, size_t size);
size_t device_dict_lookup(const char *reading,char words[DICT_CHOICES][WORD_BYTES]);
size_t device_dict_matches(const char *reading,char words[DICT_CHOICES][WORD_BYTES],size_t *exact_count);
const uint8_t *device_glyph(uint32_t cp);
