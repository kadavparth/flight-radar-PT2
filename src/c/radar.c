#include <pebble.h>

// Degrees WEST between true north and magnetic north where you are.
// Look up "magnetic declination" for your area (use a negative number if it is East).
#define DECLINATION_WEST 7

#define MAXP 8
#define REC 22   // bytes per plane, must match index.js
#define SMOOTH 5      // bigger = smoother but slower to follow
#define FRAME_MS 33   // about 30 frames a second
#define MAP_MAX 1800  // bytes of map, must match index.js
#define ZOOMS 5

typedef struct {
  int bearing, dist10, track, alt100, speed;
  char call[9], type[5];
} Plane;

static Window *s_window;
static Layer *s_canvas;
static Plane s_planes[MAXP];
static int s_count = 0, s_pick = 0, s_zoom = 2;
static const int ZOOM[ZOOMS] = { 2, 5, 10, 15, 25 };   // radar edge in nautical miles
static uint8_t s_map[MAP_MAX];
static int s_map_len = 0;
static int32_t s_heading = 0;   // what the screen shows
static int32_t s_target = 0;    // latest compass reading
static AppTimer *s_timer = NULL;
static bool s_compass_ok = false;
static char s_status[32] = "Waiting for phone...";

static int word(const uint8_t *p) { return (p[0] << 8) | p[1]; }

static GPoint polar(GPoint c, int radius, int32_t angle) {
  return GPoint(c.x + sin_lookup(angle) * radius / TRIG_MAX_RATIO,
                c.y - cos_lookup(angle) * radius / TRIG_MAX_RATIO);
}

// turn a true compass bearing into an angle on the screen
static int32_t screen_angle(int degrees) {
  if (!s_compass_ok) return DEG_TO_TRIGANGLE(degrees);
  return DEG_TO_TRIGANGLE(degrees + DECLINATION_WEST) + s_heading;
}

