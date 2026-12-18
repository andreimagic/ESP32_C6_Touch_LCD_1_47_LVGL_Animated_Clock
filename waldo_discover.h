// waldo_discover.h — Discoveries: Waldo's adventures with mythical creatures
// ════════════════════════════════════════════════════════════════════════════
//  Included by waldo_pet.h (AMOLED only). Every milestone is an adventure:
//  Waldo walks into a scene, sparkles gather, he gasps, and a creature shows
//  itself doing its signature move; a banner names it. A new find is
//  advertised by the gold sparkle badge on the clock and plays when Waldo is
//  opened; afterwards it can be replayed from the Discoveries list (hold the
//  lower middle of his screen). Locked ones show a silhouette and progress.
//
//  Drawn like everything else on his screen: on the 117 x 117 cell grid, with
//  his own sprites at half size. Creatures go onto a layer first (the same
//  painters, aimed at another buffer) and get a dark outline before they are
//  copied onto the scene, which gives them the chunky pixel-art look.
//  The scenes and creatures were designed as previews in Python (the GIFs in
//  the Waldo design doc) and ported here shape for shape.

// ── Drawing helpers on top of the grid painters ─────────────────────────────
#define WD_KEY 0xF81F                                  // transparent on a layer (magenta, never used)
static uint16_t *wd_lay[2] = { nullptr, nullptr };     // two layers: a creature, and one part of it
static uint16_t *wd_under[2];
static int       wd_depth = 0;
static uint8_t  *wd_mark = nullptr;                    // outline scratch

static bool wd_alloc()
{
  for (int i = 0; i < 2; i++)
    if (!wd_lay[i]) wd_lay[i] = (uint16_t *)heap_caps_malloc(WG * WG * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!wd_mark) wd_mark = (uint8_t *)heap_caps_malloc(WG * WG, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return wd_lay[0] && wd_lay[1] && wd_mark;
}
static void wd_free()
{
  for (int i = 0; i < 2; i++) if (wd_lay[i]) { heap_caps_free(wd_lay[i]); wd_lay[i] = nullptr; }
  if (wd_mark) { heap_caps_free(wd_mark); wd_mark = nullptr; }
}
// Start drawing on a fresh layer (the painters follow wl_grid)
static void lay_begin()
{
  uint16_t *L = wd_lay[wd_depth];
  for (int i = 0; i < WG * WG; i++) L[i] = WD_KEY;
  wd_under[wd_depth] = wl_grid;
  wl_grid = L;
  wd_depth++;
}
// A dark rim around everything drawn on the current layer
static void lay_outline(uint16_t col)
{
  for (int y = 0; y < WG; y++)
    for (int x = 0; x < WG; x++) {
      uint8_t m = 0;
      if (wl_grid[y * WG + x] == WD_KEY) {
        if (x > 0 && wl_grid[y * WG + x - 1] != WD_KEY) m = 1;
        else if (x < WG - 1 && wl_grid[y * WG + x + 1] != WD_KEY) m = 1;
        else if (y > 0 && wl_grid[(y - 1) * WG + x] != WD_KEY) m = 1;
        else if (y < WG - 1 && wl_grid[(y + 1) * WG + x] != WD_KEY) m = 1;
      }
      wd_mark[y * WG + x] = m;
    }
  for (int i = 0; i < WG * WG; i++) if (wd_mark[i]) wl_grid[i] = col;
}
static void lay_cut_below(int y0)                      // water in front: nothing below the line
{
  for (int y = max(0, y0 + 1); y < WG; y++) for (int x = 0; x < WG; x++) wl_grid[y * WG + x] = WD_KEY;
}
// Back to what was underneath, with this layer copied on top
static void lay_end()
{
  wd_depth--;
  uint16_t *L = wl_grid;
  wl_grid = wd_under[wd_depth];
  for (int i = 0; i < WG * WG; i++) if (L[i] != WD_KEY) wl_grid[i] = L[i];
}

static inline void gpt(float x, float y, uint16_t c) { gput((int)lroundf(x), (int)lroundf(y), c); }
// Filled polygon (pixel centres inside, edges drawn too, as PIL does)
static void gpoly(const float *xy, int n, uint16_t c)
{
  float ymin = 1e9f, ymax = -1e9f;
  for (int i = 0; i < n; i++) { ymin = min(ymin, xy[2 * i + 1]); ymax = max(ymax, xy[2 * i + 1]); }
  for (int y = max(0, (int)floorf(ymin)); y <= min(WG - 1, (int)ceilf(ymax)); y++) {
    float xs[16]; int k = 0;
    for (int i = 0; i < n && k < 16; i++) {
      const float x0 = xy[2 * i], y0 = xy[2 * i + 1];
      const float x1 = xy[2 * ((i + 1) % n)], y1 = xy[2 * ((i + 1) % n) + 1];
      if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y)) xs[k++] = x0 + (y - y0) * (x1 - x0) / (y1 - y0);
    }
    for (int a = 1; a < k; a++) for (int b = a; b > 0 && xs[b - 1] > xs[b]; b--) { const float t = xs[b]; xs[b] = xs[b - 1]; xs[b - 1] = t; }
    for (int i = 0; i + 1 < k; i += 2)
      for (int x = max(0, (int)ceilf(xs[i] - 0.01f)); x <= min(WG - 1, (int)floorf(xs[i + 1] + 0.01f)); x++) wl_grid[y * WG + x] = c;
  }
  for (int i = 0; i < n; i++) {                        // the edges
    const float x0 = xy[2 * i], y0 = xy[2 * i + 1], x1 = xy[2 * ((i + 1) % n)], y1 = xy[2 * ((i + 1) % n) + 1];
    const int m = (int)(max(fabsf(x1 - x0), fabsf(y1 - y0)) * 2) + 1;
    for (int j = 0; j <= m; j++) gpt(x0 + (x1 - x0) * j / m, y0 + (y1 - y0) * j / m, c);
  }
}
#define GPOLY(c, ...) do { const float _p[] = { __VA_ARGS__ }; gpoly(_p, sizeof(_p) / sizeof(float) / 2, c); } while (0)
// Ellipse (as PIL's ellipse((cx-rx, cy-ry, cx+rx, cy+ry))), optionally turned by ang
static void gell(float cx, float cy, float rx, float ry, uint16_t c, float ang = 0)
{
  const float R = max(rx, ry) + 1.5f, ca = cosf(ang), sa = sinf(ang);
  const float ax = rx + 0.5f, ay = ry + 0.5f;
  for (int y = max(0, (int)(cy - R)); y <= min(WG - 1, (int)(cy + R + 1)); y++)
    for (int x = max(0, (int)(cx - R)); x <= min(WG - 1, (int)(cx + R + 1)); x++) {
      const float dx = x - cx, dy = y - cy;
      const float u = dx * ca + dy * sa, v = -dx * sa + dy * ca;
      if ((u / ax) * (u / ax) + (v / ay) * (v / ay) <= 1.0f) wl_grid[y * WG + x] = c;
    }
}
// Line of width w centred on the path (PIL's line(width=w))
static void glinec(float x0, float y0, float x1, float y1, uint16_t c, int w = 1)
{
  const int n = (int)(max(fabsf(x1 - x0), fabsf(y1 - y0)) * 2) + 1;
  for (int i = 0; i <= n; i++) {
    const float px = x0 + (x1 - x0) * i / n, py = y0 + (y1 - y0) * i / n;
    if (w <= 1) { gpt(px, py, c); continue; }
    const int sx = (int)lroundf(px - (w - 1) / 2.0f), sy = (int)lroundf(py - (w - 1) / 2.0f);
    for (int yy = 0; yy < w; yy++) for (int xx = 0; xx < w; xx++) gput(sx + xx, sy + yy, c);
  }
}
static void gpath(const float *xy, int n, uint16_t c, int w = 1)
{
  for (int i = 0; i + 1 < n; i++) glinec(xy[2 * i], xy[2 * i + 1], xy[2 * i + 2], xy[2 * i + 3], c, w);
}
#define GPATH(c, w, ...) do { const float _p[] = { __VA_ARGS__ }; gpath(_p, sizeof(_p) / sizeof(float) / 2, c, w); } while (0)
static void grectc(float x0, float y0, float x1, float y1, uint16_t c) { grect(x0, y0, x1 + 1, y1 + 1, c); }   // inclusive
static void gstar(float x, float y, int r, uint16_t c)
{
  gpt(x, y, c);
  if (r >= 1) { gpt(x + 1, y, c); gpt(x - 1, y, c); gpt(x, y + 1, c); gpt(x, y - 1, c); }
  if (r >= 2) { gpt(x + 2, y, c); gpt(x - 2, y, c); gpt(x, y + 2, c); gpt(x, y - 2, c); }
}
// Elliptical arc, degrees with 0 = 3 o'clock, clockwise (y down), w cells thick
static void garc(float cx, float cy, float rx, float ry, float a0, float a1, uint16_t c, int w = 1)
{
  for (int k = 0; k < w; k++) {
    const float r1 = rx - k, r2 = ry - k;
    const int n = (int)((a1 - a0) / 360.0f * 6.283f * max(r1, r2) * 2) + 2;
    for (int i = 0; i <= n; i++) {
      const float a = (a0 + (a1 - a0) * i / n) * 0.0174533f;
      gpt(cx + cosf(a) * r1, cy + sinf(a) * r2, c);
    }
  }
}
// Sky bands from y0 to y1
static void ggrad(uint8_t r0, uint8_t g0, uint8_t b0, uint8_t r1, uint8_t g1, uint8_t b1, int y0, int y1, int bands = 10)
{
  for (int y = max(0, y0); y < min(WG, y1); y++) {
    const int band = (y - y0) * bands / (y1 - y0);
    const float t = bands > 1 ? (float)band / (bands - 1) : 0;
    const uint16_t c = RGB(r0 + (r1 - r0) * t, g0 + (g1 - g0) * t, b0 + (b1 - b0) * t);
    for (int x = 0; x < WG; x++) wl_grid[y * WG + x] = c;
  }
}
struct WdRnd { uint32_t s; WdRnd(uint32_t seed) : s(seed * 2654435761u + 12345) {}
  uint32_t next() { s = s * 1664525u + 1013904223u; return s >> 8; }
  int   range(int a, int b) { return a + (int)(next() % (uint32_t)(b - a + 1)); }
  float unit() { return (next() & 0xFFFF) / 65535.0f; } };

