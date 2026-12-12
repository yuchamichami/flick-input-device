#pragma once
#include "device_dict.h"
#include "phrase.h"
#include "candidate_wire.h"

typedef struct { uint8_t first, columns; } choice_page_t;

typedef struct {
    char text[DEVICE_TEXT_MAX+1];
    unsigned cursor, start, boundary, page, choices, history, host_page;
    unsigned visible_choices; // Last complete list. choices is zero while its replacement is pending.
    char words[DICT_CHOICES+PHRASE_CHOICES+2][DEVICE_TEXT_MAX+1];
    choice_page_t pages[DICT_CHOICES+PHRASE_CHOICES+2];
    uint16_t choice_end[DICT_CHOICES+PHRASE_CHOICES+2]; // Exclusive X on the candidate's own page.
    unsigned page_count;
    uint32_t revision, owner;
    bool dirty, blocked;
} composer_t;
extern composer_t composer;
bool compose_insert(const char *text,bool replace);
void compose_move(int delta);
void compose_erase(void);
bool compose_has_reading(void);
void compose_confirm_reading(void);
void compose_candidates(void);
choice_page_t compose_current_page(void);
int compose_choice_slot(int relative_x);
bool compose_select(unsigned slot);
bool compose_select_index(unsigned index);
bool compose_commit(bool explicit_target);
void compose_page(int delta);
void compose_clear(void);
void compose_enable_learning(void);
void compose_render(uint8_t high[CANDIDATE_STRIP_BYTES],uint8_t low[CANDIDATE_STRIP_BYTES],
                    const uint8_t *host,uint32_t field);

#ifdef ESP_PLATFORM
bool compose_start_worker(void);
#endif