static void text(GContext *ctx, const char *str, const char *font, GRect box, GColor color) {
  graphics_context_set_text_color(ctx, color);
  graphics_draw_text(ctx, str, fonts_get_system_font(font), box,
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

// The map arrives as lines: [kind][number of points][east,north pairs].
// east/north are signed, in twentieths of a nautical mile from you.
static void draw_map(GContext *ctx, GPoint c, int r) {
  int32_t a = screen_angle(0);
  int32_t sn = sin_lookup(a), cs = cos_lookup(a);
  int span = ZOOM[s_zoom] * 20;                 // map units from centre to rim

  int i = 0;
  while (i + 2 <= s_map_len) {
    int kind = s_map[i], n = s_map[i + 1];
    i += 2;
    if (i + n * 4 > s_map_len) break;
    graphics_context_set_stroke_color(ctx, kind == 1 ? GColorWhite : GColorDarkGray);
    graphics_context_set_stroke_width(ctx, kind == 1 ? 3 : 1);     // 1 = runway, 0 = highway
    GPoint last = c;
    for (int k = 0; k < n; k++, i += 4) {
      int e = (int16_t)word(s_map + i), north = (int16_t)word(s_map + i + 2);
      int x = (e * cs + north * sn) / TRIG_MAX_RATIO;              // rotate with the compass
      int y = (e * sn - north * cs) / TRIG_MAX_RATIO;
      GPoint at = GPoint(c.x + x * r / span, c.y + y * r / span);
      if (k) graphics_draw_line(ctx, last, at);
      last = at;
    }
  }
  graphics_context_set_stroke_width(ctx, 1);

  // paint black outside the radar circle, so the map stays inside it
  int big = 200;
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_radial(ctx, GRect(c.x - big, c.y - big, 2 * big, 2 * big),
                       GOvalScaleModeFitCircle, big - r, 0, TRIG_MAX_ANGLE);
}

static void draw(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);
  int w = b.size.w;
  int r = (w - 40) / 2;
  GPoint c = GPoint(w / 2, r + 14);
  static char line1[32], line2[40], corner[16];

  draw_map(ctx, c, r);

  graphics_context_set_stroke_color(ctx, GColorDarkGreen);
  graphics_draw_circle(ctx, c, r);
  graphics_draw_circle(ctx, c, r / 2);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_circle(ctx, c, 3);                              // you

  GPoint n = polar(c, r + 8, screen_angle(0));
  text(ctx, "N", FONT_KEY_GOTHIC_14_BOLD, GRect(n.x - 8, n.y - 9, 16, 16), GColorRed);

  snprintf(corner, sizeof(corner), "%dnm", ZOOM[s_zoom]);
  text(ctx, corner, FONT_KEY_GOTHIC_14, GRect(0, 0, 36, 16), GColorLightGray);
  if (!s_compass_ok) text(ctx, "cal", FONT_KEY_GOTHIC_14, GRect(w - 30, 0, 30, 16), GColorOrange);

  for (int i = 0; i < s_count; i++) {
    Plane *p = &s_planes[i];
    bool picked = i == s_pick;
    int far = p->dist10 * r / (ZOOM[s_zoom] * 10);
    if (far > r) far = r;                                       // out of range: sit on the rim
    GPoint at = polar(c, far, screen_angle(p->bearing));

    // a dot with a nose line showing which way it is flying
    GColor color = picked ? GColorYellow : GColorGreen;
    graphics_context_set_fill_color(ctx, color);
    graphics_context_set_stroke_color(ctx, color);
    graphics_context_set_stroke_width(ctx, 3);
    graphics_fill_circle(ctx, at, picked ? 5 : 3);
    graphics_draw_line(ctx, at, polar(at, picked ? 12 : 8, screen_angle(p->track)));
    graphics_context_set_stroke_width(ctx, 1);
  }

  int y = c.y + r + 14;
  if (s_count == 0) {
    text(ctx, s_status, FONT_KEY_GOTHIC_18_BOLD, GRect(0, y, w, 40), GColorWhite);
    return;
  }
  Plane *p = &s_planes[s_pick];
  snprintf(line1, sizeof(line1), "%s  %s", p->call, p->type);
  snprintf(line2, sizeof(line2), "%d00ft %dkt %d.%dnm", p->alt100, p->speed, p->dist10 / 10, p->dist10 % 10);
  text(ctx, line1, FONT_KEY_GOTHIC_24_BOLD, GRect(0, y - 6, w, 28), GColorYellow);
  text(ctx, line2, FONT_KEY_GOTHIC_18, GRect(0, y + 20, w, 22), GColorWhite);
}

// ---------- tracking screen ----------
static Window *s_track_window;
static Layer *s_track_canvas = NULL;
static char s_tracked[9];
static char s_info[160];       // from the phone: percent, route, cities, time, lands, where, stats
static char *s_field[7];

static void set_info(const char *str) {
  snprintf(s_info, sizeof(s_info), "%s", str);
  char *p = s_info;
  for (int i = 0; i < 7; i++) {             // split at each new line
    s_field[i] = p;
    while (*p && *p != '\n') p++;
    if (*p) *p++ = 0;
  }
}

static void ask_phone(const char *call) {
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) != APP_MSG_OK) return;
  dict_write_cstring(out, MESSAGE_KEY_TRACK, call);
  app_message_outbox_send();
}