// Waldo at half size (64 -> 32): a cell is kept when at least two of its four
// are set, in their most common colour
static void ghalf(int fr, int ox, int oy)
{
  const uint8_t *d = WALDO_FRAMES[fr];
  for (int y = 0; y < 32; y++)
    for (int x = 0; x < 32; x++) {
      const uint8_t v[4] = { d[(2 * y) * 64 + 2 * x], d[(2 * y) * 64 + 2 * x + 1], d[(2 * y + 1) * 64 + 2 * x], d[(2 * y + 1) * 64 + 2 * x + 1] };
      int n = 0, best = 0, bestc = 0;
      for (int i = 0; i < 4; i++) if (v[i]) {
        n++;
        int cnt = 0; for (int j = 0; j < 4; j++) if (v[j] == v[i]) cnt++;
        if (cnt > bestc) { bestc = cnt; best = v[i]; }
      }
      if (n >= 2) gput(ox + x, oy + y, WALDO_PAL[best]);
    }
}

// ── The scenes ──────────────────────────────────────────────────────────────
enum { WB_SKY, WB_GLADE, WB_CANYON, WB_PEAKS, WB_LAKE, WB_VOLCANO, WB_TORII, WB_MEADOW,
       WB_STORM, WB_TEMPLE, WB_RUINS, WB_SNOW, WB_SEA };
static void wd_bg(int kind, int t)
{
  switch (kind) {
    case WB_SKY: {
      ggrad(90, 120, 220, 250, 180, 200, 0, 92);
      gell(30, 34, 7, 7, RGB(255, 240, 200));
      const float cl[5][3] = { {10, 96, 14}, {32, 98, 16}, {58, 100, 15}, {84, 97, 16}, {108, 99, 14} };
      for (auto &c : cl) gell(c[0], c[1], c[2], 8, RGB(250, 246, 255));
      grectc(0, 100, WG, WG, RGB(236, 232, 252));
      for (int i = 0; i < 3; i++) gell(fmodf(t * 0.5f + i * 45, 140) - 20, 20 + i * 9, 7, 2, RGB(255, 230, 240));
      break;
    }
    case WB_GLADE: {
      ggrad(20, 30, 70, 40, 80, 100, 0, 92);
      gell(92, 20, 6, 6, RGB(240, 240, 210)); gell(94, 18, 5, 5, RGB(30, 45, 85));
      const int tr[4][2] = { {6, 40}, {20, 55}, {104, 50}, {114, 38} };
      for (auto &q : tr) GPOLY(RGB(20, 60, 50), (float)q[0], 92.f - q[1], q[0] - 9.f, 92.f, q[0] + 9.f, 92.f);
      grectc(0, 92, WG, WG, RGB(50, 110, 70));
      WdRnd r(3);
      for (int i = 0; i < 8; i++) { const int x = r.range(5, 110), y = r.range(30, 88);
        if ((t + i) % 5 < 3) gpt(x + sinf(t * 0.3f + i) * 2, y, RGB(220, 255, 140)); }
      if (t > 16) {                                    // the rainbow
        const float k = min(1.0f, (t - 16) / 10.0f);
        const uint16_t cols[6] = { RGB(250, 90, 90), RGB(250, 170, 70), RGB(250, 230, 90), RGB(110, 210, 120), RGB(110, 170, 250), RGB(170, 120, 240) };
        for (int i = 0; i < 6; i++) { const float r2 = 44 - i * 2; garc(84, 92, r2, r2, 180, 180 + 180 * k, cols[i], 2); }
      }
      break;
    }
    case WB_CANYON: {
      ggrad(250, 140, 80, 120, 50, 90, 0, 92, 8);
      gell(60, 70, 10, 10, RGB(255, 210, 120));
      const int m[3][3] = { {0, 30, 46}, {70, 117, 40}, {40, 64, 30} };
      for (auto &q : m) { grectc(q[0], 92 - q[2], q[1], 92, RGB(150, 70, 60)); grectc(q[0], 92 - q[2], q[1], 92 - q[2] + 2, RGB(190, 100, 70)); }
      grectc(0, 92, WG, WG, RGB(220, 160, 100));
      gell(85, 90, 13, 4, RGB(110, 70, 40)); gell(85, 87, 11, 2, RGB(140, 90, 50));   // the nest
      break;
    }
    case WB_PEAKS: {
      ggrad(90, 160, 240, 200, 230, 255, 0, 92);
      const int p[3][2] = { {20, 50}, {60, 64}, {100, 46} };
      for (auto &q : p) {
        GPOLY(RGB(120, 130, 160), (float)q[0], 92.f - q[1], q[0] - 26.f, 92.f, q[0] + 26.f, 92.f);
        GPOLY(RGB(250, 250, 255), (float)q[0], 92.f - q[1], q[0] - 7.f, 92.f - q[1] + 13, q[0] + 7.f, 92.f - q[1] + 13);
      }
      grectc(0, 92, WG, WG, RGB(130, 120, 110));
      GPOLY(RGB(110, 100, 95), 66.f, 92.f, 72.f, 72.f, 112.f, 70.f, 117.f, 92.f);          // the landing rock
      break;
    }
    case WB_LAKE: {
      ggrad(60, 40, 110, 230, 140, 150, 0, 80);
      gell(90, 70, 9, 9, RGB(255, 190, 150));
      GPOLY(RGB(50, 40, 80), 0.f, 80.f, 30.f, 60.f, 55.f, 80.f); GPOLY(RGB(50, 40, 80), 70.f, 80.f, 100.f, 64.f, 117.f, 80.f);
      ggrad(60, 80, 140, 30, 40, 90, 80, WG, 6);
      for (int i = 0; i < 6; i++) { const float y = 84 + i * 5, x = fmodf(t * 1.5f + i * 23, 130) - 10; glinec(x, y, x + 8, y, RGB(140, 170, 220)); }
      GPOLY(RGB(90, 120, 70), 0.f, 92.f, 40.f, 92.f, 34.f, (float)WG, 0.f, (float)WG);       // the shore
      break;
    }
    case WB_VOLCANO: {
      ggrad(10, 10, 30, 60, 30, 60, 0, 92);
      WdRnd r(5);
      for (int i = 0; i < 20; i++) { const int x = r.range(0, 116), y = r.range(0, 60); gput(x, y, (i + t) % 7 ? RGB(220, 220, 255) : RGB(120, 120, 160)); }
      GPOLY(RGB(50, 30, 40), 30.f, 92.f, 58.f, 40.f, 68.f, 40.f, 100.f, 92.f);
      GPOLY(RGB(255, 120, 40), 58.f, 40.f, 63.f, 44.f, 68.f, 40.f);
      for (int i = 0; i < 3; i++) gpt(62 + sinf(t + i) * 3, 38 - fmodf(t * 1.2f + i * 6, 18), RGB(255, 160, 60));
      grectc(0, 92, WG, WG, RGB(40, 30, 35));
      break;
    }
    case WB_TORII: {
      ggrad(20, 20, 60, 60, 40, 90, 0, 92);
      gell(24, 20, 6, 6, RGB(250, 240, 220));
      const int bx[4] = { 6, 12, 108, 114 };
      for (int x : bx) { grectc(x, 10, x + 2, 92, RGB(60, 120, 80)); for (int y = 14; y < 92; y += 12) glinec(x, y, x + 2, y, RGB(40, 90, 60)); }
      grectc(44, 46, 47, 92, RGB(200, 50, 40)); grectc(100, 46, 103, 92, RGB(200, 50, 40));
      grectc(38, 42, 110, 45, RGB(200, 50, 40)); grectc(42, 51, 106, 53, RGB(200, 50, 40));
      grectc(0, 92, WG, WG, RGB(70, 60, 60));
      for (int x : { 30, 112 }) { gell(x, 74, 2.5f, 3.5f, RGB(255, 170, 80)); gput(x, 74, RGB(255, 240, 180)); }
      break;
    }
    case WB_MEADOW: {
      ggrad(120, 190, 250, 200, 235, 255, 0, 90);
      gell(96, 18, 7, 7, RGB(255, 240, 140));
      gell(30, 98, 50, 14, RGB(110, 190, 90)); gell(96, 100, 46, 14, RGB(90, 170, 80));
      grectc(0, 96, WG, WG, RGB(100, 180, 85));
      WdRnd r(8);
      const uint16_t fl[3] = { RGB(250, 250, 250), RGB(250, 220, 80), RGB(240, 120, 160) };
      for (int i = 0; i < 14; i++) { const int x = r.range(0, 116), y = r.range(94, 115); gput(x, y, fl[i % 3]); }
      break;
    }
    case WB_STORM: {
      if (t % 8 < 2) ggrad(140, 140, 190, 200, 200, 230, 0, 92);   // a flash
      else ggrad(40, 44, 70, 110, 110, 140, 0, 92);
      for (int cx : { 10, 40, 75, 105 }) gell(cx + fmodf(t * 0.3f, 6), 10, 16, 7, RGB(70, 72, 100));
      GPOLY(RGB(150, 90, 70), 70.f, 92.f, 78.f, 74.f, 108.f, 74.f, 117.f, 92.f);
      grectc(0, 92, WG, WG, RGB(170, 150, 90));
      WdRnd r(t);
      for (int i = 0; i < 18; i++) { const int x = r.range(0, 116), y = r.range(0, 90); glinec(x, y, x - 1, y + 3, RGB(170, 180, 220)); }
      break;
    }
    case WB_TEMPLE: {
      ggrad(200, 230, 220, 150, 200, 190, 0, 92);
      GPOLY(RGB(110, 170, 150), 16.f, 42.f, -8.f, 92.f, 40.f, 92.f);
      GPOLY(RGB(90, 150, 130), 58.f, 28.f, 34.f, 92.f, 82.f, 92.f);
      GPOLY(RGB(110, 170, 150), 104.f, 46.f, 80.f, 92.f, 128.f, 92.f);
      grectc(50, 30, 66, 36, RGB(190, 60, 50)); GPOLY(RGB(60, 60, 70), 44.f, 30.f, 58.f, 22.f, 72.f, 30.f);   // pagoda
      for (int i = 0; i < 3; i++) { const float y = 54 + i * 10, x = fmodf(t * 0.6f + i * 40, 160) - 40; grectc(x, y, x + 50, y + 4, RGB(240, 250, 245)); }
      grectc(0, 92, WG, WG, RGB(120, 160, 120));
      break;
    }
    case WB_RUINS: {
      ggrad(20, 20, 60, 60, 50, 100, 0, 92);
      WdRnd r(9);
      for (int i = 0; i < 22; i++) { const int x = r.range(0, 116), y = r.range(0, 55); gput(x, y, (i + t) % 6 ? RGB(230, 230, 255) : RGB(120, 120, 170)); }
      gell(28, 20, 5, 5, RGB(250, 245, 220));
      GPOLY(RGB(150, 120, 90), 40.f, 92.f, 62.f, 52.f, 84.f, 92.f); GPOLY(RGB(120, 95, 70), 62.f, 52.f, 84.f, 92.f, 72.f, 92.f);
      GPOLY(RGB(140, 112, 84), 76.f, 92.f, 94.f, 62.f, 112.f, 92.f);
      grectc(0, 92, WG, WG, RGB(200, 160, 110));
      break;
    }
    case WB_SNOW: {
      ggrad(150, 180, 220, 220, 235, 250, 0, 92);
      const int tr[5][2] = { {8, 40}, {24, 52}, {100, 48}, {112, 36}, {60, 30} };
      for (auto &q : tr) for (int k = 0; k < 3; k++) {
        const float w = 9 - k * 2, top = 92 - q[1] + k * 10;
        GPOLY(RGB(40, 90, 70), (float)q[0], top, q[0] - w, top + 14, q[0] + w, top + 14);
        glinec(q[0] - w + 1, top + 13, q[0] + w - 1, top + 13, RGB(240, 245, 255));
      }
      grectc(0, 92, WG, WG, RGB(245, 248, 255));
      WdRnd r(4);
      for (int i = 0; i < 30; i++) {
        const float x = fmodf(r.range(0, 116) + t * (0.5f + (i % 3) * 0.3f), 117), y = fmodf(r.range(0, 116) + t * (1.0f + (i % 2)), 117);
        gpt(x, y, RGB(255, 255, 255));
      }
      break;
    }
    case WB_SEA: {
      if (t % 12 < 2) ggrad(90, 90, 150, 130, 130, 180, 0, 80); else ggrad(20, 25, 60, 60, 60, 110, 0, 80);
      gell(96, 18, 5, 5, RGB(230, 230, 250));
      ggrad(40, 70, 120, 20, 35, 80, 80, WG, 6);
      for (int i = 0; i < 7; i++) { const float y = 82 + i * 5, x = fmodf(t * 2.0f + i * 19, 130) - 10; garc(x + 5, y + 0.5f, 5, 2.5f, 180, 360, RGB(200, 220, 255)); }
      GPOLY(RGB(80, 80, 90), 0.f, 92.f, 36.f, 90.f, 30.f, (float)WG, 0.f, (float)WG);      // rocky shore
      break;
    }
  }
}

