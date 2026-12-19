#include "animation.h"

#include <math.h>
#include <string.h>

enum {
    CenterX = CHARGE_WIDTH / 2, CenterY = CHARGE_HEIGHT / 2,
    Radius = 210, Ball = 12,
    Ink = 0xe5eff2, Accent = 0x74deeb, Steel = 0x81989f,
    Ring = 0xa7bcc2, Unlit = 0x24383e, Socket = 0x0b181c
};

typedef struct {
    uint32_t *pixels;
    unsigned stride;
} Screen;

typedef struct {
    float x, y;
} Point;

static uint32_t Mix(uint32_t a, uint32_t b, unsigned weight)
{
    unsigned inverse = 256 - weight;
    uint32_t rb = (a & 0xff00ff) * inverse + (b & 0xff00ff) * weight;
    uint32_t g = (a & 0x00ff00) * inverse + (b & 0x00ff00) * weight;
    return ((rb & 0xff00ff00) | (g & 0x00ff0000)) >> 8;
}

static void Paint(uint32_t *pixel, uint32_t color, float opacity)
{
    if (opacity >= 1)
        *pixel = color;
    else if (opacity > 0)
        *pixel = Mix(*pixel, color, (unsigned)(opacity * 256));
}

/* All paths fit the fixed panel. Negative x denotes a new contour or the
 * end of the path. Four subscanlines and even-odd filling preserve the
 * chamfered outlines in the preview without a font or a second framebuffer. */
#define MOVE {-1, 0}
#define END  {-2, 0}
enum { MaxPoints = 33, PercentSign = 10, Dash };

static const Point glyphs[][MaxPoints] = {
    {{9,0},{33,0},{42,9},{42,59},{33,68},{9,68},{0,59},{0,9},
     MOVE,{12,8},{9,11},{9,57},{12,60},{30,60},{33,57},{33,11},{30,8},END},
    {{0,10},{12,0},{20,0},{20,68},{11,68},{11,11},{0,20},END},
    {{0,9},{9,0},{33,0},{42,9},{42,30},{33,39},{12,39},{9,42},{9,60},{42,60},
     {42,68},{0,68},{0,40},{9,31},{30,31},{33,28},{33,11},{30,8},{12,8},
     {9,11},{9,18},{0,18},END},
    {{0,0},{33,0},{42,9},{42,28},{36,34},{42,40},{42,59},{33,68},{0,68},{0,60},
     {30,60},{33,57},{33,41},{30,38},{10,38},{10,30},{30,30},{33,27},{33,11},
     {30,8},{0,8},END},
    {{29,0},{38,0},{38,44},{45,44},{45,52},{38,52},{38,68},{29,68},{29,52},
     {0,52},{0,43},MOVE,{29,15},{10,44},{29,44},END},
    {{0,0},{41,0},{41,8},{9,8},{9,28},{33,28},{42,37},{42,59},{33,68},{0,68},
     {0,60},{30,60},{33,57},{33,39},{30,36},{0,36},END},
    {{9,0},{38,0},{38,8},{12,8},{9,11},{9,29},{33,29},{42,38},{42,59},
     {33,68},{9,68},{0,59},{0,9},MOVE,{9,37},{9,57},{12,60},{30,60},
     {33,57},{33,40},{30,37},END},
    {{0,0},{42,0},{42,9},{17,68},{7,68},{33,8},{0,8},END},
    {{9,0},{33,0},{42,9},{42,28},{36,34},{42,40},{42,59},{33,68},{9,68},
     {0,59},{0,40},{6,34},{0,28},{0,9},MOVE,{12,8},{9,11},{9,27},{12,30},
     {30,30},{33,27},{33,11},{30,8},MOVE,{12,38},{9,41},{9,57},{12,60},
     {30,60},{33,57},{33,41},{30,38},END},
    {{9,0},{33,0},{42,9},{42,59},{33,68},{4,68},{4,60},{30,60},{33,57},
     {33,39},{9,39},{0,30},{0,9},MOVE,{12,8},{9,11},{9,28},{12,31},
     {33,31},{33,11},{30,8},END},
    {{3,0},{9,0},{12,3},{12,10},{9,13},{3,13},{0,10},{0,3},MOVE,{4,3},
     {4,10},{8,10},{8,3},MOVE,{20,0},{24,0},{5,27},{1,27},MOVE,{16,14},
     {22,14},{25,17},{25,24},{22,27},{16,27},{13,24},{13,17},MOVE,
     {17,17},{17,24},{21,24},{21,17},END},
    {{2,30},{40,30},{40,38},{2,38},END}
};