static void track_draw(Layer *layer, GContext *ctx) {
  int w = layer_get_bounds(layer).size.w;
  text(ctx, s_tracked, FONT_KEY_GOTHIC_28_BOLD, GRect(0, 0, w, 32), GColorYellow);
  text(ctx, s_field[1], FONT_KEY_GOTHIC_28_BOLD, GRect(0, 32, w, 32), GColorWhite);
  text(ctx, s_field[2], FONT_KEY_GOTHIC_18, GRect(4, 64, w - 8, 22), GColorLightGray);

  int pct = atoi(s_field[0]);               // -1 means unknown
  if (pct >= 0) {
    int x = 16 + (w - 32) * pct / 100;
    graphics_context_set_fill_color(ctx, GColorDarkGray);
    graphics_fill_rect(ctx, GRect(16, 94, w - 32, 6), 3, GCornersAll);
    graphics_context_set_fill_color(ctx, GColorVividCerulean);
    graphics_fill_rect(ctx, GRect(16, 94, x - 16, 6), 3, GCornersAll);
    graphics_context_set_fill_color(ctx, GColorYellow);
    graphics_fill_circle(ctx, GPoint(x, 97), 7);
  }

  text(ctx, s_field[3], FONT_KEY_GOTHIC_28_BOLD, GRect(0, 108, w, 32), GColorGreen);
  text(ctx, s_field[4], FONT_KEY_GOTHIC_18, GRect(0, 140, w, 22), GColorLightGray);
  text(ctx, s_field[5], FONT_KEY_GOTHIC_18_BOLD, GRect(0, 165, w, 22), GColorWhite);
  text(ctx, s_field[6], FONT_KEY_GOTHIC_18, GRect(0, 186, w, 22), GColorWhite);
  text(ctx, "data: adsb.lol, adsbdb", FONT_KEY_GOTHIC_14, GRect(0, 210, w, 16), GColorDarkGray);
}

static void track_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_track_canvas = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_track_canvas, track_draw);
  layer_add_child(root, s_track_canvas);
}

static void track_unload(Window *window) {   // the Back button lands here
  layer_destroy(s_track_canvas);
  s_track_canvas = NULL;
  s_tracked[0] = 0;
  ask_phone("");                             // tell the phone to stop tracking
}

static void track(const char *call) {
  snprintf(s_tracked, sizeof(s_tracked), "%s", call);
  set_info("-1\n\nLooking up...");
  window_stack_push(s_track_window, true);
  ask_phone(s_tracked);
}

static void start_tracking(ClickRecognizerRef ref, void *c) {
  if (s_count) track(s_planes[s_pick].call);
}

// ---------- find a flight: airline, then 4 digits ----------
#define KEY_LAST_FLIGHT 1
static const char *CODES[] = { "DAL","UAL","AAL","SWA","JBU","ASA","FFT","AAY","SKW","EDV","ENY","RPA",
                               "ACA","BAW","DLH","AFR","KLM","UAE","QTR","AIC","IGO","ANA","JAL","VIR" };
static const char *NAMES[] = { "Delta","United","American","Southwest","JetBlue","Alaska","Frontier","Allegiant",
                               "SkyWest","Endeavor","Envoy","Republic","Air Canada","British Airways","Lufthansa",
                               "Air France","KLM","Emirates","Qatar","Air India","IndiGo","ANA","Japan Airlines",
                               "Virgin Atlantic" };
#define AIRLINES ((int)(sizeof(CODES) / sizeof(CODES[0])))

static Window *s_find_window;
static Layer *s_find_canvas = NULL;
static struct { uint8_t airline, digit[4]; } s_find;   // remembered between launches
static int s_field_at = 0;                             // 0 = airline, 1..4 = digits

static void find_draw(Layer *layer, GContext *ctx) {
  int w = layer_get_bounds(layer).size.w;
  text(ctx, "Find a flight", FONT_KEY_GOTHIC_24_BOLD, GRect(0, 8, w, 28), GColorWhite);

  bool on = s_field_at == 0;
  graphics_context_set_fill_color(ctx, on ? GColorYellow : GColorDarkGray);
  graphics_fill_rect(ctx, GRect(20, 50, w - 40, 36), 6, GCornersAll);
  text(ctx, CODES[s_find.airline], FONT_KEY_GOTHIC_28_BOLD, GRect(20, 50, w - 40, 32),
       on ? GColorBlack : GColorWhite);
  text(ctx, NAMES[s_find.airline], FONT_KEY_GOTHIC_18, GRect(0, 88, w, 22), GColorLightGray);

  static char d[4][2];
  for (int i = 0; i < 4; i++) {
    on = s_field_at == i + 1;
    GRect box = GRect(18 + i * 42, 118, 38, 44);
    graphics_context_set_fill_color(ctx, on ? GColorYellow : GColorDarkGray);
    graphics_fill_rect(ctx, box, 6, GCornersAll);
    d[i][0] = '0' + s_find.digit[i];
    text(ctx, d[i], FONT_KEY_GOTHIC_28_BOLD, GRect(box.origin.x, 123, 38, 32),
         on ? GColorBlack : GColorWhite);
  }

  text(ctx, "up/down: change", FONT_KEY_GOTHIC_18, GRect(0, 176, w, 22), GColorLightGray);
  text(ctx, s_field_at < 4 ? "select: next" : "select: TRACK", FONT_KEY_GOTHIC_18_BOLD,
       GRect(0, 198, w, 22), s_field_at < 4 ? GColorLightGray : GColorGreen);
}