// ── The creatures (facing left, towards Waldo) ──────────────────────────────
static float wd_horse(float ox, float oy, const uint16_t *mane, int nm, int legs, int t, float head_dy)
{
  const uint16_t W = RGB(246, 244, 255), GOLD = RGB(250, 205, 70);
  const float w = sinf(t * 0.6f) * 2;
  GPOLY(mane[nm - 1], ox + 9, oy - 3, ox + 17, oy + 1 + w, ox + 19, oy + 8 + w, ox + 13, oy + 4, ox + 9, oy + 1);   // tail
  if (legs == 0) {                                     // standing
    for (float lx : { ox - 7, ox - 4, ox + 5, ox + 8 }) { glinec(lx, oy + 3, lx, oy + 12, W, 2); grectc(lx - 1, oy + 12, lx, oy + 13, GOLD); }
  } else if (legs == 1) {                              // rearing
    for (float lx : { ox + 5, ox + 8 }) { glinec(lx, oy + 3, lx, oy + 12, W, 2); grectc(lx - 1, oy + 12, lx, oy + 13, GOLD); }
    GPATH(W, 2, ox - 6, oy + 2, ox - 11, oy - 1, ox - 13, oy + 3);
    GPATH(W, 2, ox - 3, oy + 3, ox - 8, oy + 2, ox - 9, oy + 6);
  } else {                                             // tucked, flying
    GPATH(W, 2, ox - 6, oy + 3, ox - 9, oy + 7, ox - 6, oy + 9);
    GPATH(W, 2, ox - 3, oy + 3, ox - 5, oy + 8, ox - 2, oy + 9);
    GPATH(W, 2, ox + 6, oy + 3, ox + 10, oy + 7, ox + 13, oy + 8);
    GPATH(W, 2, ox + 8, oy + 2, ox + 13, oy + 5, ox + 16, oy + 5);
  }
  gell(ox, oy, 10, 5.5f, W);
  GPOLY(W, ox - 9, oy - 1, ox - 5, oy - 4, ox - 12, oy - 14 + head_dy, ox - 17, oy - 12 + head_dy);
  const float hy = oy - 14 + head_dy;
  gell(ox - 16, hy, 4, 3, W); gell(ox - 20, hy + 2, 3, 2.2f, W);
  GPOLY(W, ox - 14, hy - 2, ox - 13, hy - 6, ox - 12, hy - 2);
  gpt(ox - 17, hy - 1, RGB(40, 30, 60)); gpt(ox - 22, hy + 2, RGB(200, 160, 190));
  for (int i = 0; i < nm - 1; i++)
    GPOLY(mane[i], ox - 12 + i, hy - 2 + i, ox - 10 + i, hy - 4 + i, ox - 4 + i, oy - 5 + i, ox - 6 + i, oy - 2 + i);
  return hy;
}
static void wd_wing(float sx, float sy, float phase, uint16_t col, uint16_t edge, float L = 24)
{
  const float a = 0.25f + 1.25f * (phase + 1) / 2;
  const float tx = sx + cosf(a) * L, ty = sy - sinf(a) * L, bx = sx + 11, by = sy + 1;
  float p[24]; int n = 0;
  p[n++] = sx; p[n++] = sy; p[n++] = tx; p[n++] = ty;
  for (int k = 1; k < 5; k++) {
    const float f = k / 5.0f, px = tx + (bx - tx) * f, py = ty + (by - ty) * f;
    p[n++] = px + sinf(a) * 3; p[n++] = py + cosf(a) * 3; p[n++] = px; p[n++] = py;
  }
  p[n++] = bx; p[n++] = by;
  gpoly(p, n / 2, col);
  for (int k = 1; k < 4; k++) {
    const float f = k / 4.0f, qx = sx + (tx - sx) * f * 0.9f, qy = sy + (ty - sy) * f * 0.9f;
    glinec(qx, qy, qx + (bx - sx) * 0.45f, qy + (by - sy) * 0.45f + 2, edge);
  }
}
static const uint16_t *wd_fire()
{
  static uint16_t f[4]; f[0] = RGB(255, 245, 160); f[1] = RGB(255, 200, 60); f[2] = RGB(255, 130, 40); f[3] = RGB(230, 60, 40);
  return f;
}
static void wd_creature(int id, int t, int k)
{
  const uint16_t OUT = RGB(30, 22, 30);
  switch (id) {
    case 0: {                                          // unicorn
      lay_begin();
      const bool rear = (t % 24) >= 8 && (t % 24) < 14;
      const float ox = 84, oy = 72 - (rear ? 3 : 0);
      const float nod = rear ? 0 : lroundf(sinf(t * 0.5f));
      const uint16_t mane[7] = { RGB(250, 90, 90), RGB(250, 170, 70), RGB(250, 230, 90), RGB(110, 210, 120), RGB(110, 170, 250), RGB(170, 120, 240), RGB(240, 140, 220) };
      const float hy = wd_horse(ox, oy, mane, 7, rear ? 1 : 0, t, nod - (rear ? 2 : 0));
      glinec(ox - 18, hy - 3, ox - 23, hy - 11, RGB(250, 205, 70), 2);
      lay_outline(OUT);
      if (t % 6 < 3) gstar(ox - 23, hy - 12, 2, RGB(255, 255, 210));
      lay_end();
      break;
    }
    case 1: {                                          // phoenix
      const uint16_t *F = wd_fire();
      lay_begin();
      const float ox = 84, oy = 74 - min(22.0f, k * 1.4f), ph = sinf(t * 0.8f);
      for (int i = 0; i < 4; i++) {
        const int kk = 3 - i; const float w = sinf(t * 0.9f + i) * 2;
        GPOLY(F[3 - i], ox - 2, oy + 5, ox + 2, oy + 5, ox + 4 + w, oy + 16 + kk * 3, ox + w, oy + 13 + kk * 2, ox - 4 + w, oy + 17 + kk * 3);
      }
      for (int side = -1; side <= 1; side += 2)
        for (int i = 0; i < 4; i++) {
          const float s = 1 - i * 0.18f, tipx = ox + side * 22 * s, tipy = oy - 10 - ph * 8 * s;
          GPOLY(F[3 - i], ox, oy - 2, tipx, tipy, ox + side * 16 * s, oy + 4 - ph * 2, ox + side * 3, oy + 3);
        }
      gell(ox, oy, 4, 7, RGB(240, 90, 40)); gell(ox, oy + 2, 2.5f, 4, RGB(255, 170, 60));
      gell(ox - 1, oy - 9, 3.5f, 3.5f, RGB(240, 90, 40));
      GPOLY(RGB(250, 205, 70), ox - 4, oy - 9, ox - 8, oy - 7, ox - 4, oy - 7);
      for (int i = 0; i < 3; i++)
        GPOLY(F[(i + t) % 3], ox - 1 + i * 2, oy - 12, ox + 1 + i * 3, oy - 19 - (t + i) % 3, ox + 2 + i * 2, oy - 12);
      gpt(ox - 2, oy - 10, RGB(40, 20, 20));
      lay_outline(RGB(70, 20, 20));
      lay_end();
      break;
    }
    case 2: {                                          // griffin
      lay_begin();
      const float land = max(0, 26 - k * 2), ox = 90, oy = 59 - land;
      const float fold = min(1.0f, max(0.0f, (k - 14) / 6.0f));
      const float ph = sinf(t * 0.9f) * (1 - fold) + fold * -0.2f;
      const uint16_t TAN = RGB(214, 168, 98), BROWN = RGB(130, 86, 50), CLAW = RGB(240, 200, 80);
      GPATH(TAN, 2, ox + 10, oy, ox + 16, oy - 4, ox + 18, oy - 10); gell(ox + 18, oy - 11, 2, 2, BROWN);
      wd_wing(ox - 2, oy - 5, ph * 0.7f, RGB(160, 110, 70), RGB(100, 66, 40));
      for (float lx : { ox + 5, ox + 8 }) glinec(lx, oy + 3, lx, oy + 11, TAN, 2);
      for (float lx : { ox - 7, ox - 4 }) { glinec(lx, oy + 3, lx, oy + 11, CLAW, 2); gpt(lx - 2, oy + 11, CLAW); }
      gell(ox + 2, oy, 10, 5.5f, TAN);
      gell(ox - 8, oy - 2, 6, 5.5f, RGB(245, 240, 230));
      gell(ox - 12, oy - 9, 4.5f, 4.5f, RGB(250, 248, 240));
      GPOLY(RGB(250, 205, 70), ox - 16, oy - 10, ox - 21, oy - 8, ox - 17, oy - 6);
      gpt(ox - 14, oy - 10, RGB(30, 20, 20));
      wd_wing(ox, oy - 4, ph, RGB(180, 124, 76), RGB(110, 72, 44));
      lay_outline(OUT);
      lay_end();
      break;
    }
    case 3: {                                          // sea serpent
      lay_begin();
      const uint16_t TEAL = RGB(60, 170, 150), BELLY = RGB(170, 230, 190), FIN = RGB(240, 120, 90);
      const int wl = 80;
      for (int j = 0; j < 2; j++) {
        const float hx = j ? 92 : 104, h = (5 + 2 * sinf(t * 0.5f + j)) * min(1.0f, k / 10.0f);
        gell(hx, wl, 5, h, TEAL);
        for (int f = 0; f < 3; f++) gpt(hx - 2 + f * 2, wl - h - 1, FIN);
      }
      const float r = min(1.0f, k / 14.0f);
      float p[24];
      for (int i = 0; i < 12; i++) { const float s = i / 11.0f; p[2 * i] = 80 - 4 * s - 3 * sinf(s * 3 + t * 0.3f); p[2 * i + 1] = wl - s * 30 * r; }
      gpath(p, 12, TEAL, 6);
      for (int i = 1; i < 9; i++) glinec(p[2 * i] - 1, p[2 * i + 1], p[2 * i + 2] - 1, p[2 * i + 3], BELLY, 2);
      const float hx = p[22], hy = p[23];
      gell(hx - 4, hy - 1, 6, 4, TEAL); gell(hx - 9, hy + 1, 3, 2.5f, TEAL);
      GPOLY(FIN, hx - 1, hy - 4, hx + 3, hy - 10, hx + 4, hy - 3);
      gpt(hx - 6, hy - 2, RGB(250, 240, 120)); gpt(hx - 11, hy, RGB(30, 60, 50));
      lay_outline(RGB(20, 50, 50));
      lay_cut_below(wl);
      lay_end();
      break;
    }
    case 4: {                                          // dragon
      const uint16_t *F = wd_fire();
      lay_begin();
      const uint16_t RED = RGB(200, 50, 50), DARK = RGB(130, 30, 40), BELLY = RGB(250, 200, 90), HORN = RGB(240, 230, 200);
      const float ox = 88, oy = 66, ph = sinf(t * 0.35f);
      const float tx = ox + 14, ty = oy - 30 - ph * 6;
      GPOLY(DARK, ox - 2, oy - 6, tx, ty, ox + 26, oy - 16 - ph * 3, ox + 22, oy - 6, ox + 14, oy - 4);
      glinec(tx, ty, ox + 26, oy - 16 - ph * 3, RGB(90, 20, 30)); glinec(tx, ty, ox + 22, oy - 6, RGB(90, 20, 30));
      float p[20];
      for (int i = 0; i < 10; i++) { p[2 * i] = ox + 10 + i * 2; p[2 * i + 1] = oy + 4 + 5 * sinf(i * 0.6f + t * 0.3f); }
      gpath(p, 10, RED, 4);
      GPOLY(DARK, p[18], p[19], p[18] + 4, p[19] - 3, p[18] + 3, p[19] + 3);
      gell(ox, oy, 12, 7, RED); gell(ox - 2, oy + 3, 8, 3, BELLY);
      for (float lx : { ox - 7, ox + 6 }) { glinec(lx, oy + 4, lx - 1, oy + 12, RED, 3); gpt(lx - 3, oy + 12, RGB(240, 240, 240)); }
      float nk[16];
      for (int i = 0; i < 8; i++) { nk[2 * i] = ox - 8 - i * 1.2f; nk[2 * i + 1] = oy - 2 - i * 2.4f; }
      gpath(nk, 8, RED, 5);
      const float hx = nk[14], hy = nk[15];
      gell(hx - 4, hy - 1, 5.5f, 4, RED); GPOLY(RED, hx - 8, hy - 2, hx - 14, hy + 1, hx - 8, hy + 3);
      glinec(hx - 2, hy - 4, hx + 3, hy - 10, HORN, 2); glinec(hx, hy - 4, hx + 6, hy - 7, HORN);
      gpt(hx - 6, hy - 2, RGB(255, 230, 80));
      for (int i = 0; i < 5; i++) gpt(ox - 10 + i * 4, oy - 7, DARK);
      lay_outline(RGB(50, 10, 20));
      if (k >= 10 && k < 22) {                          // fire to the upper left
        WdRnd r(t);
        for (int i = 0; i < 40; i++) {
          const float s = r.unit();
          const float x = hx - 14 - s * 34 + (r.unit() * 4 - 2), y = hy + 1 - s * 16 + (r.unit() * 2 - 1) * (2 + s * 6);
          grectc(x, y, x + 1, y + 1, F[min(3, (int)(s * 4))]);
        }
      }
      lay_end();
      break;
    }
    case 5: {                                          // kraken
      lay_begin();
      const uint16_t PUR = RGB(150, 70, 170), SUCK = RGB(240, 170, 220);
      const int wl = 80; const float r = min(1.0f, k / 12.0f);
      for (int i = 0; i < 4; i++) {
        const float bx = 62 + i * 14; float p[20];
        for (int j = 0; j < 10; j++) { const float s = j / 9.0f; p[2 * j] = bx + sinf(s * 3 + t * 0.4f + i) * 4 * s; p[2 * j + 1] = wl - s * (18 + (i % 2) * 6) * r; }
        gpath(p, 10, PUR, 4);
        for (int j = 2; j < 9; j += 2) gpt(p[2 * j] - 1, p[2 * j + 1], SUCK);
        gell(p[18] + 2, p[19], 2.2f, 2, PUR);
      }
      const float hy = wl - 6 * r;
      gell(86, hy, 11, 9, PUR);
      gell(81, hy - 1, 3, 3, RGB(255, 255, 255)); gell(91, hy - 1, 3, 3, RGB(255, 255, 255));
      gpt(81, hy - 1, RGB(20, 20, 30)); gpt(91, hy - 1, RGB(20, 20, 30));
      lay_outline(RGB(50, 20, 60));
      lay_cut_below(wl);
      lay_end();
      break;
    }
    case 6: {                                          // pegasus
      lay_begin();
      const float ox = 82 + sinf(t * 0.25f) * 4, oy = 52 + sinf(t * 0.5f) * 3, ph = sinf(t * 0.9f);
      wd_wing(ox - 4, oy - 5, ph * 0.85f + 0.1f, RGB(214, 206, 250), RGB(170, 160, 230), 22);
      const uint16_t mane[3] = { RGB(200, 170, 245), RGB(250, 160, 210), RGB(180, 140, 240) };
      wd_horse(ox, oy, mane, 3, 2, t, 0);
      wd_wing(ox - 1, oy - 4, ph, RGB(246, 244, 255), RGB(190, 180, 240), 26);
      lay_outline(OUT);
      lay_end();
      break;
    }
    case 7: {                                          // yeti
      lay_begin();
      const uint16_t FUR = RGB(238, 242, 250), SHADE = RGB(200, 210, 230), FACE = RGB(110, 150, 210);
      const float ox = 86, oy = 72, wave = sinf(t * 0.9f) * 0.6f;
      gell(ox, oy, 10, 13, FUR); gell(ox, oy + 3, 7, 8, SHADE);
      for (float lx : { ox - 5, ox + 5 }) gell(lx, oy + 13, 4, 3, FUR);
      glinec(ox + 8, oy - 4, ox + 12, oy + 6, FUR, 4);
      const float ax = ox - 8, ay = oy - 6, hx = ax - 6 - wave * 4, hy = ay - 10 + fabsf(wave) * 3;
      glinec(ax, ay, hx, hy, FUR, 4); gell(hx, hy, 2.5f, 2.5f, FUR);
      gell(ox, oy - 13, 7, 6, FUR);
      gell(ox - 1, oy - 12, 4.5f, 3.5f, FACE);
      gpt(ox - 3, oy - 13, RGB(20, 20, 40)); gpt(ox + 1, oy - 13, RGB(20, 20, 40));
      glinec(ox - 3, oy - 10, ox + 1, oy - 10, RGB(40, 50, 90));
      lay_outline(RGB(60, 70, 100));
      lay_end();
      break;
    }
    case 8: {                                          // jackalope
      lay_begin();
      const uint16_t JBR = RGB(170, 120, 80), LIGHT = RGB(220, 190, 150), AN = RGB(236, 226, 200);
      const float ox = 86, oy = 80 - fabsf(sinf(t * 0.7f)) * 6;
      gell(ox + 7, oy - 1, 3, 3, RGB(250, 250, 250));
      gell(ox, oy, 8, 6, JBR); gell(ox - 3, oy + 2, 4, 3, LIGHT);
      glinec(ox + 4, oy + 4, ox + 9, oy + 6, JBR, 3);
      glinec(ox - 5, oy + 4, ox - 6, oy + 7, JBR, 2);
      gell(ox - 8, oy - 5, 4.5f, 4, JBR);
      gell(ox - 6, oy - 14, 1.6f, 5, JBR, 0.2f); gell(ox - 3, oy - 13, 1.6f, 5, JBR, 0.5f);
      gpt(ox - 10, oy - 6, RGB(30, 20, 20)); gpt(ox - 12, oy - 4, RGB(230, 120, 140));
      GPATH(AN, 1, ox - 9, oy - 8, ox - 12, oy - 16, ox - 14, oy - 19); glinec(ox - 12, oy - 16, ox - 9, oy - 19, AN);
      glinec(ox - 7, oy - 9, ox - 8, oy - 17, AN); glinec(ox - 8, oy - 14, ox - 5, oy - 17, AN);
      lay_outline(RGB(50, 30, 20));
      lay_end();
      break;
    }
    case 9: {                                          // kitsune
      lay_begin();
      const uint16_t ORANGE = RGB(240, 140, 60), ORANGE2 = RGB(250, 160, 80), CREAM = RGB(255, 240, 220);
      const float ox = 82, oy = 78, bx = ox + 5, by = oy + 3;
      const int tails = min(9, 1 + k / 2);
      for (int i = tails - 1; i >= 0; i--) {             // each tail outlined on its own
        float a = 0.2f - i * (2.1f / 8) + sinf(t * 0.4f + i) * 0.05f;
        lay_begin();
        gell(bx + cosf(a) * 12, by + sinf(a) * 12, 8.5f, 2.6f, i % 2 == 0 ? ORANGE : ORANGE2, a);
        gell(bx + cosf(a) * 19.5f, by + sinf(a) * 19.5f, 2.4f, 2.1f, CREAM);
        lay_outline(RGB(120, 60, 20));
        lay_end();
      }
      gell(ox, oy, 6, 7, ORANGE); gell(ox - 2, oy + 2, 3.5f, 4.5f, CREAM);
      for (float lx : { ox - 4, ox - 1 }) glinec(lx, oy + 4, lx, oy + 9, ORANGE, 2);
      const float hx = ox - 4, hy = oy - 10;
      gell(hx, hy, 5, 4.5f, ORANGE);
      GPOLY(ORANGE, hx - 4, hy - 2, hx - 3, hy - 10, hx, hy - 3);
      GPOLY(ORANGE, hx + 1, hy - 3, hx + 4, hy - 10, hx + 5, hy - 2);
      gpt(hx - 3, hy - 6, RGB(250, 200, 200)); gpt(hx + 3, hy - 6, RGB(250, 200, 200));
      GPOLY(CREAM, hx - 4, hy, hx - 10, hy + 2, hx - 4, hy + 4);
      gpt(hx - 10, hy + 2, RGB(30, 20, 20));
      glinec(hx - 3, hy - 1, hx - 1, hy - 1, RGB(40, 20, 20));
      gpt(hx - 2, hy + 4, RGB(230, 60, 60));
      lay_outline(RGB(60, 30, 20));
      for (int i = 0; i < 3; i++) {                     // foxfire
        const float fx = 52 + i * 12 + sinf(t * 0.3f + i * 2) * 3, fy = 30 + cosf(t * 0.4f + i) * 4;
        gell(fx, fy, 2.5f, 3.5f, RGB(120, 220, 255)); gell(fx, fy + 1, 1.2f, 1.8f, RGB(230, 250, 255));
      }
      lay_end();
      break;
    }
    case 10: {                                         // thunderbird
      lay_begin();
      const uint16_t NAVY = RGB(40, 50, 110), RED = RGB(220, 60, 50), YEL = RGB(250, 210, 60);
      const float ox = 84, oy = 46 + sinf(t * 0.5f) * 2, ph = sinf(t * 0.8f);
      for (int side = -1; side <= 1; side += 2) {
        const float tipy = oy - 8 - ph * 12;
        GPOLY(NAVY, ox, oy - 2, ox + side * 30, tipy, ox + side * 26, tipy + 6, ox + side * 8, oy + 6);
        const uint16_t band[3] = { RED, YEL, RED };
        for (int j = 0; j < 3; j++) {
          const float f0 = 0.35f + j * 0.18f, f1 = f0 + 0.1f;
          auto px = [&](float f) { return ox + side * 30 * f; };
          auto py = [&](float f) { return oy - 2 + (tipy - oy + 2) * f; };
          auto qx = [&](float f) { return ox + side * 8 + (side * 26 - side * 8) * f; };
          auto qy = [&](float f) { return oy + 6 + (tipy + 6 - oy - 6) * f; };
          GPOLY(band[j], px(f0), py(f0), px(f1), py(f1), qx(f1), qy(f1), qx(f0), qy(f0));
        }
      }
      GPOLY(NAVY, ox - 4, oy + 6, ox + 4, oy + 6, ox + 6, oy + 16, ox, oy + 13, ox - 6, oy + 16);
      gell(ox, oy + 2, 5, 8, NAVY); gell(ox, oy + 4, 3, 5, RED);
      gell(ox, oy - 8, 4.5f, 4, NAVY);
      GPOLY(YEL, ox - 4, oy - 8, ox - 10, oy - 6, ox - 4, oy - 4);
      gpt(ox - 2, oy - 9, RGB(240, 240, 250));
      GPOLY(RED, ox + 1, oy - 12, ox + 4, oy - 17, ox + 4, oy - 11);
      lay_outline(RGB(15, 15, 40));
      if (t % 8 < 3)
        for (int side = -1; side <= 1; side += 2) {
          float x = ox + side * 28, y = oy - 10 - ph * 12;
          for (int i = 0; i < 4; i++) { const float nx = x + side * 2 + (i % 2 ? 1 : -1) * 2, ny = y + 4; glinec(x, y, nx, ny, RGB(255, 250, 170)); x = nx; y = ny; }
        }
      lay_end();
      break;
    }
    case 11: {                                         // sphinx
      lay_begin();
      const uint16_t SAND = RGB(226, 186, 120), BLUE = RGB(60, 90, 190), GOLD2 = RGB(250, 205, 70);
      const float ox = 86, oy = 80, tail = sinf(t * 0.5f) * 3;
      GPATH(SAND, 2, ox + 12, oy + 3, ox + 18, oy + 1 + tail, ox + 20, oy - 3 + tail);
      gell(ox + 2, oy, 13, 6, SAND);
      gell(ox - 12, oy + 5, 6, 2.5f, SAND);
      gell(ox - 8, oy - 7, 6, 7, SAND);
      const float fx = ox - 9, fy = oy - 11;
      for (int sx = -1; sx <= 1; sx += 2) {
        GPOLY(BLUE, fx + sx * 4, fy - 6, fx + sx * 9, fy + 2, fx + sx * 8, fy + 10, fx + sx * 3, fy + 4);
        for (int i = 0; i < 3; i++) glinec(fx + sx * 5, fy - 2 + i * 4, fx + sx * 8, fy + i * 4, GOLD2);
      }
      GPOLY(BLUE, fx - 6, fy - 5, fx, fy - 9, fx + 6, fy - 5);
      glinec(fx - 5, fy - 6, fx + 5, fy - 6, GOLD2);
      gell(fx, fy, 5.5f, 5, SAND);
      GPOLY(SAND, fx - 5, fy - 3, fx - 4, fy - 9, fx - 1, fy - 4);
      GPOLY(SAND, fx + 1, fy - 4, fx + 4, fy - 9, fx + 5, fy - 3);
      const uint16_t eye = (k >= 14 && t % 6 < 4) ? RGB(120, 230, 255) : RGB(40, 30, 20);
      gpt(fx - 2, fy - 1, eye); gpt(fx + 2, fy - 1, eye);
      gpt(fx, fy + 2, RGB(150, 80, 70));
      lay_outline(RGB(70, 50, 30));
      if (k >= 4 && k < 14) {                           // a riddle
        gell(ox - 19, oy - 28, 7, 6, RGB(255, 255, 255));
        garc(ox - 19, oy - 28, 7.5f, 6.5f, 0, 360, RGB(40, 30, 40));
        const uint16_t Q = RGB(60, 90, 190);          // a tiny "?"
        gput(ox - 20, oy - 31, Q); gput(ox - 19, oy - 32, Q); gput(ox - 18, oy - 31, Q);
        gput(ox - 18, oy - 30, Q); gput(ox - 19, oy - 29, Q); gput(ox - 19, oy - 28, Q); gput(ox - 19, oy - 26, Q);
      }
      lay_end();
      break;
    }
    case 12: {                                         // qilin
      lay_begin();
      const uint16_t JADE = RGB(80, 190, 140), GOLD2 = RGB(250, 210, 90), MANE = RGB(250, 120, 80), CLOUD = RGB(255, 240, 200);
      const float ox = 84, oy = 70 + lroundf(sinf(t * 0.5f)), w = sinf(t * 0.6f) * 2;
      for (int i = 0; i < 4; i++) gell(ox + 11 + i * 2.5f, oy - 1 + i * 2 + w * (i / 3.0f), 2.6f - i * 0.4f, 2.2f - i * 0.3f, MANE);
      for (float lx : { ox - 7, ox - 4, ox + 5, ox + 8 }) { glinec(lx, oy + 3, lx, oy + 11, JADE, 2); gell(lx, oy + 12, 2.5f, 1.3f, CLOUD); }
      gell(ox, oy, 10, 5.5f, JADE);
      for (int i = 0; i < 4; i++) gell(ox - 5 + i * 4, oy + 1, 1.6f, 1.6f, GOLD2);
      GPOLY(JADE, ox - 9, oy - 1, ox - 5, oy - 4, ox - 12, oy - 13, ox - 16, oy - 11);
      const float hy = oy - 14;
      gell(ox - 15, hy, 5, 4, JADE); gell(ox - 20, hy + 2, 3.5f, 2.6f, JADE);
      for (int i = 0; i < 4; i++) gell(ox - 10 + i * 1.6f, hy + 2 + i * 3, 1.6f, 1.4f, MANE);
      GPATH(GOLD2, 1, ox - 14, hy - 3, ox - 12, hy - 9, ox - 10, hy - 11);
      glinec(ox - 12, hy - 7, ox - 15, hy - 9, GOLD2);
      glinec(ox - 22, hy + 1, ox - 26, hy + 3 + w, GOLD2);
      gpt(ox - 16, hy - 1, RGB(30, 30, 30));
      lay_outline(RGB(20, 60, 50));
      for (int i = 0; i < 6; i++) {
        const float a = t * 0.2f + i * 1.05f;
        if ((t + i) % 4 < 2) gstar(ox + cosf(a) * 20, oy - 4 + sinf(a) * 14, 1, RGB(255, 245, 180));
      }
      lay_end();
      break;
    }
  }
}