static void Fill(Screen screen, const Point *path, float ox, float oy, float scale,
                 uint32_t color, uint32_t background)
{
    int left = CHARGE_WIDTH, right = 0, top = CHARGE_HEIGHT, bottom = 0;
    for (const Point *p = path; p->x != -2; ++p) {
        if (p->x < 0) continue;
        int x = (int)(ox + scale * p->x), y = (int)(oy + scale * p->y);
        if (x < left) left = x;
        if (x >= right) right = x + 1;
        if (y < top) top = y;
        if (y >= bottom) bottom = y + 1;
    }

    for (int y = top; y < bottom; ++y) {
        uint8_t coverage[CHARGE_WIDTH];
        memset(coverage + left, 0, right - left);
        for (int s = 0; s < 4; ++s) {
            float line = (y + (s + .5f) * .25f - oy) / scale;
            int hits[MaxPoints], count = 0;
            const Point *start = path;
            for (const Point *p = path; p->x != -2; ++p) {
                if (p->x < 0) {
                    start = p + 1;
                    continue;
                }
                const Point *q = p[1].x < 0 ? start : p + 1;
                if ((p->y > line) == (q->y > line)) continue;
                float x = p->x + (q->x - p->x) * (line - p->y) / (q->y - p->y);
                int hit = (int)((ox + scale * x) * 4 + .5f);
                int i = count++;
                while (i && hits[i - 1] > hit) {
                    hits[i] = hits[i - 1];
                    --i;
                }
                hits[i] = hit;
            }
            for (int i = 1; i < count; i += 2)
                for (int x = hits[i - 1]; x < hits[i]; ++x)
                    ++coverage[x / 4];
        }
        uint32_t *row = screen.pixels + y * screen.stride;
        for (int x = left; x < right; ++x)
            if (coverage[x])
                row[x] = Mix(background, color, coverage[x] * 16);
    }
}

static Point Port(Screen screen)
{
    /* The left edge stays aligned with the physical connector. */
    const float left = 28, scale = 1.8f, cx = left + 38 * scale;
    static const Point border[] = {{0,0},{0,41.4f},{13.6f,55},{62.4f,55},
                                    {76,41.4f},{76,0},END};
    static const Point inside[] = {{2,0},{2,40.6f},{14.4f,53},{61.6f,53},
                                    {74,40.6f},{74,0},END};
    static const Point bolt[] = {{11,0},{23,0},{14,14},{22,14},
                                  {4,35},{9,21},{0,21},END};
    Fill(screen, border, left, 0, scale, Steel, 0);
    Fill(screen, inside, left, 0, scale, Socket, Steel);
    const float boltScale = .87f * scale;
    Fill(screen, bolt, cx - 12 * boltScale, 25 * scale - 17 * boltScale,
         boltScale, Accent, Socket);
    const int bottom = lroundf(57 * scale);
    const int x0 = lroundf(cx - 18 * scale), x1 = lroundf(cx + 18 * scale);
    for (int y = bottom - lroundf(4 * scale); y < bottom; ++y)
        for (int x = x0; x < x1; ++x)
            screen.pixels[y * screen.stride + x] = Accent;
    /* Keep the same overlap between the outlet and the unscaled bead. */
    return (Point){cx, bottom + 7};
}

static int Advance(int digit)
{
    return digit == 1 ? 29 : 51;
}

static void Readout(Screen screen, int percent)
{
    const float scale = 1.65f;
    int digits[3] = {Dash, Dash};
    int count = 2;
    if (percent >= 0) {
        count = 0;
        do {
            digits[count++] = percent % 10;
            percent /= 10;
        } while (percent);
    }

    int width = 25;
    for (int i = 0; i < count; ++i)
        width += Advance(digits[i]);
    float x = CenterX - scale * width * .5f;
    for (int i = count - 1; i >= 0; --i) {
        Fill(screen, glyphs[digits[i]], x, CenterY - 36 * scale, scale, Ink, 0);
        x += Advance(digits[i]) * scale;
    }
    Fill(screen, glyphs[PercentSign], x, CenterY + 5 * scale, scale, Ink, 0);
}