static void find_change(int step) {
  if (s_field_at == 0) {
    s_find.airline = (s_find.airline + step + AIRLINES) % AIRLINES;
  } else {
    uint8_t *v = &s_find.digit[s_field_at - 1];
    *v = (*v + step + 10) % 10;
  }
  layer_mark_dirty(s_find_canvas);
}
static void find_up(ClickRecognizerRef ref, void *c)   { find_change(1); }
static void find_down(ClickRecognizerRef ref, void *c) { find_change(-1); }

static void find_back(ClickRecognizerRef ref, void *c) {
  if (s_field_at == 0) { window_stack_pop(true); return; }
  s_field_at--;
  layer_mark_dirty(s_find_canvas);
}

static void find_select(ClickRecognizerRef ref, void *c) {
  if (s_field_at < 4) {
    s_field_at++;
    layer_mark_dirty(s_find_canvas);
    return;
  }
  int number = s_find.digit[0] * 1000 + s_find.digit[1] * 100 + s_find.digit[2] * 10 + s_find.digit[3];
  if (number == 0) return;
  persist_write_data(KEY_LAST_FLIGHT, &s_find, sizeof(s_find));
  char call[9];
  snprintf(call, sizeof(call), "%s%d", CODES[s_find.airline], number);   // e.g. DAL1203
  track(call);
  window_stack_remove(s_find_window, false);                             // Back goes to the radar
}

static void find_clicks(void *context) {
  window_single_repeating_click_subscribe(BUTTON_ID_UP, 150, find_up);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 150, find_down);
  window_single_click_subscribe(BUTTON_ID_SELECT, find_select);
  window_single_click_subscribe(BUTTON_ID_BACK, find_back);
}

static void find_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_field_at = 0;
  s_find_canvas = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_find_canvas, find_draw);
  layer_add_child(root, s_find_canvas);
}
static void find_unload(Window *window) { layer_destroy(s_find_canvas); }

static void open_finder(ClickRecognizerRef ref, void *c) { window_stack_push(s_find_window, true); }

// ---------- find by route: from, to, then pick from the results ----------
#define KEY_LAST_ROUTE 2
#define MAXR 5
static const char *AIRPORTS[] = { "DTW","ORD","ATL","JFK","LGA","EWR","BOS","DCA","IAD","BWI","PHL","CLT",
  "MCO","MIA","FLL","TPA","DFW","IAH","DEN","PHX","LAS","LAX","SFO","SEA","MSP","YYZ",
  "LHR","CDG","FRA","AMS","DXB","DOH","DEL","BOM" };
#define AIRPORT_COUNT ((int)(sizeof(AIRPORTS) / sizeof(AIRPORTS[0])))

static Window *s_route_window, *s_list_window;
static Layer *s_route_canvas = NULL, *s_list_canvas = NULL;
static struct { uint8_t end[2]; } s_route = { { 0, 21 } };     // DTW to LAX
static int s_route_at = 0;                                     // 0 = from, 1 = to
static char s_list[200];               // from the phone: a title line, then "CALL|detail" lines
static char *s_title, *s_call[MAXR], *s_detail[MAXR];
static int s_found = 0, s_choice = 0;

static void set_list(const char *str) {
  snprintf(s_list, sizeof(s_list), "%s", str);
  char *p = s_list;
  s_title = p;
  s_found = 0;
  while (*p && *p != '\n') p++;
  while (*p && s_found < MAXR) {
    *p++ = 0;
    s_call[s_found] = p;
    while (*p && *p != '|') p++;
    if (*p) *p++ = 0;
    s_detail[s_found++] = p;
    while (*p && *p != '\n') p++;
  }
  if (s_choice >= s_found) s_choice = 0;
}

