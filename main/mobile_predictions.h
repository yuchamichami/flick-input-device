#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Four pre-ranked surfaces per prefix. Pointers refer to read-only mapped flash.
enum { MOBILE_CHOICES=4, MOBILE_CONTEXT_BYTES=16, MOBILE_MAX_KANA=20 };
typedef struct { const char *word; unsigned score, missing; } mobile_choice_t;
bool mobile_open(const uint8_t *data, size_t size);
bool mobile_start(void);
unsigned mobile_lookup(const char *reading, const char *left, mobile_choice_t entries[MOBILE_CHOICES]);