static void Gauge(Screen screen, int percent)
{
    /* Visit only the 2.5 px stroke and its antialiased edges, mirrored
     * across both axes. The origin lies between four pixel centers. */
    const float outer = Radius + 1.75f, inner = Radius - 1.75f;
    for (int y = 0; y + .5f < outer; ++y) {
        float yy = (y + .5f) * (y + .5f);
        int x0 = yy < inner * inner ? (int)sqrtf(inner * inner - yy) : 0;
        int x1 = (int)sqrtf(outer * outer - yy);
        uint32_t *upper = screen.pixels + (CenterY - y - 1) * screen.stride + CenterX;
        uint32_t *lower = screen.pixels + (CenterY + y) * screen.stride + CenterX;
        for (int x = x0; x <= x1; ++x) {
            float r = sqrtf((x + .5f) * (x + .5f) + yy);
            float opacity = 1.75f - fabsf(r - Radius);
            if (opacity <= 0) continue;
            uint32_t color = opacity >= 1 ? Ring : Mix(0, Ring, (unsigned)(opacity * 256));
            upper[x] = upper[-1-x] = lower[x] = lower[-1-x] = color;
        }
    }

    /* Rotate a unit radius clockwise by 3.6 degrees per tick. */
    const float c = .9980267284f, s = .0627905195f;
    float nx = 0, ny = -1;
    for (int i = 0; i < 100; ++i) {
        float reach = i % 10 == 0 ? 173 : 181;
        Point tick[] = {
            {CenterX + 194*nx + 2*ny, CenterY + 194*ny - 2*nx},
            {CenterX + 194*nx - 2*ny, CenterY + 194*ny + 2*nx},
            {CenterX + reach*nx - 2*ny, CenterY + reach*ny + 2*nx},
            {CenterX + reach*nx + 2*ny, CenterY + reach*ny - 2*nx}, END
        };
        Fill(screen, tick, 0, 0, 1, i < percent ? Accent : Unlit, 0);
        float next = c * nx - s * ny;
        ny = s * nx + c * ny;
        nx = next;
    }
    Readout(screen, percent);
}

static float Smooth(float t)
{
    return t * t * (3 - 2*t);
}

static void Bead(Screen screen, float cx, float cy, float radius)
{
    if (radius <= 0) return;
    for (int y = (int)(cy - radius - 1); y <= cy + radius; ++y) {
        for (int x = (int)(cx - radius - 1); x <= cx + radius; ++x) {
            float dx = x + .5f - cx, dy = y + .5f - cy;
            float opacity = radius + .5f - sqrtf(dx*dx + dy*dy);
            if (opacity <= 0) continue;

            /* The gradient's two circles have different centers. Solve
             * their interpolation at this pixel, relative to the highlight. */
            float u = dx / radius + .34f, v = dy / radius + .4f;
            float dot = .34f * u + .4f * v;
            const float k = 1 - .34f*.34f - .4f*.4f;
            float t = (sqrtf(dot*dot + k*(u*u + v*v)) - dot) / k;
            uint32_t color = t >= 1 ? 0x4eafc2 :
                t < .64f ? Mix(0xf5ffff, 0x9aebf4, (unsigned)(t * (256/.64f))) :
                Mix(0x9aebf4, 0x4eafc2, (unsigned)((t - .64f) * (256/.36f)));
            Paint(screen.pixels + y * screen.stride + x, color, opacity);
        }
    }
}