static void route_draw(Layer *layer, GContext *ctx) {
  int w = layer_get_bounds(layer).size.w;
  text(ctx, "Find by route", FONT_KEY_GOTHIC_24_BOLD, GRect(0, 8, w, 28), GColorWhite);
  for (int i = 0; i < 2; i++) {
    bool on = s_route_at == i;
    int y = 46 + i * 66;
    text(ctx, i ? "TO" : "FROM", FONT_KEY_GOTHIC_18, GRect(0, y, w, 20), GColorLightGray);
    graphics_context_set_fill_color(ctx, on ? GColorYellow : GColorDarkGray);
    graphics_fill_rect(ctx, GRect(40, y + 22, w - 80, 36), 6, GCornersAll);
    text(ctx, AIRPORTS[s_route.end[i]], FONT_KEY_GOTHIC_28_BOLD, GRect(40, y + 22, w - 80, 32),
         on ? GColorBlack : GColorWhite);
  }
  text(ctx, "up/down: change", FONT_KEY_GOTHIC_18, GRect(0, 180, w, 22), GColorLightGray);
  text(ctx, s_route_at ? "select: SEARCH" : "select: next", FONT_KEY_GOTHIC_18_BOLD,
       GRect(0, 200, w, 22), s_route_at ? GColorGreen : GColorLightGray);
}

static void list_draw(Layer *layer, GContext *ctx) {
  int w = layer_get_bounds(layer).size.w;
  text(ctx, s_title, FONT_KEY_GOTHIC_18_BOLD, GRect(4, 4, w - 8, 22), GColorWhite);
  for (int i = 0; i < s_found; i++) {
    bool on = i == s_choice;
    int y = 30 + i * 39;
    if (on) {
      graphics_context_set_fill_color(ctx, GColorYellow);
      graphics_fill_rect(ctx, GRect(6, y, w - 12, 37), 6, GCornersAll);
    }
    text(ctx, s_call[i], FONT_KEY_GOTHIC_18_BOLD, GRect(0, y - 2, w, 20), on ? GColorBlack : GColorWhite);
    text(ctx, s_detail[i], FONT_KEY_GOTHIC_14, GRect(0, y + 18, w, 16), on ? GColorBlack : GColorLightGray);
  }
}

static void route_change(int step) {
  uint8_t *v = &s_route.end[s_route_at];
  *v = (*v + step + AIRPORT_COUNT) % AIRPORT_COUNT;
  layer_mark_dirty(s_route_canvas);
}
static void route_up(ClickRecognizerRef ref, void *c)   { route_change(-1); }
static void route_down(ClickRecognizerRef ref, void *c) { route_change(1); }
static void route_back(ClickRecognizerRef ref, void *c) {
  if (s_route_at == 0) { window_stack_pop(true); return; }
  s_route_at = 0;
  layer_mark_dirty(s_route_canvas);
}
static void route_select(ClickRecognizerRef ref, void *c) {
  if (s_route_at == 0) { s_route_at = 1; layer_mark_dirty(s_route_canvas); return; }
  if (s_route.end[0] == s_route.end[1]) return;
  persist_write_data(KEY_LAST_ROUTE, &s_route, sizeof(s_route));
  s_choice = 0;
  set_list("Searching...");
  window_stack_push(s_list_window, true);
  char ask[12];
  snprintf(ask, sizeof(ask), "?%s%s", AIRPORTS[s_route.end[0]], AIRPORTS[s_route.end[1]]);
  ask_phone(ask);
  window_stack_remove(s_route_window, false);
}

static void list_move(int step) {
  if (s_found) s_choice = (s_choice + step + s_found) % s_found;
  layer_mark_dirty(s_list_canvas);
}
static void list_up(ClickRecognizerRef ref, void *c)   { list_move(-1); }
static void list_down(ClickRecognizerRef ref, void *c) { list_move(1); }
static void list_select(ClickRecognizerRef ref, void *c) { if (s_found) track(s_call[s_choice]); }

