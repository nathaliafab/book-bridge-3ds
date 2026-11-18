#include "minitest.h"

#include <stdint.h>
#include <stdlib.h>

#include "qr.h"

/* A real QR code (version 2, "http://10.0.0.45:54321"), '#' = dark module. */
static const char *const MATRIX[25] = {
    "#######...#....##.#######",
    "#.....#..#...###..#.....#",
    "#.###.#.#..#...##.#.###.#",
    "#.###.#..#..#...#.#.###.#",
    "#.###.#..#..#..##.#.###.#",
    "#.....#...#######.#.....#",
    "#######.#.#.#.#.#.#######",
    "........#..#.#.##........",
    "###.#####...###..##...#..",
    "..####.#.#.####..###....#",
    "..#.#.#...#####.##..#.###",
    "....##...##.########...#.",
    ".###.##...##.##...##.#.##",
    ".##.#..#####.##...##.#..#",
    "#...#.##.....##.#.###.###",
    ".#.#.....###.#..##.#.#.#.",
    "#.#.#.#..#..##########...",
    "........#.#######...#####",
    "#######.#..##.###.#.#..##",
    "#.....#.###.#####...##.##",
    "#.###.#.####..#.#####..##",
    "#.###.#..#.#...#.#..#.#..",
    "#.###.#.#....#..#...##..#",
    "#.....#.##.#....#.#.##.#.",
    "#######.#.#.#...#..#...##",
};
#define MODULES 25
#define SCALE 6
#define QUIET 4
#define SIZE ((MODULES + 2 * QUIET) * SCALE)

static void draw(uint16_t *px)
{
    for (int i = 0; i < SIZE * SIZE; i++) px[i] = 0xFFFF; /* white */
    for (int y = 0; y < MODULES; y++)
        for (int x = 0; x < MODULES; x++)
            if (MATRIX[y][x] == '#')
                for (int dy = 0; dy < SCALE; dy++)
                    for (int dx = 0; dx < SCALE; dx++)
                        px[((y + QUIET) * SCALE + dy) * SIZE + (x + QUIET) * SCALE + dx] = 0x0000;
}

static void test_scan(void)
{
    uint16_t *px = malloc((size_t)SIZE * SIZE * sizeof *px);
    CHECK(px != NULL);
    bb_qr *q = bb_qr_new(SIZE, SIZE);
    CHECK(q != NULL);
    char text[64] = "";
    draw(px);
    CHECK(bb_qr_scan_rgb565(q, px, text, sizeof text));
    CHECK_STR(text, "http://10.0.0.45:54321");

    char small[8];
    CHECK(bb_qr_scan_rgb565(q, px, small, sizeof small)); /* output is cut, still terminated */
    CHECK_STR(small, "http://");

    for (int i = 0; i < SIZE * SIZE; i++) px[i] = 0xFFFF; /* a blank frame has no code */
    CHECK(!bb_qr_scan_rgb565(q, px, text, sizeof text));
    for (int i = 0; i < SIZE * SIZE; i++) px[i] = (uint16_t)(i * 2654435761u >> 7); /* noise */
    CHECK(!bb_qr_scan_rgb565(q, px, text, sizeof text));

    draw(px); /* the same scanner can be reused for the next frame */
    CHECK(bb_qr_scan_rgb565(q, px, text, sizeof text));
    CHECK(!bb_qr_scan_rgb565(NULL, px, text, sizeof text));
    CHECK(bb_qr_new(0, 10) == NULL);
    bb_qr_free(q);
    bb_qr_free(NULL);
    free(px);
}

int main(void)
{
    RUN(test_scan);
    return TEST_RESULT();
}
