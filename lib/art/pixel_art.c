/*
 * lib/art/pixel_art.c - The desktops' icons. See pixel_art.h.
 */
#include "lib/art/pixel_art.h"

/* clang-format off */
const char *const ART_TERMINAL[16] = {
    "................",
    ".dddddddddddddd.",
    ".dkkkkkkkkkkkkd.",
    ".dkGkkkkkkkkkkd.",
    ".dkkGkkkkkkkkkd.",
    ".dkkkGkkkkkkkkd.",
    ".dkkGkkkkkkkkkd.",
    ".dkGkkkGGGGkkkd.",
    ".dkkkkkkkkkkkkd.",
    ".dkkkkkkkkkkkkd.",
    ".dddddddddddddd.",
    "......dggd......",
    ".....ddggdd.....",
    "...gggggggggg...",
    "...dddddddddd...",
    "................",
};
const char *const ART_FILES[16] = {
    "................",
    "................",
    "..nnnnn.........",
    ".nooooon........",
    ".noooooonnnnnnn.",
    ".nooooooooooooon",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nyyyyyyyyyyyyyn",
    ".nnnnnnnnnnnnnnn",
    "................",
    "................",
};
const char *const ART_EDITOR[16] = {
    "................",
    "...ddddddddd....",
    "...dwwwwwwwdd...",
    "...dwwwwwwwwdd..",
    "...dwbbbbbwwwd..",
    "...dwwwwwwwwwd..",
    "...dwbbbbbbbwd..",
    "...dwwwwwwwwwd..",
    "...dwbbbbbbwwd..",
    "...dwwwwwwwwwd..",
    "...dwbbbbbbbwd..",
    "...dwwwwwwwwwd..",
    "...dwbbbbwwwwd..",
    "...dwwwwwwwwwd..",
    "...ddddddddddd..",
    "................",
};
const char *const ART_SHEETS[16] = {
    "................",
    ".GGGGGGGGGGGGGG.",
    ".GGGGGGGGGGGGGG.",
    ".GwwwGwwwwGwwwG.",
    ".GwwwGwwwwGwwwG.",
    ".GGGGGGGGGGGGGG.",
    ".GwwwGllllGwwwG.",
    ".GwwwGllllGwwwG.",
    ".GGGGGGGGGGGGGG.",
    ".GwwwGwwwwGwwwG.",
    ".GwwwGwwwwGwwwG.",
    ".GGGGGGGGGGGGGG.",
    ".GwwwGwwwwGlllG.",
    ".GwwwGwwwwGlllG.",
    ".GGGGGGGGGGGGGG.",
    "................",
};
const char *const ART_SYSTEM[16] = {
    "................",
    "................",
    "...y.y.y.y.y....",
    "..ddddddddddd...",
    ".ydkkkkkkkkkdy..",
    "..dkccccccckd...",
    ".ydkcwwwwwckdy..",
    "..dkcwwwwwckd...",
    ".ydkcwwwwwckdy..",
    "..dkcwwwwwckd...",
    ".ydkccccccckdy..",
    "..dkkkkkkkkkd...",
    "..ddddddddddd...",
    "...y.y.y.y.y....",
    "................",
    "................",
};
const char *const ART_NETWORK[16] = {
    "................",
    ".....dddddd.....",
    "...ddBbBBbBdd...",
    "..dbBbbBBbbBbd..",
    "..dBBBBBBBBBBd..",
    ".dbbBbbBBbbBbbd.",
    ".dbBbbbBBbbbBbd.",
    ".dBBBBBBBBBBBBd.",
    ".dBBBBBBBBBBBBd.",
    ".dbBbbbBBbbbBbd.",
    ".dbbBbbBBbbBbbd.",
    "..dBBBBBBBBBBd..",
    "..dbBbbBBbbBbd..",
    "...ddBbBBbBdd...",
    ".....dddddd.....",
    "................",
};
const char *const ART_CALENDAR[16] = {
    "................",
    "...d......d.....",
    ".rrdrrrrrrdrrrr.",
    ".rrrrrrrrrrrrrr.",
    ".rrrrrrrrrrrrrr.",
    ".wwwwwwwwwwwwww.",
    ".wkwkwkwkwkwkww.",
    ".wwwwwwwwwwwwww.",
    ".wkwkwkwkwkwkww.",
    ".wwwwwwwwwwwwww.",
    ".wkwkwkwrrwkwww.",
    ".wwwwwwwrrwwwww.",
    ".wkwkwkwkwkwwww.",
    ".wwwwwwwwwwwwww.",
    ".gggggggggggggg.",
    "................",
};
const char *const ART_CALCULATOR[16] = {
    "................",
    "..dddddddddddd..",
    "..dggggggggggd..",
    "..dgggggggkggd..",
    "..dggggggggggd..",
    "..dddddddddddd..",
    "..dwwdwwdwwrrd..",
    "..dwwdwwdwwrrd..",
    "..dddddddddddd..",
    "..dwwdwwdwwrrd..",
    "..dwwdwwdwwrrd..",
    "..dddddddddddd..",
    "..dwwdwwdwwrrd..",
    "..dwwdwwdwwrrd..",
    "..dddddddddddd..",
    "................",
};
const char *const ART_STARFALL[16] = {
    "................",
    ".......oo....w..",
    "......oyyo......",
    "......oyyo......",
    ".....oyyyyo.....",
    "ooooooyyyyoooooo",
    "oyyyyyyyyyyyyyyo",
    ".oyyyyyyyyyyyyo.",
    "..oyyyyyyyyyyo..",
    "...oyyyyyyyyo...",
    "...oyyyyyyyyo...",
    "..oyyyyooyyyyo..",
    "..oyyyo..oyyyo..",
    ".oyyo......oyyo.",
    ".ooo........ooo.",
    "................",
};
const char *const ART_WORM[16] = {
    "................",
    "................",
    "..........GGG...",
    ".........GlllG..",
    "........GlllkkG.",
    "........GllllllG",
    "........GllGGGG.",
    "..GGGG..GllG....",
    ".GllllG.GllG....",
    "GllGGllGGllG....",
    "GllG.GlllllG....",
    "GllG..GlllG.....",
    ".GlG...GGG......",
    "..GlG...........",
    "...GG...........",
    "................",
};
const char *const ART_LIFE[16] = {
    "................",
    ".ddd.ddd.lll.ddd",
    ".ddd.ddd.lll.ddd",
    ".ddd.ddd.lll.ddd",
    "................",
    ".lll.ddd.lll.ddd",
    ".lll.ddd.lll.ddd",
    ".lll.ddd.lll.ddd",
    "................",
    ".ddd.lll.lll.ddd",
    ".ddd.lll.lll.ddd",
    ".ddd.lll.lll.ddd",
    "................",
    ".ddd.ddd.ddd.lll",
    ".ddd.ddd.ddd.lll",
    ".ddd.ddd.ddd.lll",
};
const char *const ART_POWER[16] = {
    "................",
    ".......rr.......",
    ".......rr.......",
    "...rr..rr..rr...",
    "..rrr..rr..rrr..",
    "..rrr..rr..rrr..",
    ".rrr...rr...rrr.",
    ".rrr...rr...rrr.",
    ".rr....rr....rr.",
    ".rrr........rrr.",
    ".rrr........rrr.",
    "..rrr......rrr..",
    "..rrrr....rrrr..",
    "...rrrrrrrrrr...",
    ".....rrrrrr.....",
    "................",
};
const char *const ART_NOTES[16] = {
    "................",
    "..yyyyyyyyyyy...",
    "..yyyyyyyyyyy...",
    "..yynnnnnnnyy...",
    "..yyyyyyyyyyy...",
    "..yynnnnnnnyy...",
    "..yyyyyyyyyyy...",
    "..yynnnnnyyyy...",
    "..yyyyyyyyyyy...",
    "..yynnnnnnnyy...",
    "..yyyyyyyyyyy...",
    "..yyyyyyyyyoo...",
    "..yyyyyyyyoo....",
    "..yyyyyyyoo.....",
    "................",
    "................",
};
const char *const ART_TASKS[16] = {
    "................",
    ".dddddddddddddd.",
    ".dkkkkkkkkkkkkd.",
    ".dkkkkkkkkkklkd.",
    ".dkkkkkkklkklkd.",
    ".dkkkklkklkklkd.",
    ".dkkkklkkGkkGkd.",
    ".dklkkGkkGkkGkd.",
    ".dkGkkGkkGkkGkd.",
    ".dkkkkkkkkkkkkd.",
    ".dddddddddddddd.",
    "......dggd......",
    ".....ddggdd.....",
    "...gggggggggg...",
    "...dddddddddd...",
    "................",
};
const char *const ART_MONITOR[16] = {
    "................",
    ".dddddddddddddd.",
    ".dkkkkkkkkkkkkd.",
    ".dkkkkckkkkkkkd.",
    ".dkkkkckkkkkkkd.",
    ".dkkkcckkkkkkkd.",
    ".dkkkckckkkkkkd.",
    ".dccckckcckcccd.",
    ".dkkkkkckkckkkd.",
    ".dkkkkkckkkkkkd.",
    ".dkkkkkkkkkkkkd.",
    ".dddddddddddddd.",
    "......dggd......",
    "...gggggggggg...",
    "...dddddddddd...",
    "................",
};
const char *const ART_THEMES[16] = {
    "................",
    ".....nnnnnn.....",
    "...nnyyyyyynn...",
    "..nyyrryyyyyyn..",
    ".nyyyrryyybbyyn.",
    ".nyyyyyyyybbyyn.",
    "nyyGGyyyyyyyyyyn",
    "nyyGGyyyyyyyyyyn",
    "nyyyyyyyyyyyyyn.",
    "nyyyyyyyyynnnn..",
    ".nyyccyyyn......",
    ".nyyccyyyn......",
    "..nyyyyyyyn.....",
    "...nnyyyyyn.....",
    ".....nnnnn......",
    "................",
};
const char *const ART_ABOUT[16] = {
    "................",
    ".....bbbbbb.....",
    "...bbbbbbbbbb...",
    "..bbbbbwwbbbbb..",
    "..bbbbbwwbbbbb..",
    ".bbbbbbbbbbbbbb.",
    ".bbbbbwwwbbbbbb.",
    ".bbbbbbwwbbbbbb.",
    ".bbbbbbwwbbbbbb.",
    ".bbbbbbwwbbbbbb.",
    "..bbbbbwwbbbbb..",
    "..bbbbwwwwbbbb..",
    "...bbbbbbbbbb...",
    ".....bbbbbb.....",
    "................",
    "................",
};
const char *const ART_RESTART[16] = {
    "................",
    ".....cccccc.....",
    "...cccccccccc...",
    "..ccc......ccc..",
    ".ccc.....ccccccc",
    ".cc.......ccccc.",
    ".cc........ccc..",
    ".cc.........c...",
    ".cc.............",
    ".cc..........cc.",
    ".ccc........ccc.",
    "..ccc......ccc..",
    "...cccccccccc...",
    ".....cccccc.....",
    "................",
    "................",
};
const char *const ART_FILE[16] = {
    "................",
    "...ddddddd......",
    "...dwwwwwdd.....",
    "...dwwwwwdwd....",
    "...dwwwwwddddd..",
    "...dwggggwwwwd..",
    "...dwwwwwwwwwd..",
    "...dwgggggggwd..",
    "...dwwwwwwwwwd..",
    "...dwggggggwwd..",
    "...dwwwwwwwwwd..",
    "...dwgggggggwd..",
    "...dwwwwwwwwwd..",
    "...dwwwwwwwwwd..",
    "...ddddddddddd..",
    "................",
};
const char *const ART_GEAR[16] = {
    "......gggg......",
    "......gwwg......",
    "..gg.ggwwgg.gg..",
    ".gwwggwwwwggwwg.",
    ".gwwwwwwwwwwwwg.",
    "..gwwwggggwwwg..",
    ".ggwwgbbbbgwwgg.",
    "gwwwwgb..bgwwwwg",
    "gwwwwgb..bgwwwwg",
    ".ggwwgbbbbgwwgg.",
    "..gwwwggggwwwg..",
    ".gwwwwwwwwwwwwg.",
    ".gwwggwwwwggwwg.",
    "..gg.ggwwgg.gg..",
    "......gwwg......",
    "......gggg......",
};
/* clang-format on */

uint32_t pixel_art_color(char c)
{
    switch (c) {
    case 'k':
        return 0x10131c;
    case 'd':
        return 0x3c4258;
    case 'g':
        return 0x9aa0b4;
    case 'w':
        return 0xf2f4f8;
    case 'b':
        return 0x2f6fd8;
    case 'B':
        return 0x8cc4ff;
    case 'c':
        return 0x4fd2e8;
    case 'y':
        return 0xfacc3c;
    case 'o':
        return 0xe8902a;
    case 'n':
        return 0xb87418;
    case 'r':
        return 0xe84a4a;
    case 'G':
        return 0x2f9e52;
    case 'l':
        return 0x8af07a;
    default:
        return PIXEL_ART_CLEAR;
    }
}