static void route_clicks(void *context) {
  window_single_repeating_click_subscribe(BUTTON_ID_UP, 150, route_up);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 150, route_down);
  window_single_click_subscribe(BUTTON_ID_SELECT, route_select);
  window_single_click_subscribe(BUTTON_ID_BACK, route_back);
}
static void list_clicks(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP, list_up);
  window_single_click_subscribe(BUTTON_ID_DOWN, list_down);
  window_single_click_subscribe(BUTTON_ID_SELECT, list_select);
}

static void route_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_route_at = 0;
  s_route_canvas = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_route_canvas, route_draw);
  layer_add_child(root, s_route_canvas);
}
static void route_unload(Window *window) { layer_destroy(s_route_canvas); }

static void list_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_list_canvas = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_list_canvas, list_draw);
  layer_add_child(root, s_list_canvas);
}
static void list_unload(Window *window) {
  layer_destroy(s_list_canvas);
  s_list_canvas = NULL;
  ask_phone("");                              // stop any search still running
}

static void open_route(ClickRecognizerRef ref, void *c) { window_stack_push(s_route_window, true); }

static void inbox(DictionaryIterator *iter, void *context) {
  Tuple *tr = dict_find(iter, MESSAGE_KEY_TRACK);
  if (tr && tr->value->cstring[0] == '=') {
    if (s_list_canvas) {
      set_list(tr->value->cstring + 1);
      layer_mark_dirty(s_list_canvas);
    }
  } else if (tr && s_track_canvas) {
    set_info(tr->value->cstring);
    layer_mark_dirty(s_track_canvas);
  }
  Tuple *st = dict_find(iter, MESSAGE_KEY_STATUS);
  if (st) {
    snprintf(s_status, sizeof(s_status), "%s", st->value->cstring);
    s_count = 0;
  }
  Tuple *m = dict_find(iter, MESSAGE_KEY_MAP);
  if (m && m->length <= MAP_MAX) {
    s_map_len = m->length;
    memcpy(s_map, m->value->data, s_map_len);
  }
  Tuple *t = dict_find(iter, MESSAGE_KEY_PLANES);
  if (t && t->length >= 1) {
    char keep[9] = "";
    if (s_count) strcpy(keep, s_planes[s_pick].call);

    const uint8_t *d = t->value->data;
    int n = d[0];
    if (n > MAXP) n = MAXP;
    if (t->length < 1 + n * REC) return;
    for (int i = 0; i < n; i++) {
      const uint8_t *q = d + 1 + i * REC;
      Plane *p = &s_planes[i];
      p->bearing = word(q);
      p->dist10 = word(q + 2);
      p->track = word(q + 4);
      p->alt100 = word(q + 6);
      p->speed = word(q + 8);
      memcpy(p->call, q + 10, 8); p->call[8] = 0;
      memcpy(p->type, q + 18, 4); p->type[4] = 0;
    }
    s_count = n;
    s_pick = 0;                                     // stay on the same plane if it is still there
    for (int i = 0; i < n; i++) if (strcmp(s_planes[i].call, keep) == 0) s_pick = i;
    if (n == 0) snprintf(s_status, sizeof(s_status), "No planes nearby");
  }
  layer_mark_dirty(s_canvas);
}

// Low-pass filter: each frame, close part of the gap to the compass reading.
static void glide(void *context) {
  s_timer = NULL;
  // the int16 cast picks the short way round, so 359 -> 1 turns 2 degrees, not 358
  int32_t gap = (int16_t)(s_target - s_heading);
  if (abs((int)gap) < DEG_TO_TRIGANGLE(1)) {
    s_heading = s_target;                       // close enough: stop, to save battery
  } else {
    s_heading = (s_heading + gap / SMOOTH) & (TRIG_MAX_ANGLE - 1);
    s_timer = app_timer_register(FRAME_MS, glide, NULL);
  }
  layer_mark_dirty(s_canvas);
}