static void Absorb(Screen screen, float nx, float ny, float t)
{
    /* The contact normal stays fixed throughout the 180 ms compression.
     * The bright arc ends 0.13 radians either side of the contact point. */
    const float arcX = Radius * .991561894f, arcY = Radius * .129634143f;
    float u = 1 - t, thickness = Ball * u*u*u*u*u, height = Ball * (1 + t);
    float opacity = 1 - Smooth(t);
    int cx = (int)(CenterX + Radius * nx), cy = (int)(CenterY + Radius * ny);
    for (int y = cy - 31; y <= cy + 31; ++y) {
        for (int x = cx - 31; x <= cx + 31; ++x) {
            uint32_t *pixel = screen.pixels + y * screen.stride + x;
            float dx = x + .5f - CenterX, dy = y + .5f - CenterY;
            float along = nx * dx + ny * dy;
            float across = fabsf(ny * dx - nx * dy);
            if (across < height) {
                float v = across / height;
                float half = thickness * sqrtf(1 - v*v);
                float alpha = half + .5f - fabsf(along - Radius - thickness);
                if (alpha > half * 2) alpha = half * 2;
                Paint(pixel, Accent, opacity * (alpha > 1 ? 1 : alpha));
            }
            float d = across <= arcY ? fabsf(sqrtf(dx*dx + dy*dy) - Radius) :
                sqrtf((along-arcX)*(along-arcX) + (across-arcY)*(across-arcY));
            Paint(pixel, 0xcbfaff, opacity * (d < 2 ? 1 : 3 - d));
        }
    }
}

static void Flight(Screen screen, Point source, float lateral, float age, bool first)
{
    /* Match the preview's 120 Hz integration independently of frame rate.
     * Only active flights are evaluated, so a redraw needs no path cache. */
    const float step = 1.f / 120, contact = Radius + Ball;
    float x = source.x - CenterX, y = source.y - CenterY;
    const float start2 = x*x + y*y;
    float r = sqrtf(start2);
    float vx = (-x * 95 - y * lateral) / r;
    float vy = (-y * 95 + x * lateral) / r;
    float sample = age * 120;
    for (int i = 0; i <= sample; ++i) {
        float a = 148 * start2 * step / (r*r*r);
        vx -= x * a;
        vy -= y * a;
        float dx = vx * step, dy = vy * step;
        float next = sqrtf((x+dx)*(x+dx) + (y+dy)*(y+dy));
        if (next <= contact) {
            float fraction = (r - contact) / (r - next);
            float t = (sample - i - fraction) * step / .18f;
            if (t >= 0) {
                if (t < 1) {
                    x += dx * fraction;
                    y += dy * fraction;
                    r = sqrtf(x*x + y*y);
                    Absorb(screen, x/r, y/r, t);
                }
                return;
            }
        }
        if (sample - i < 1) {
            float size = first || age >= .1f ? Ball : Ball * Smooth(age * 10);
            Bead(screen, CenterX + x + dx * (sample-i), CenterY + y + dy * (sample-i), size);
            return;
        }
        x += dx;
        y += dy;
        r = next;
    }
}

void DrawChargeFrame(uint32_t *pixels, unsigned pitch_bytes, uint64_t elapsed_ms,
                     int percent, bool charging)
{
    static const int impulses[] = {16,127,-78,67,-28,146,-103,35,92,
                                  -53,111,-11,51,-90,138,2,-65,80};
    if (!pixels || pitch_bytes < CHARGE_WIDTH * sizeof(*pixels) ||
        pitch_bytes % sizeof(*pixels)) return;
    Screen screen = {pixels, pitch_bytes / sizeof(*pixels)};
    for (int y = 0; y < CHARGE_HEIGHT; ++y)
        memset(pixels + y * screen.stride, 0, CHARGE_WIDTH * sizeof(*pixels));
    Point source = Port(screen);
    Gauge(screen, percent > 100 ? 100 : percent);
    if (!charging) return;

    /* One launch per 1,000 thirds of a millisecond, with 18 impulses per
     * cycle. Do not show the previous cycle's flights on cold start. */
    unsigned phase = (unsigned)(elapsed_ms % 6000) * 3;
    for (unsigned i = 0; i < sizeof(impulses) / sizeof(impulses[0]); ++i) {
        unsigned launch = i * 1000;
        if (elapsed_ms < (launch + 2) / 3) break;
        unsigned age = (phase + 18000 - launch) % 18000;
        if (age < 6000) /* All 18 flights, including absorption, end within 2 s. */
            Flight(screen, source, impulses[i], age / 3000.f, i == 0 && elapsed_ms < 6000);
    }
}
