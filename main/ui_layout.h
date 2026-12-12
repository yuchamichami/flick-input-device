#pragma once

// LCD pixel coordinates, origin at the upper left. Rectangles are half-open.
// The full-width editor and the physically sized keypad have separate width constraints.
enum {
    UI_SIZE = 720,
    UI_UNIT = 4,
    UI_MARGIN = 4 * UI_UNIT,
    UI_GAP = 14,
    UI_RIGHT = UI_SIZE - UI_MARGIN,
    UI_STATUS_HEIGHT = 12 * UI_UNIT,
    UI_STATUS_H = UI_MARGIN + UI_STATUS_HEIGHT,
    UI_STATUS_CY = UI_MARGIN + UI_STATUS_HEIGHT / 2,
    UI_LAYOUT_OPTION_W = 18 * UI_UNIT,
    UI_LAYOUT_RIGHT = UI_MARGIN + 2 * UI_LAYOUT_OPTION_W + UI_GAP,
    // Compact 17e reference on this 71.93 mm panel. Preserve thumb travel as well as key faces.
    UI_KEY_FACE_W = 110,
    UI_KEY_FACE_H = 78,
    UI_KEY_FACE_BOTTOM_MARGIN = 45,
    UI_KEY_INSET = UI_GAP / 2,
    UI_KEY_W = UI_KEY_FACE_W + UI_GAP,
    UI_ROW_H = UI_KEY_FACE_H + UI_GAP,
    UI_KEY_LEFT = (UI_SIZE - 5 * UI_KEY_W) / 2,
    UI_KEY_RIGHT = UI_SIZE - UI_KEY_LEFT,
    UI_KEY_BOTTOM = UI_SIZE - UI_KEY_FACE_BOTTOM_MARGIN + UI_KEY_INSET,
    UI_KEY_TOP = UI_KEY_BOTTOM - 4 * UI_ROW_H,
    UI_CHOICES_H = 96,
    UI_CANDIDATE_X = UI_MARGIN + 2 * UI_UNIT,
    UI_CANDIDATE_Y = UI_STATUS_H + UI_GAP,
    UI_CANDIDATE_W = 624,
    UI_CANDIDATE_HIT_BOTTOM = UI_KEY_TOP + UI_KEY_INSET - UI_GAP,
    UI_CHOICES_Y = UI_CANDIDATE_HIT_BOTTOM - UI_CHOICES_H,
    UI_CONTEXT_H = UI_CHOICES_Y - UI_GAP - UI_CANDIDATE_Y,
    UI_CANDIDATE_H = UI_CANDIDATE_HIT_BOTTOM - UI_CANDIDATE_Y,
    UI_SEND_SIZE = 44,
    UI_SEND_CX = UI_RIGHT - 2 * UI_UNIT - UI_SEND_SIZE / 2,
    UI_SEND_LEFT = UI_CANDIDATE_X + UI_CANDIDATE_W,
    UI_SEND_RIGHT = UI_RIGHT,
    UI_PAD_GAP = 3 * UI_UNIT,
    UI_PAD_LEFT = UI_MARGIN - UI_PAD_GAP / 2,
    UI_PAD_RIGHT = UI_SIZE - UI_PAD_LEFT,
    UI_PAD_BOTTOM = UI_RIGHT + UI_PAD_GAP / 2,
    UI_PAD_BUTTON_TOP = UI_PAD_BOTTOM - 96 - UI_PAD_GAP,
    UI_ROUTE_W = 76,
    UI_BATTERY_W = 68,
    UI_BATTERY_X = UI_RIGHT - UI_BATTERY_W
};
_Static_assert(UI_KEY_LEFT+5*UI_KEY_W==UI_KEY_RIGHT,"Five equal key columns");
_Static_assert(UI_KEY_TOP+4*UI_ROW_H==UI_KEY_BOTTOM,"Four equal key rows");
_Static_assert(UI_CANDIDATE_X+UI_CANDIDATE_W<=UI_SEND_CX-UI_SEND_SIZE/2,"Editor avoids send icon");
static inline int ui_col_edge(int col)
{
    return UI_KEY_LEFT + col * UI_KEY_W;
}

static inline int ui_key_cell(int x, int y)
{
    if (x < UI_KEY_LEFT || x >= UI_KEY_RIGHT || y < UI_KEY_TOP || y >= UI_KEY_BOTTOM) return -1;
    int local_x = x - UI_KEY_LEFT;
    int col = local_x / UI_KEY_W;
    return 5 * ((y - UI_KEY_TOP) / UI_ROW_H) + col;
}

// A tap must start and finish inside one visible choice. Leave a small
// neutral strip between neighbors so boundary jitter cannot pick either word.
static inline int ui_candidate_slot(int x,int columns)
{
    const int width = UI_CANDIDATE_W / columns, inset = 6;
    int local = x - UI_CANDIDATE_X;
    if (local < 0 || local >= UI_CANDIDATE_W) return -1;
    int within = local % width;
    return within >= inset && within < width-inset ? local/width : -1;
}

static inline int ui_pad_edge(int col)
{
    return UI_PAD_LEFT + col * (UI_PAD_RIGHT - UI_PAD_LEFT) / 3;
}

static inline int ui_pad_button(int x)
{
    return x < ui_pad_edge(1) ? 0 : x < ui_pad_edge(2) ? 1 : 2;
}