static void compass(CompassHeadingData data) {
  bool ok = data.compass_status != CompassStatusDataInvalid;
  if (ok) {
    s_target = data.magnetic_heading;
    if (!s_compass_ok) s_heading = s_target;    // first reading: jump straight there
    if (!s_timer) glide(NULL);
  }
  s_compass_ok = ok;
  layer_mark_dirty(s_canvas);
}

static void zoom(int step) {
  s_zoom += step;
  if (s_zoom < 0) s_zoom = 0;
  if (s_zoom > ZOOMS - 1) s_zoom = ZOOMS - 1;
  layer_mark_dirty(s_canvas);
}
static void up_click(ClickRecognizerRef ref, void *c)   { zoom(-1); }   // zoom in
static void down_click(ClickRecognizerRef ref, void *c) { zoom(1); }    // zoom out
static void select_click(ClickRecognizerRef ref, void *c) {             // next plane
  if (s_count) s_pick = (s_pick + 1) % s_count;
  layer_mark_dirty(s_canvas);
}

static void clicks(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP, up_click);
  window_single_click_subscribe(BUTTON_ID_DOWN, down_click);
  window_single_click_subscribe(BUTTON_ID_SELECT, select_click);
  window_long_click_subscribe(BUTTON_ID_SELECT, 500, start_tracking, NULL);
  window_long_click_subscribe(BUTTON_ID_UP, 500, open_finder, NULL);
  window_long_click_subscribe(BUTTON_ID_DOWN, 500, open_route, NULL);
}

static void load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_canvas = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_canvas, draw);
  layer_add_child(root, s_canvas);
}

static void unload(Window *window) { layer_destroy(s_canvas); }

int main(void) {
  s_window = window_create();
  window_set_background_color(s_window, GColorBlack);
  window_set_window_handlers(s_window, (WindowHandlers){ .load = load, .unload = unload });
  window_set_click_config_provider(s_window, clicks);
  window_stack_push(s_window, true);

  s_track_window = window_create();
  window_set_background_color(s_track_window, GColorBlack);
  window_set_window_handlers(s_track_window, (WindowHandlers){ .load = track_load, .unload = track_unload });

  if (persist_exists(KEY_LAST_FLIGHT)) persist_read_data(KEY_LAST_FLIGHT, &s_find, sizeof(s_find));
  if (s_find.airline >= AIRLINES) s_find.airline = 0;
  s_find_window = window_create();
  window_set_background_color(s_find_window, GColorBlack);
  window_set_window_handlers(s_find_window, (WindowHandlers){ .load = find_load, .unload = find_unload });
  window_set_click_config_provider(s_find_window, find_clicks);

  if (persist_exists(KEY_LAST_ROUTE)) persist_read_data(KEY_LAST_ROUTE, &s_route, sizeof(s_route));
  if (s_route.end[0] >= AIRPORT_COUNT || s_route.end[1] >= AIRPORT_COUNT) s_route.end[0] = s_route.end[1] = 0;
  s_route_window = window_create();
  window_set_background_color(s_route_window, GColorBlack);
  window_set_window_handlers(s_route_window, (WindowHandlers){ .load = route_load, .unload = route_unload });
  window_set_click_config_provider(s_route_window, route_clicks);
  s_list_window = window_create();
  window_set_background_color(s_list_window, GColorBlack);
  window_set_window_handlers(s_list_window, (WindowHandlers){ .load = list_load, .unload = list_unload });
  window_set_click_config_provider(s_list_window, list_clicks);

  app_message_register_inbox_received(inbox);
  app_message_open(2048, 64);
  compass_service_set_heading_filter(DEG_TO_TRIGANGLE(1));
  compass_service_subscribe(compass);

  light_enable(true);        // keep the screen lit while the app is open
  app_event_loop();
  light_enable(false);       // back to normal when you leave

  compass_service_unsubscribe();
  if (s_timer) app_timer_cancel(s_timer);
  window_destroy(s_list_window);
  window_destroy(s_route_window);
  window_destroy(s_find_window);
  window_destroy(s_track_window);
  window_destroy(s_window);
}
