#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
bool phrase_open(const uint8_t *data, size_t size);
bool phrase_start(void);
#include "candidate_wire.h"
enum { PHRASE_CHOICES=6 };
unsigned phrase_candidates(const char *reading, char words[PHRASE_CHOICES][DEVICE_TEXT_MAX+1]);
enum { PHRASE_TAILS=4 };
typedef struct { unsigned reading_byte, surface_byte; } phrase_boundary_t;
typedef struct { unsigned count; phrase_boundary_t cut[PHRASE_TAILS]; } phrase_tails_t;
unsigned phrase_decode(const char *reading,char words[PHRASE_CHOICES][DEVICE_TEXT_MAX+1],
                       phrase_tails_t *tails);
const uint8_t *phrase_glyph(uint32_t codepoint);
