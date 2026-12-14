/* SPDX-License-Identifier: BSD-2-Clause OR GPL-2.0-or-later */
#ifndef EPASS_BOOT_CONSOLE_H
#define EPASS_BOOT_CONSOLE_H

#define BOOT_LOG_ADDR 0x43a00000UL
#define BOOT_LOG_PIXELS 0x43a01000UL
#define BOOT_LOG_STRIDE 720
#define BOOT_LOG_TOP 78
#define BOOT_LOG_HEIGHT 22
#define BOOT_LOG_ROWS 51
#define BOOT_LOG_COLS 56
#define BOOT_LOG_LINE (BOOT_LOG_HEIGHT * BOOT_LOG_STRIDE)

/* srgn,boot-console-v1 identifies this layout in the reserved C8 allocation. */
struct boot_console {
    unsigned char row, col, fg, bg, carriage_return;
    unsigned char glyph[94][5];
};

static inline int boot_console_valid(const struct boot_console *con)
{
    return (con->row < BOOT_LOG_ROWS || (con->row == BOOT_LOG_ROWS && !con->col)) &&
           con->col <= BOOT_LOG_COLS &&
           con->fg != con->bg;
}

/* Return the first touched text row, or BOOT_LOG_ROWS for a cursor-only move. */
static inline unsigned boot_console_put(struct boot_console *con,
                                        unsigned char *pixels, unsigned char ch)
{
    unsigned first = BOOT_LOG_ROWS;
    if (ch == '\r') {
        con->carriage_return = 1;
        return first;
    }
    if (ch != '\n' && ch != '\t' && (ch < ' ' || ch > '~'))
        return first;
    if (con->carriage_return && ch != '\n')
        con->col = 0;
    con->carriage_return = 0;
    if (ch != '\n' && con->col == BOOT_LOG_COLS) {
        con->col = 0;
        ++con->row;
    }
    pixels += BOOT_LOG_TOP * BOOT_LOG_STRIDE;
    if (con->row == BOOT_LOG_ROWS) {
        BOOT_LOG_MOVE(pixels, pixels + BOOT_LOG_LINE, (BOOT_LOG_ROWS - 1) * BOOT_LOG_LINE);
        --con->row;
        first = 0;
    } else {
        first = con->row;
    }
    unsigned char *line = pixels + con->row * BOOT_LOG_LINE;
    if (!con->col)
        BOOT_LOG_FILL(line, con->bg, BOOT_LOG_LINE);
    if (ch == '\n') {
        ++con->row;
        con->col = 0;
        return first;
    }
    if (ch == '\t') {
        con->col = (con->col + 8) & ~7u;
        return first;
    }
    line += 24 + 12 * con->col++;
    if (ch != ' ') {
        const unsigned char *glyph = con->glyph[ch - '!'];
        for (unsigned y = 0; y < 14; ++y) {
            for (unsigned x = 0; x < 5; ++x)
                if (glyph[x] & (1u << (y / 2)))
                    line[2 * x] = line[2 * x + 1] = con->fg;
            line += BOOT_LOG_STRIDE;
        }
    }
    return first;
}
#endif