// ── What there is to find ───────────────────────────────────────────────────
#define WD_N 13
struct WdInfo { const char *name; uint8_t biome; uint8_t ground; uint8_t port_t; };
static const WdInfo WD[WD_N] = {
  { "Unicorn",     WB_GLADE,   62, 30 }, { "Phoenix",     WB_CANYON, 62, 34 }, { "Griffin",   WB_PEAKS,  62, 40 },
  { "Sea serpent", WB_LAKE,    62, 34 }, { "Dragon",      WB_VOLCANO, 62, 44 }, { "Kraken",   WB_SEA,    62, 34 },
  { "Pegasus",     WB_SKY,     70, 30 }, { "Yeti",        WB_SNOW,   62, 30 }, { "Jackalope", WB_MEADOW, 66, 30 },
  { "Kitsune",     WB_TORII,   62, 34 }, { "Thunderbird", WB_STORM,  62, 30 }, { "Sphinx",    WB_RUINS,  62, 40 },
  { "Qilin",       WB_TEMPLE,  62, 30 } };
static const uint32_t WD_TOGETHER[6] = { 4000, 6000, 8000, 10000, 12000, 14000 };   // steps since the pod, for kids
#define WD_REVEAL  14
#define WD_FRAMES  60                                 // 52 of adventure + a short hold on the banner

// Saved with Waldo (NVS "waldo"/"d", and in waldo.ini)
struct WaldoDisc {
  uint32_t magic;          // 'WDS1'
  uint16_t found, shown;   // bit per creature; shown = its adventure has played
  uint32_t best_day;       // most steps in one day
  uint32_t streak;         // daily goal days in a row
  uint32_t streak_day;     // YYYYMMDD the streak was last counted
  uint8_t  snow;           // walked in the snow season
  uint8_t  pad[3];
};
static WaldoDisc wd_s = {};
static bool      wd_loaded = false;
static void wd_save()
{
  Preferences p;
  if (p.begin("waldo", false)) { p.putBytes("d", &wd_s, sizeof(wd_s)); p.end(); }
  waldo_bk_dirty = true;
}
static void wd_load()
{
  if (wd_loaded) return;
  wd_loaded = true;
  Preferences p; bool ok = false;
  if (p.begin("waldo", true)) { ok = p.getBytes("d", &wd_s, sizeof(wd_s)) == sizeof(wd_s); p.end(); }
  if (!ok || wd_s.magic != 0x31534457) { memset(&wd_s, 0, sizeof(wd_s)); wd_s.magic = 0x31534457; }
}
static uint32_t wd_together()
{
  waldo_load();
  const uint32_t l = steps_lifetime();
  return l > waldo_s.start_life ? l - waldo_s.start_life : 0;
}
static uint32_t wd_day_key(time_t t)
{
  struct tm tm; localtime_r(&t, &tm);
  return (uint32_t)(tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}
// Progress towards creature i: done/goal (for the bar) and a short text
static void wd_progress(int i, uint32_t *done, uint32_t *goal)
{
  waldo_life_load();
  switch (i) {
    case 0: case 1: case 2: case 3: case 4: case 5: *done = wd_together(); *goal = waldo_steps_k(WD_TOGETHER[i]); break;
    case 6:  *done = wd_s.best_day;  *goal = waldo_steps_k(6000); break;
    case 7:  *done = wd_s.snow;      *goal = 1; break;
    case 8:  *done = waldo_l.feeds;  *goal = 50; break;
    case 9:  *done = waldo_l.games;  *goal = 10; break;
    case 10: *done = wd_s.streak;    *goal = 7; break;
    case 11: *done = min((uint32_t)5, (uint32_t)waldo_l.knit) + min((uint32_t)5, (uint32_t)waldo_l.drawn)
                   + min((uint32_t)5, (uint32_t)waldo_l.built) + min((uint32_t)5, (uint32_t)waldo_l.reads); *goal = 20; break;
    default: *done = wd_s.streak;    *goal = 30; break;
  }
  if (*done > *goal) *done = *goal;
}
// What earns it, as the banner and the list say it
static void wd_req(int i, char *b, size_t n)
{
  char s[16];
  if (i <= 5) { steps_fmt(s, sizeof(s), waldo_steps_k(WD_TOGETHER[i])); snprintf(b, n, "%s steps together", s); return; }
  switch (i) {
    case 6:  steps_fmt(s, sizeof(s), waldo_steps_k(6000)); snprintf(b, n, "%s steps in one day", s); break;
    case 7:  snprintf(b, n, "A walk in the snow season"); break;
    case 8:  snprintf(b, n, "50 snacks shared"); break;
    case 9:  snprintf(b, n, "10 games played"); break;
    case 10: snprintf(b, n, "Daily goal 7 days in a row"); break;
    case 11: snprintf(b, n, "Every pastime 5 times"); break;
    default: snprintf(b, n, "Daily goal 30 days in a row"); break;
  }
}
static int wd_count() { wd_load(); int n = 0; for (int i = 0; i < WD_N; i++) if (wd_s.found & (1u << i)) n++; return n; }
// The first found creature whose adventure has not played yet (-1: none)
static int wd_pending()
{
  wd_load();
  for (int i = 0; i < WD_N; i++) if ((wd_s.found & (1u << i)) && !(wd_s.shown & (1u << i))) return i;
  return -1;
}
// Every 5 s (waldo_bg_tick): the counters, and anything newly found
static void wd_update()
{
  wd_load(); waldo_life_load();
  bool dirty = false;
  const uint32_t today = steps_today();
  if (today > wd_s.best_day) { wd_s.best_day = today; dirty = true; }
  const time_t now = time(nullptr);
  if (now > 1735689600 && today >= cfg.step_goal) {               // the daily goal: count the streak
    const uint32_t k = wd_day_key(now);
    if (wd_s.streak_day != k) {
      wd_s.streak = (wd_s.streak_day == wd_day_key(now - 86400)) ? wd_s.streak + 1 : 1;
      wd_s.streak_day = k; dirty = true;
    }
  }
  if (!wd_s.snow && waldo_season() == 3 && steps_walking(12000)) { wd_s.snow = 1; dirty = true; }
  if (waldo_stage() >= WS_BABY) {                                  // a pod does not go exploring
    for (int i = 0; i < WD_N; i++) {
      if (wd_s.found & (1u << i)) continue;
      uint32_t d, g; wd_progress(i, &d, &g);
      if (d >= g) {
        wd_s.found |= (1u << i); dirty = true;
        Serial.printf("[WALDO] discovery: %s\n", WD[i].name);
      }
    }
  }
  if (dirty) wd_save();
}

// ── One adventure frame (on the grid) ───────────────────────────────────────
static void wd_frame(int id, int t)
{
  for (int i = 0; i < WG * WG; i++) wl_grid[i] = 0;
  wd_bg(WD[id].biome, t);
  const int x = min(12, -34 + t * 4);
  const int bob = x < 12 ? t % 2 : 0;
  const int base = wl_stage == WS_BABY ? WF_BABY_HAPPY : wl_stage == WS_CHILD ? WF_CHILD_HAPPY : WF_ADULT_HAPPY;
  const int fr = (t >= WD_REVEAL - 2 && t < WD_REVEAL + 14) ? base + 2 : (t % 17 == 16 ? base + 1 : base);
  const int gy = WD[id].ground;
  ghalf(fr, x, gy - bob);
  const int k = t - WD_REVEAL;
  if (k >= -4) {
    if (k < 0)
      for (int i = 0; i < 10; i++) {                  // sparkles gather
        const float a = i * 0.63f + t * 0.4f, r = 18 + k * 3;
        gstar(84 + cosf(a) * r, 64 + sinf(a) * r * 0.7f, 1, RGB(255, 250, 200));
      }
    else wd_creature(id, t, k);
  }
  if (t >= WD_REVEAL - 3 && t < WD_REVEAL + 6) {      // "!"
    const int bx = x + 26, by = gy - 8;
    gell(bx, by, 4, 5, RGB(255, 255, 255));
    garc(bx, by, 4.5f, 5.5f, 0, 360, RGB(40, 30, 40));
    grectc(bx, by - 3, bx, by + 1, RGB(220, 60, 60)); gput(bx, by + 3, RGB(220, 60, 60));
  }
}

// ── Playing an adventure on his screen ──────────────────────────────────────
static int       wl_adv = -1, wl_adv_f = 0;          // the creature playing (-1: none) and its frame
static bool      wl_adv_replay = false;              // from the list: back to the list afterwards
static lv_obj_t *wl_banner = nullptr, *wl_banner_name = nullptr, *wl_banner_req = nullptr;
static void wd_list_open(int focus);
static void waldo_hud_update();

static void wd_adv_start(int id, bool replay)
{
  if (!wd_alloc()) return;
  wl_adv = id; wl_adv_f = 0; wl_adv_replay = replay;
  wl_say_until = 0;
  if (wl_bubble) lv_obj_set_hidden(wl_bubble, true);
  if (wl_need) lv_obj_set_hidden(wl_need, true);
  if (wl_hint_l) { lv_obj_set_hidden(wl_hint_l, true); lv_obj_set_hidden(wl_hint_r, true); }
  if (wl_stats) lv_obj_set_hidden(wl_stats, true);
  Serial.printf("[WALDO] adventure: %s%s\n", WD[id].name, replay ? " (replay)" : "");
}
static void wd_adv_tick()                            // from waldo_render, once a frame
{
  wd_frame(wl_adv, wl_adv_f);
  if (wl_adv_f == WD_REVEAL - 2) waldo_chirp(3, false);
  if (wl_adv_f == WD_REVEAL + 12 && wl_banner) {      // the banner: "<name> found!" and why
    char b[48];
    lv_label_set_text_fmt(wl_banner_name, "%s found!", WD[wl_adv].name);
    wd_req(wl_adv, b, sizeof(b)); lv_label_set_text(wl_banner_req, b);
    lv_obj_set_hidden(wl_banner, false);
    lv_obj_fade_in(wl_banner, 300, 0);
  }
  if (++wl_adv_f < WD_FRAMES) return;
  const int id = wl_adv;
  wl_adv = -1;
  if (wl_banner) lv_obj_set_hidden(wl_banner, true);
  wd_load();
  if (!(wd_s.shown & (1u << id))) { wd_s.shown |= (1u << id); wd_save(); }
  wl_need_shown = -1;                                  // the need bubble and hints come back
  waldo_hud_update();
  waldo_bg_tick(nullptr);                              // the clock's badge goes when nothing is left
  if (wl_adv_replay) { wd_list_open(id); return; }
  const int next = wd_pending();                       // more than one found at once: the next
  if (next >= 0) wd_adv_start(next, false);
}

// ── Portraits for the list (drawn once when it opens) ───────────────────────
static const uint8_t WD_TINT[13][3] = {
  {40, 80, 90}, {220, 120, 80}, {120, 170, 230}, {80, 70, 140}, {60, 30, 60}, {40, 50, 110}, {120, 140, 220},
  {180, 205, 235}, {120, 200, 120}, {50, 40, 90}, {90, 90, 130}, {50, 45, 100}, {150, 200, 180} };
// Draws creature id into buf (size x size, RGB565): its colours in a tinted
// disc when found, a dark silhouette when not. scratch is a WG x WG buffer.
static void wd_portrait(int id, bool found, uint16_t *buf, int size, uint16_t card, uint16_t *scratch)
{
  uint16_t *saved = wl_grid;
  wl_grid = scratch;
  for (int i = 0; i < WG * WG; i++) scratch[i] = WD_KEY;
  const int t = WD[id].port_t;
  wd_creature(id, t, t - WD_REVEAL);
  if (id == 9) for (int i = 0; i < 45 * WG; i++) scratch[i] = WD_KEY;   // the fox, not its foxfire
  wl_grid = saved;
  int x0 = WG, y0 = WG, x1 = -1, y1 = -1;
  for (int y = 0; y < WG; y++) for (int x = 0; x < WG; x++)
    if (scratch[y * WG + x] != WD_KEY) { x0 = min(x0, x); x1 = max(x1, x); y0 = min(y0, y); y1 = max(y1, y); }
  const uint16_t disc = found ? RGB(WD_TINT[id][0], WD_TINT[id][1], WD_TINT[id][2]) : RGB(36, 38, 58);
  const uint16_t sil = RGB(70, 72, 100);
  const int R = size / 2;
  for (int y = 0; y < size; y++) for (int x = 0; x < size; x++)
    buf[y * size + x] = ((x - R + 0.5f) * (x - R + 0.5f) + (y - R + 0.5f) * (y - R + 0.5f) <= R * R) ? disc : card;
  if (x1 < 0) return;
  // Whole cells when it fits (crisp pixels), shrunk to fit when it does not
  const int side = max(x1 - x0, y1 - y0) + 3;
  const float inner = size * 0.84f;
  const float sc = side <= inner ? (float)(int)(inner / side) : inner / side;   // output px per cell
  const float cx = (x0 + x1 + 1) / 2.0f, cy = (y0 + y1 + 1) / 2.0f;
  for (int py = 0; py < size; py++) for (int px = 0; px < size; px++) {
    const int gx = (int)floorf(cx + (px - size / 2.0f) / sc), gy = (int)floorf(cy + (py - size / 2.0f) / sc);
    if ((unsigned)gx >= WG || (unsigned)gy >= WG) continue;
    const uint16_t c = scratch[gy * WG + gx];
    if (c != WD_KEY) buf[py * size + px] = found ? c : sil;
  }
}
static lv_obj_t *wd_canvas(lv_obj_t *parent, int size, uint16_t **buf_out)
{
  uint16_t *buf = (uint16_t *)heap_caps_malloc(size * size * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) return nullptr;
  lv_obj_t *cv = lv_canvas_create(parent);
  lv_canvas_set_buffer(cv, buf, size, size, LV_COLOR_FORMAT_RGB565);
  lv_obj_add_event_cb(cv, [](lv_event_t *e) {
    lv_draw_buf_t *db = lv_canvas_get_draw_buf(lv_event_get_target_obj(e));
    if (db && db->data) heap_caps_free(db->data);
  }, LV_EVENT_DELETE, nullptr);
  lv_obj_set_clickable(cv, false);
  lv_obj_set_event_bubble(cv, true);
  *buf_out = buf;
  return cv;
}

// ── The Discoveries list ────────────────────────────────────────────────────
static lv_obj_t *wd_list = nullptr;                  // the overlay on his screen
static lv_obj_t *wd_card = nullptr;                  // the "not found yet" card
static void wd_list_close()
{
  if (wd_list) { lv_obj_delete(wd_list); wd_list = nullptr; wd_card = nullptr; }
}
static void wd_card_open(int id)
{
  if (!wd_list) return;
  uint16_t *scratch = (uint16_t *)heap_caps_malloc(WG * WG * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!scratch || !wd_alloc()) { if (scratch) heap_caps_free(scratch); return; }
  wd_card = lv_obj_create(wd_list);
  lv_obj_remove_style_all(wd_card);
  lv_obj_set_size(wd_card, 466, 466);
  lv_obj_set_style_bg_color(wd_card, lv_color_make(12, 14, 30), 0);
  lv_obj_set_style_bg_opa(wd_card, LV_OPA_COVER, 0);
  lv_obj_set_clickable(wd_card, true);
  lv_obj_add_event_cb(wd_card, [](lv_event_t *e) {      // a tap or a hold closes it
    const lv_event_code_t c = lv_event_get_code(e);
    if (c != LV_EVENT_CLICKED && c != LV_EVENT_LONG_PRESSED) return;
    if (c == LV_EVENT_CLICKED && touch_was_swipe()) return;
    lv_async_call([](void *) { if (wd_card) { lv_obj_delete(wd_card); wd_card = nullptr; } }, nullptr);
  }, LV_EVENT_ALL, nullptr);
  uint16_t *buf;
  lv_obj_t *cv = wd_canvas(wd_card, 170, &buf);
  if (cv) {
    wd_portrait(id, false, buf, 170, RGB(12, 14, 30), scratch);
    lv_obj_align(cv, LV_ALIGN_TOP_MID, 0, 64);
    lv_obj_t *q = lv_label_create(wd_card);
    lv_label_set_text(q, "?");
    lv_obj_set_style_text_font(q, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(q, lv_color_make(200, 205, 240), 0);
    lv_obj_align(q, LV_ALIGN_TOP_MID, 0, 64 + 85 - 28);
  }
  heap_caps_free(scratch);
  lv_obj_t *l = lv_label_create(wd_card);
  lv_label_set_text(l, "Not found yet");
  lv_obj_set_style_text_font(l, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(l, lv_color_white(), 0);
  lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 250);
  char b[48]; wd_req(id, b, sizeof(b));
  l = lv_label_create(wd_card);
  lv_label_set_text(l, b);
  lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(l, lv_color_make(200, 205, 235), 0);
  lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 290);
  uint32_t d, g; wd_progress(id, &d, &g);
  lv_obj_t *bar = lv_bar_create(wd_card);
  lv_obj_set_size(bar, 240, 12);
  lv_bar_set_range(bar, 0, 1000);
  lv_bar_set_value(bar, g ? (int)((uint64_t)d * 1000 / g) : 0, LV_ANIM_OFF);
  lv_obj_set_style_bg_color(bar, lv_color_make(60, 62, 90), 0);
  lv_obj_set_style_bg_color(bar, lv_color_make(120, 200, 255), LV_PART_INDICATOR);
  lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 322);
  char a[16], c2[16]; steps_fmt(a, sizeof(a), d); steps_fmt(c2, sizeof(c2), g);
  l = lv_label_create(wd_card);
  lv_label_set_text_fmt(l, "%s / %s", a, c2);
  lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(l, lv_color_make(120, 200, 255), 0);
  lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 346);
}
static void wd_row_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (touch_was_swipe()) return;
  static int id; id = (int)(intptr_t)lv_event_get_user_data(e);
  wd_load();
  if (wd_s.found & (1u << id))                        // found: its adventure again, on his screen
    lv_async_call([](void *) { wd_list_close(); wd_adv_start(id, true); }, nullptr);
  else lv_async_call([](void *) { wd_card_open(id); }, nullptr);
}
static void wd_list_hold_cb(lv_event_t *e)            // hold anywhere: back to Waldo
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_t *in = lv_indev_active();
  if (in) lv_indev_wait_release(in);
  lv_async_call([](void *) { wd_list_close(); }, nullptr);
}
static void wd_list_open(int focus)
{
  if (!wl_open || !qs_cont || wd_list) return;
  wd_load();
  uint16_t *scratch = (uint16_t *)heap_caps_malloc(WG * WG * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!scratch || !wd_alloc()) { if (scratch) heap_caps_free(scratch); return; }
  const lv_color_t BG = lv_color_make(12, 14, 30);
  wd_list = lv_obj_create(qs_cont);
  lv_obj_remove_style_all(wd_list);
  lv_obj_set_size(wd_list, 466, 466);
  lv_obj_set_style_bg_color(wd_list, BG, 0);
  lv_obj_set_style_bg_opa(wd_list, LV_OPA_COVER, 0);
  lv_obj_add_event_cb(wd_list, [](lv_event_t *) { wd_list = nullptr; wd_card = nullptr; }, LV_EVENT_DELETE, nullptr);
  const int ROW_W = 330, ROW_H = 72, GAP = 14;
  lv_obj_t *lst = lv_obj_create(wd_list);
  lv_obj_set_size(lst, 466, 466);
  lv_obj_set_pos(lst, 0, 0);
  lv_obj_set_style_bg_opa(lst, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(lst, 0, 0);
  lv_obj_set_style_radius(lst, 0, 0);
  lv_obj_set_style_pad_hor(lst, 0, 0);
  lv_obj_set_style_pad_ver(lst, 466 / 2 - ROW_H / 2, 0);
  lv_obj_set_style_pad_row(lst, GAP, 0);
  lv_obj_set_flex_flow(lst, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(lst, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_scroll_dir(lst, LV_DIR_VER);
  lv_obj_set_scroll_snap_y(lst, LV_SCROLL_SNAP_CENTER);
  lv_obj_set_scrollbar_mode(lst, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_event_cb(lst, wd_list_hold_cb, LV_EVENT_LONG_PRESSED, nullptr);
  lv_obj_add_event_cb(lst, [](lv_event_t *e) { qs_list_fx((lv_obj_t *)lv_event_get_target(e)); }, LV_EVENT_SCROLL, nullptr);
  for (int i = 0; i < WD_N; i++) {
    const bool found = wd_s.found & (1u << i);
    const lv_color_t rc = found ? lv_color_make(44, 48, 92) : lv_color_make(30, 32, 50);
    lv_obj_t *row = lv_obj_create(lst);
    lv_obj_set_size(row, ROW_W, ROW_H);
    lv_obj_set_user_data(row, (void *)(intptr_t)ROW_W);
    lv_obj_set_style_bg_color(row, rc, 0);
    lv_obj_set_style_bg_color(row, lv_color_make(70, 80, 140), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, ROW_H / 2, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    qs_row_focus_style(row);
    lv_obj_set_style_border_color(row, lv_color_make(255, 215, 90), 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_add_event_cb(row, wd_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    lv_obj_add_event_cb(row, wd_list_hold_cb, LV_EVENT_LONG_PRESSED, nullptr);
    uint16_t *buf;
    lv_obj_t *cv = wd_canvas(row, 56, &buf);
    if (cv) {
      const lv_color32_t c32 = lv_color_to_32(rc, LV_OPA_COVER);
      wd_portrait(i, found, buf, 56, RGB(c32.red, c32.green, c32.blue), scratch);
      lv_obj_align(cv, LV_ALIGN_LEFT_MID, 8, 0);
      if (!found) {
        lv_obj_t *q = lv_label_create(row);
        lv_label_set_text(q, "?");
        lv_obj_set_style_text_color(q, lv_color_make(200, 205, 240), 0);
        lv_obj_set_style_text_font(q, &lv_font_montserrat_24, 0);
        lv_obj_align(q, LV_ALIGN_LEFT_MID, 8 + 28 - 7, 0);
      }
    }
    lv_obj_t *nm = lv_label_create(row);
    lv_label_set_text(nm, found ? WD[i].name : "???");
    lv_obj_set_style_text_font(nm, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(nm, found ? lv_color_make(255, 235, 170) : lv_color_make(170, 175, 210), 0);
    lv_obj_align(nm, LV_ALIGN_LEFT_MID, 76, -13);
    if (found) {
      char b[48]; wd_req(i, b, sizeof(b));
      lv_obj_t *s = lv_label_create(row);
      lv_label_set_text(s, b);
      lv_obj_set_style_text_font(s, &lv_font_montserrat_14, 0);
      lv_obj_set_style_text_color(s, lv_color_make(205, 210, 235), 0);
      lv_obj_align(s, LV_ALIGN_LEFT_MID, 76, 15);
    } else {
      uint32_t d, g; wd_progress(i, &d, &g);
      lv_obj_t *bar = lv_bar_create(row);
      lv_obj_set_size(bar, 110, 8);
      lv_bar_set_range(bar, 0, 1000);
      lv_bar_set_value(bar, g ? (int)((uint64_t)d * 1000 / g) : 0, LV_ANIM_OFF);
      lv_obj_set_style_bg_color(bar, lv_color_make(60, 62, 90), 0);
      lv_obj_set_style_bg_color(bar, lv_color_make(120, 200, 255), LV_PART_INDICATOR);
      lv_obj_align(bar, LV_ALIGN_LEFT_MID, 76, 15);
      char a[16], c2[16];
      if (g >= 1000) snprintf(a, sizeof(a), "%lu.%luk", (unsigned long)(d / 1000), (unsigned long)(d % 1000 / 100));
      else snprintf(a, sizeof(a), "%lu", (unsigned long)d);
      if (g >= 1000) snprintf(c2, sizeof(c2), "%luk", (unsigned long)(g / 1000)); else snprintf(c2, sizeof(c2), "%lu", (unsigned long)g);
      lv_obj_t *s = lv_label_create(row);
      lv_label_set_text_fmt(s, "%s / %s", a, c2);
      lv_obj_set_style_text_font(s, &lv_font_montserrat_14, 0);
      lv_obj_set_style_text_color(s, lv_color_make(120, 200, 255), 0);
      lv_obj_align(s, LV_ALIGN_LEFT_MID, 76 + 118, 15);
    }
  }
  heap_caps_free(scratch);
  lv_obj_t *title = lv_label_create(wd_list);               // over the rows, in the narrow top
  lv_label_set_text_fmt(title, "Discoveries\n#ffd75a %d of %d found#", wd_count(), WD_N);
  lv_label_set_recolor(title, true);
  lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(title, lv_color_white(), 0);
  lv_obj_set_style_bg_color(title, BG, 0);
  lv_obj_set_style_bg_opa(title, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_hor(title, 20, 0);
  lv_obj_set_style_pad_ver(title, 6, 0);
  lv_obj_set_style_radius(title, 20, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 22);
  lv_obj_update_layout(lst);
  if (focus < 0) focus = 0;
  lv_obj_scroll_to_y(lst, focus * (ROW_H + GAP), LV_ANIM_OFF);
  lv_obj_update_layout(lst);
  qs_list_fx(lst);
}
