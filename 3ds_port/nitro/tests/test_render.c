/*
 * Tests for the software 2D renderer (src/port_render2d.c).
 *
 * Each test sets the display up with the SDK's own functions (GX_*, G2_*),
 * as a game does, then draws and checks pixels. Tiles, maps and palettes
 * are made up here: no game data. Everything the SDK copies by DMA is
 * static: its DMA registers hold 32-bit addresses, and on a 64-bit PC the
 * stack is above 4 GB.
 */

#include <nitro.h>
#include <nitro_port.h>
#include <nitro_port_gx3d.h>
#include <nitro_port_wide.h>
#include <nitro_port_wideart.h>
#include <unistd.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* tests/render2d_reference.c: the renderer before it was made faster. */
void Ref_RenderScreens(u16 *top, u16 *bottom);

extern unsigned char NitroPort_IoReg[];

static int sChecks;
static int sFailures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        sChecks++;                                                           \
        if (!(cond)) {                                                       \
            sFailures++;                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                    \
    } while (0)

#define CHECK_PX(buf, x, y, want)                                            \
    do {                                                                     \
        u16 got_ = (buf)[(y) * 256 + (x)];                                   \
        sChecks++;                                                           \
        if (got_ != (u16)(want)) {                                           \
            sFailures++;                                                     \
            printf("FAIL %s:%d: pixel (%d,%d) = %#06x, expected %#06x\n",     \
                   __FILE__, __LINE__, (x), (y), got_, (unsigned)(want));    \
        }                                                                    \
    } while (0)

#define RGB(r, g, b) ((u16)((r) | ((g) << 5) | ((b) << 10)))

#define RED RGB(31, 0, 0)
#define GREEN RGB(0, 31, 0)
#define BLUE RGB(0, 0, 31)
#define GREY RGB(10, 10, 10)
#define WHITE RGB(31, 31, 31)

static u16 sTop[256 * 192];
static u16 sBottom[256 * 192];

/* A clean engine A: BG mode 0, nothing visible, banks A for BG, B for OBJ. */
static void Reset(void)
{
    GX_Init();
    GX_SetPower(GX_POWER_ALL);
    GX_SetDispSelect(GX_DISP_SELECT_MAIN_SUB);
    GX_SetBankForBG(GX_VRAM_BG_128_A);
    GX_SetBankForOBJ(GX_VRAM_OBJ_128_B);
    GX_SetBankForSubBG(GX_VRAM_SUB_BG_128_C);
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_2D);
    GXS_SetGraphicsMode(GX_BGMODE_0);
    GX_SetVisiblePlane(0);
    GXS_SetVisiblePlane(0);
    G2_BlendNone();
    GX_SetMasterBrightness(0);
    MI_CpuClearFast(NitroPort_BgVram, 0x20000);
    MI_CpuClearFast(NitroPort_ObjVram, 0x20000);
    MI_CpuClearFast(NitroPort_DbBgVram, 0x20000);
    MI_CpuClearFast(NitroPort_Oam, 0x800);
    MI_CpuClearFast(NitroPort_Pltt, 0x800);
    GX_DispOn();
    GXS_DispOn();
    NitroPort_SetDarkFlash(0);
}

/* One 4bpp tile filled with colour index `index`, with index 2 in its top
 * left pixel. */
static void MakeTile4(u8 *tile, int index)
{
    int i;

    for (i = 0; i < 32; i++) {
        tile[i] = (u8)(index | (index << 4));
    }
    tile[0] = (u8)((tile[0] & 0xF0) | 2);
}

static void test_backdrop_and_power(void)
{
    static u16 backdrop = GREY;

    Reset();
    GX_LoadBGPltt(&backdrop, 0, 2);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 0, 0, GREY);
    CHECK_PX(sTop, 255, 191, GREY);

    GX_DispOff();
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 10, 10, WHITE);      /* display off shows white */
    GX_DispOn();

    GX_SetMasterBrightness(-16);        /* fully faded to black */
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 10, 10, 0);
    GX_SetMasterBrightness(16);         /* fully faded to white */
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 10, 10, WHITE);
    GX_SetMasterBrightness(0);
}

/* A screen whose registers, palettes, OAM and the VRAM it shows didn't
 * change isn't drawn again; any change to them draws it. VRAM it doesn't
 * show doesn't count: a hidden BG's, tiles its map doesn't use, the 3D's
 * texture palettes, the OBJs' while none is shown. */
static void test_unchanged_screen(void)
{
    static u16 backdrop = GREY, other = WHITE;
    static u16 tile[16] = { 0x1111 };
    static u16 map[1] = { 32 };   /* (tile 32: 0x400 into the tiles) */
    int i;

    Reset();
    for (i = 0; i < 128; i++) {
        u16 hidden = 0x200;   /* (every OBJ hidden) */

        memcpy((u8 *)NitroPort_Oam + i * 8, &hidden, 2);
    }
    G2_SetBG0Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000, GX_BG_CHARBASE_0x04000,
                     GX_BG_EXTPLTT_01);
    GX_SetBankForTexPltt(GX_VRAM_TEXPLTT_0123_E);
    GX_LoadBGPltt(&backdrop, 0, 2);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);    /* first: drawn */
    CHECK_PX(sTop, 0, 0, GREY);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);    /* nothing changed */
    GX_LoadBGPltt(&other, 0, 2);                          /* a palette */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    CHECK_PX(sTop, 0, 0, WHITE);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    GX_LoadBG0Char(tile, 0x400, sizeof(tile));            /* VRAM of a BG not shown */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0);                 /* shown: a register */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    GX_LoadBG0Scr(map, 0, sizeof(map));                   /* its map: that tile at the top left */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    tile[0] = 0x2222;
    GX_LoadBG0Char(tile, 0x400, sizeof(tile));            /* a tile it shows */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    GX_LoadBG0Char(tile, 0x800, sizeof(tile));            /* one its map doesn't use */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    NitroPort_LcdcVram[0x80000] ^= 0x55;                  /* the 3D's texture palettes (E) */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_OBJ);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    GX_LoadOBJ(tile, 0, sizeof(tile));                    /* the OBJs', none shown */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    memset(NitroPort_Oam, 0, 2);                          /* one shown: a change, and then theirs counts */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    tile[0] = 0x3333;
    GX_LoadOBJ(tile, 0, sizeof(tile));
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    G2_SetBG0Offset(3, 0);                                /* a register */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    CHECK(NitroPort_Render2DIfChanged(1, sBottom) == 1); /* engine B: its own */
    CHECK(NitroPort_Render2DIfChanged(1, sBottom) == 0);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    MI_CpuClearFast(NitroPort_LcdcVram + 0x80000, 0x10000);
    GX_SetBankForTexPltt(GX_VRAM_TEXPLTT_NONE);
}

/* DISP3DCNT's acknowledge bits (the game writes them every frame) don't
 * count as a change; its other bits do. */
static void test_3d_acknowledge_unchanged(void)
{
    static u16 backdrop = GREY;

    Reset();
    GX_LoadBGPltt(&backdrop, 0, 2);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    reg_G3X_DISP3DCNT = (u16)(reg_G3X_DISP3DCNT | REG_G3X_DISP3DCNT_GO_MASK | REG_G3X_DISP3DCNT_RO_MASK);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    reg_G3X_DISP3DCNT = (u16)(reg_G3X_DISP3DCNT & ~(REG_G3X_DISP3DCNT_GO_MASK | REG_G3X_DISP3DCNT_RO_MASK));
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    reg_G3X_DISP3DCNT = (u16)(reg_G3X_DISP3DCNT ^ 0x0080);   /* fog on or off */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);
    reg_G3X_DISP3DCNT = (u16)(reg_G3X_DISP3DCNT ^ 0x0080);
}

/* While the 3D keeps changing, the 3D screen is drawn for each new 3D
 * image only; a few calls after the last one, changes are looked for as
 * before (and the screen drawn once, to be sure it's up to date). */
static void test_screen_follows_3d(void)
{
    static uint32_t rgba[256 * 192];
    static u16 backdrop = GREY, other = WHITE;
    int i;

    Reset();
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0);
    GX_LoadBGPltt(&backdrop, 0, 2);
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);    /* a new 3D image */
    GX_LoadBGPltt(&other, 0, 2);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);    /* 2D only: waits */
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);    /* with the next 3D */
    CHECK_PX(sTop, 0, 0, WHITE);
    for (i = 0; i < 4; i++) {
        CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    }
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);    /* the 3D stopped */
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 0);
    GX_LoadBGPltt(&backdrop, 0, 2);
    CHECK(NitroPort_Render2DIfChanged(0, sTop) == 1);    /* changes seen again */
}

static void test_text_bg(void)
{
    static u8 tiles[3 * 32];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, GREEN, BLUE };
    int i;

    Reset();
    MakeTile4(tiles + 0, 0);            /* tile 0: transparent but pixel (0,0) */
    MakeTile4(tiles + 32, 1);           /* tile 1: red, green top-left */
    MakeTile4(tiles + 64, 3);           /* tile 2: blue, green top-left */
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 0;
    }
    map[0] = 1;                         /* (0,0): tile 1 */
    map[1] = 1 | 0x400;                 /* (8,0): tile 1, flipped horizontally */
    map[32] = 2 | 0x800;                /* (0,8): tile 2, flipped vertically */
    map[33] = 1 | (1 << 12);            /* (8,8): tile 1, palette 1 */

    G2_SetBG0Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG0Char(tiles, 0, sizeof(tiles));
    GX_LoadBG0Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    {
        static u16 pal1[16] = { 0, WHITE, WHITE, WHITE };

        GX_LoadBGPltt(pal1, 32, sizeof(pal1));
    }
    GX_SetVisiblePlane(GX_PLANEMASK_BG0);
    NitroPort_Render2D(0, sTop);

    CHECK_PX(sTop, 0, 0, GREEN);        /* tile 1's top-left */
    CHECK_PX(sTop, 3, 3, RED);
    CHECK_PX(sTop, 15, 0, GREEN);       /* flipped: top-left is now top-right */
    CHECK_PX(sTop, 8, 0, RED);
    CHECK_PX(sTop, 0, 15, GREEN);       /* flipped vertically: bottom-left */
    CHECK_PX(sTop, 0, 8, BLUE);
    CHECK_PX(sTop, 12, 12, WHITE);      /* palette 1 */
    CHECK_PX(sTop, 1, 17, GREY);        /* tile 0: transparent, backdrop */
    CHECK_PX(sTop, 16, 16, GREEN);      /* tile 0's one opaque pixel (index 2) */

    G2_SetBG0Offset(8, 0);              /* scroll left by 8: (8,0) moves to (0,0) */
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 7, 0, GREEN);
    CHECK_PX(sTop, 0, 0, RED);
    G2_SetBG0Offset(0, 0);

    /* Engine B shows the same through its own registers and VRAM, and
     * the screens swap with GX_SetDispSelect. */
    G2S_SetBG0Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                      GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GXS_LoadBG0Char(tiles, 0, sizeof(tiles));
    GXS_LoadBG0Scr(map, 0, sizeof(map));
    GXS_LoadBGPltt(pltt, 0, sizeof(pltt));
    GXS_SetVisiblePlane(GX_PLANEMASK_BG0);
    NitroPort_RenderScreens(sTop, sBottom);
    CHECK(NitroPort_EngineAOnTop());
    CHECK_PX(sBottom, 3, 3, RED);
    CHECK_PX(sBottom, 12, 12, 0);       /* engine B's palette 1 is empty: black */
}

static void test_8bpp_ext_palette(void)
{
    static u8 tile[64];
    static u16 map[32 * 32];
    static u16 ext[256 * 2];            /* slot 0: palettes 0 and 1 */
    static u16 normal[256];
    int i;

    Reset();
    for (i = 0; i < 64; i++) {
        tile[i] = 5;
    }
    for (i = 0; i < 256; i++) {
        normal[i] = RED;
    }
    for (i = 0; i < 256; i++) {
        ext[i] = GREEN;                 /* ext palette 0 */
        ext[256 + i] = BLUE;            /* ext palette 1 */
    }
    map[0] = 0;                         /* palette 0 */
    map[1] = 0 | (1 << 12);             /* palette 1 */

    G2_SetBG0Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_256, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG0Char(tile, 0, sizeof(tile));
    GX_LoadBG0Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(normal, 0, sizeof(normal));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0);

    NitroPort_Render2D(0, sTop);        /* no extended palettes: the normal one */
    CHECK_PX(sTop, 1, 1, RED);
    CHECK_PX(sTop, 9, 1, RED);

    GX_SetBankForBGExtPltt(GX_VRAM_BGEXTPLTT_0123_E);
    GX_BeginLoadBGExtPltt();
    GX_LoadBGExtPltt(ext, 0, sizeof(ext));
    GX_EndLoadBGExtPltt();
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 1, 1, GREEN);
    CHECK_PX(sTop, 9, 1, BLUE);
}

static void test_objs(void)
{
    static u8 tiles[2 * 32];
    static u16 map[32 * 32];
    static u16 bgPltt[16] = { GREY, RED };
    static u16 objPltt[16] = { 0, BLUE, GREEN };
    static GXOamAttr oam[128];
    int i;

    Reset();
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    MakeTile4(tiles, 1);                /* OBJ tile 0: index 1 (blue) */
    MakeTile4(tiles + 32, 2);           /* OBJ tile 1: index 2 (green) */
    GX_LoadOBJ(tiles, 0, sizeof(tiles));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));

    /* a BG behind, all red, priority 1 */
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 1;
    }
    G2_SetBG0Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    {
        static u8 bgTiles[64];

        /* (after BG0's control: the load goes to its character base) */
        MakeTile4(bgTiles + 32, 1);
        GX_LoadBG0Char(bgTiles, 0, sizeof(bgTiles));
    }
    G2_SetBG0Priority(1);
    GX_LoadBG0Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(bgPltt, 0, sizeof(bgPltt));

    MI_CpuFillFast(oam, 0x0200, sizeof(oam));   /* all hidden */
    /* OBJ 0: 16x8 at (40,30), tiles 0-1, priority 0 (in front of the BG) */
    G2_SetOBJAttr(&oam[0], 40, 30, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_16x8, GX_OAM_COLORMODE_16, 0, 0, 0);   /* priority 0 */
    /* OBJ 1: the same, flipped horizontally, at (40,50), priority 2 (behind) */
    G2_SetOBJAttr(&oam[1], 40, 50, 2, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_FLIP_H,
                  GX_OAM_SHAPE_16x8, GX_OAM_COLORMODE_16, 0, 0, 0);   /* priority 2 */
    /* OBJ 2: at x = 500 (= -12), so only its right 4 pixels show */
    G2_SetOBJAttr(&oam[2], 500, 70, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_16x8, GX_OAM_COLORMODE_16, 0, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_OBJ);
    NitroPort_Render2D(0, sTop);

    CHECK_PX(sTop, 42, 32, BLUE);       /* tile 0 */
    CHECK_PX(sTop, 50, 32, GREEN);      /* tile 1 */
    CHECK_PX(sTop, 40, 30, GREEN);      /* tile 0's top-left index 2 */
    CHECK_PX(sTop, 60, 32, RED);        /* past the OBJ: the BG */
    CHECK_PX(sTop, 42, 52, RED);        /* OBJ 1 is behind the BG */
    CHECK_PX(sTop, 2, 72, GREEN);       /* OBJ 2's tile 1, from x = -12 */

    G2_SetBG0Priority(3);               /* now OBJ 1 is in front, and flipped */
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 42, 52, GREEN);      /* flipped: tile 1 on the left */
    CHECK_PX(sTop, 50, 52, BLUE);
    CHECK_PX(sTop, 55, 50, GREEN);      /* tile 0's top-left, mirrored */
}

/* An affine OBJ drawn smoothly (NitroPort_Render2DSmoothObjs: the bag in
 * the lower menu's panel, 1.25 times as big): 8x8, its left half blue and
 * its right half red, shown twice as big. As the DS draws it, each pixel
 * one texel's colour; smoothly, the pixels between two texels blended,
 * the edge's pixels (mostly in the OBJ) its colour. Only that engine. */
static void test_smooth_objs(void)
{
    static u8 tile[32];
    static u16 objPltt[16] = { 0, BLUE, RED };
    static GXOamAttr oam[128];
    MtxFx22 twice = { FX32_ONE / 2, 0, 0, FX32_ONE / 2 };
    u16 c;
    int i;

    Reset();
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    for (i = 0; i < 8; i++) {
        tile[i * 4 + 0] = 0x11;   /* x 0-3: index 1 (blue) */
        tile[i * 4 + 1] = 0x11;
        tile[i * 4 + 2] = 0x22;   /* x 4-7: index 2 (red) */
        tile[i * 4 + 3] = 0x22;
    }
    GX_LoadOBJ(tile, 0, sizeof(tile));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));   /* all hidden */
    /* double size: its 16x16 box at (40, 40), the OBJ filling it */
    G2_SetOBJAttr(&oam[0], 40, 40, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_AFFINE_DOUBLE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 0, 0);
    G2_SetOBJEffect(&oam[0], GX_OAM_EFFECT_AFFINE_DOUBLE, 0);
    G2_SetOBJAffine((GXOamAffine *)&oam[0], &twice);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_OBJ);

    /* as the DS: texel 3 blue (x 46-47), texel 4 red (48-49) */
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 47, 47, BLUE);
    CHECK_PX(sTop, 48, 47, RED);
    CHECK_PX(sTop, 40, 47, BLUE);
    CHECK_PX(sTop, 55, 47, RED);

    /* smoothly: x 47 three quarters blue, x 48 three quarters red; the
     * edges (three quarters in the OBJ) their colour */
    NitroPort_Render2DSmoothObjs(0, 1);
    NitroPort_Render2D(0, sTop);
    c = sTop[47 * 256 + 47];
    CHECK((c & 31) >= 7 && (c & 31) <= 9 && ((c >> 10) & 31) >= 22 && ((c >> 10) & 31) <= 24);
    c = sTop[47 * 256 + 48];
    CHECK((c & 31) >= 22 && (c & 31) <= 24 && ((c >> 10) & 31) >= 7 && ((c >> 10) & 31) <= 9);
    CHECK_PX(sTop, 40, 47, BLUE);
    CHECK_PX(sTop, 55, 47, RED);
    CHECK_PX(sTop, 44, 40, BLUE);
    CHECK_PX(sTop, 44, 55, BLUE);
    /* the other engine as the DS draws it */
    NitroPort_Render2DSmoothObjs(1, 0);
    NitroPort_Render2D(0, sTop);
    c = sTop[47 * 256 + 47];
    CHECK(c != BLUE && c != RED);
    NitroPort_Render2DSmoothObjs(0, 0);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 47, 47, BLUE);
}

static void test_blend_and_window(void)
{
    static u8 tiles[64];
    static u16 map[32 * 32];
    static u16 pltt[16] = { 0, RGB(16, 0, 0), RGB(0, 16, 0) };
    int i;

    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 1;
    }
    G2_SetBG0Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG0Char(tiles, 0, sizeof(tiles));
    GX_LoadBG0Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0);

    /* BG0 (red 16) darkened by half */
    G2_SetBlendBrightness(GX_BLEND_PLANEMASK_BG0, -8);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 5, 5, RGB(8, 0, 0));
    G2_BlendNone();

    /* a window: BG0 shows only inside (16,16)-(32,32) */
    G2_SetWnd0Position(16, 16, 32, 32);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG0, FALSE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_NONE, FALSE);
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 20, 20, RGB(16, 0, 0));
    CHECK_PX(sTop, 40, 20, 0);          /* outside: the backdrop (colour 0, black) */
    CHECK_PX(sTop, 20, 32, 0);          /* the bottom edge is exclusive */
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
}

/* Two layers blending, the ways the reference comparison can't check: a
 * partly transparent 3D pixel over a BG, where the 3D covers the whole line
 * (the BG behind is only drawn for that pixel), and a first target with
 * nothing but the backdrop behind it. */
static void test_3d_blends_with_layer_behind(void)
{
    static uint32_t rgba[256 * 192];
    static u8 tiles[64];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, BLUE, BLUE };
    int i;

    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 1;
    }
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0xF80000FFu;          /* opaque red (0xRRGGBBAA) */
    }
    rgba[5 * 256 + 10] = 0x00800080u;   /* green at alpha 128, premultiplied */
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    G2_SetBG0Priority(0);
    G2_SetBG1Priority(1);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1);
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);

    /* Alpha blending with no first target, BG1 as the second: only the
     * partly transparent 3D pixel blends, by its own alpha (16 of 31:
     * half and half). */
    G2_SetBlendAlpha(GX_BLEND_PLANEMASK_NONE, GX_BLEND_PLANEMASK_BG1, 16, 0);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 10, 5, RGB(0, 15, 15));
    CHECK_PX(sTop, 11, 5, RED);
    CHECK_PX(sTop, 10, 6, RED);

    /* BG1 not a second target: the 3D pixel as it is. */
    G2_SetBlendAlpha(GX_BLEND_PLANEMASK_NONE, GX_BLEND_PLANEMASK_BG2, 16, 0);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 10, 5, GREEN);

    /* BG1 alone, a first target with only the backdrop as the second. */
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    G2_SetBlendAlpha(GX_BLEND_PLANEMASK_BG1, GX_BLEND_PLANEMASK_BD, 8, 8);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 20, 20, RGB(5, 5, 20));   /* (blue + grey) / 2 */
    G2_BlendNone();

    /* An empty 3D image again, for the tests after this one. */
    memset(rgba, 0, sizeof(rgba));
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
}

static void test_bitmap_bg(void)
{
    static u16 bitmap[256 * 256];

    Reset();
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_5, GX_BG0_AS_2D);
    bitmap[0] = RED | 0x8000;
    bitmap[1] = GREEN;                  /* alpha bit clear: transparent */
    bitmap[256 * 2 + 3] = BLUE | 0x8000;
    G2_SetBG3ControlDCBmp(GX_BG_SCRSIZE_DCBMP_256x256, GX_BG_AREAOVER_XLU, GX_BG_BMPSCRBASE_0x00000);
    GX_LoadBG3Bmp(bitmap, 0, sizeof(bitmap));
    {
        MtxFx22 identity;

        MTX_Identity22(&identity);
        G2_SetBG3Affine(&identity, 0, 0, 0, 0);
    }
    GX_SetVisiblePlane(GX_PLANEMASK_BG3);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 0, 0, RED);
    CHECK_PX(sTop, 1, 0, 0);            /* transparent: backdrop */
    CHECK_PX(sTop, 3, 2, BLUE);
}

static void test_affine_bg(void)
{
    static u8 tiles[2 * 64];
    static u8 map[16 * 16];             /* 128x128: 16x16 tiles, 8-bit entries */
    static u16 pltt[256];
    MtxFx22 m;
    int i;

    Reset();
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_1, GX_BG0_AS_2D);
    for (i = 0; i < 64; i++) {
        tiles[64 + i] = 7;              /* tile 1: colour 7 */
    }
    for (i = 0; i < 16 * 16; i++) {
        map[i] = 0;
    }
    map[0] = 1;                         /* top-left tile */
    pltt[0] = GREY;
    pltt[7] = RED;
    G2_SetBG3ControlAffine(GX_BG_SCRSIZE_AFFINE_128x128, GX_BG_AREAOVER_XLU,
                           GX_BG_SCRBASE_0x0000, GX_BG_CHARBASE_0x04000);
    GX_LoadBG3Char(tiles, 0, sizeof(tiles));
    GX_LoadBG3Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG3);

    MTX_Identity22(&m);
    G2_SetBG3Affine(&m, 0, 0, 0, 0);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 3, 3, RED);
    CHECK_PX(sTop, 9, 3, GREY);         /* tile 0: colour 0, transparent */
    CHECK_PX(sTop, 130, 3, GREY);       /* outside 128x128, no wrap: nothing */

    /* scaled by 2 (the matrix halves the step): the tile covers 16x16 */
    MTX_Scale22(&m, FX32_ONE / 2, FX32_ONE / 2);
    G2_SetBG3Affine(&m, 0, 0, 0, 0);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 14, 14, RED);
    CHECK_PX(sTop, 17, 3, GREY);

    /* wrapping: the 128x128 map repeats */
    MTX_Identity22(&m);
    G2_SetBG3Affine(&m, 0, 0, 0, 0);
    G2_SetBG3ControlAffine(GX_BG_SCRSIZE_AFFINE_128x128, GX_BG_AREAOVER_REPEAT,
                           GX_BG_SCRBASE_0x0000, GX_BG_CHARBASE_0x04000);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 131, 3, RED);
}

static void test_obj_8bpp_ext(void)
{
    static u8 tile[64];
    static u16 ext[256 * 3];            /* OBJ extended palettes 0-2 */
    static GXOamAttr oam[128];
    int i;

    Reset();
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    for (i = 0; i < 64; i++) {
        tile[i] = 9;
    }
    for (i = 0; i < 256; i++) {
        ext[512 + i] = BLUE;            /* palette 2 */
    }
    GX_LoadOBJ(tile, 0, sizeof(tile));
    GX_SetBankForOBJExtPltt(GX_VRAM_OBJEXTPLTT_0_F);
    GX_BeginLoadOBJExtPltt();
    GX_LoadOBJExtPltt(ext, 0, sizeof(ext));
    GX_EndLoadOBJExtPltt();
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));
    G2_SetOBJAttr(&oam[0], 100, 100, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_256, 0, 2, 0);
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_OBJ);
    NitroPort_Render2D(0, sTop);
    CHECK_PX(sTop, 103, 103, BLUE);
    CHECK_PX(sTop, 108, 103, 0);
}

/* ------------------------------------------------------------------------
 * The faster renderer against the old one: random displays (every BG mode,
 * BG kind, OBJ kind, window and effect, random graphics), both must draw
 * exactly the same pixels.
 */
static u32 sSeed = 2024;

static u32 Rnd(void)
{
    sSeed = sSeed * 1103515245u + 12345u;
    return sSeed >> 8;
}

/* Graphics with plenty of transparent (0) pixels and some blank tiles. */
static void RandomGraphics(u8 *p, u32 size)
{
    u32 i;
    int sparse = Rnd() % 3;

    for (i = 0; i < size; i += 4) {
        u32 v = (Rnd() << 8) ^ Rnd();

        if (sparse == 1) {
            v &= (Rnd() | Rnd() << 16) & 0x0F0F0F0F ? 0xFFFFFFFF : 0x0F0F0F0F;
        } else if (sparse == 2 && Rnd() % 4 == 0) {
            v = 0;
        }
        memcpy(p + i, &v, 4);
    }
}

static u32 Rd32Test(u32 off)
{
    u32 v;

    memcpy(&v, NitroPort_IoReg + off, 4);
    return v;
}

static void Put16(u32 off, u16 v)
{
    NitroPort_IoReg[off] = (u8)v;
    NitroPort_IoReg[off + 1] = (u8)(v >> 8);
}

static void Put32(u32 off, u32 v)
{
    Put16(off, (u16)v);
    Put16(off + 2, (u16)(v >> 16));
}

static void RandomEngine(u32 io)
{
    u32 dispcnt = (Rnd() << 16) ^ Rnd();
    int i;

    dispcnt &= ~0x80u;                     /* forced blank: rarely */
    if (Rnd() % 16 == 0) {
        dispcnt |= 0x80;
    }
    dispcnt = (dispcnt & ~0x30000u) | ((Rnd() % 10 == 0 ? Rnd() % 4 : 1) << 16);
    if (Rnd() % 2) {
        dispcnt &= ~0xE000u;               /* half without windows */
    }
    Put32(io, dispcnt);
    for (i = 0; i < 4; i++) {
        Put16(io + 8 + i * 2, (u16)Rnd());
        Put16(io + 0x10 + i * 4, (u16)Rnd());
        Put16(io + 0x12 + i * 4, (u16)Rnd());
    }
    for (i = 0; i < 2; i++) {               /* BG2/BG3 affine */
        u32 b = 0x20 + i * 0x10;
        BOOL plain = Rnd() % 2;

        Put16(io + b + 0, plain ? 256 : (u16)Rnd());
        Put16(io + b + 2, plain ? 0 : (u16)Rnd());
        Put16(io + b + 4, plain ? 0 : (u16)Rnd());
        Put16(io + b + 6, plain ? 256 : (u16)Rnd());
        Put32(io + b + 8, (Rnd() << 8) ^ Rnd());
        Put32(io + b + 12, (Rnd() << 8) ^ Rnd());
    }
    for (i = 0x40; i < 0x4C; i += 2) {      /* windows */
        Put16(io + i, (u16)Rnd());
    }
    Put16(io + 0x50, Rnd() % 3 == 0 ? 0 : (u16)Rnd());   /* effects */
    if (Rnd() % 4 == 0) {
        /* Alpha blending with no first target, as battles set it. */
        Put16(io + 0x50, (u16)(((Rnd() & 0x3F) << 8) | 0x40));
    }
    Put16(io + 0x52, (u16)Rnd());
    Put16(io + 0x54, (u16)Rnd());
    Put16(io + 0x6C, Rnd() % 3 == 0 ? (u16)Rnd() : 0);   /* master brightness */
}

static void RandomOam(u8 *oam)
{
    int i;

    for (i = 0; i < 128; i++) {
        u16 a0 = (u16)Rnd(), a1 = (u16)Rnd(), a2 = (u16)Rnd();

        if (Rnd() % 3 == 0) {
            a0 = (u16)((a0 & ~0x300) | 0x200);   /* hidden */
        }
        if (Rnd() % 2) {
            a0 &= ~0x100;                         /* mostly not affine */
        }
        oam[i * 8 + 0] = (u8)a0;
        oam[i * 8 + 1] = (u8)(a0 >> 8);
        oam[i * 8 + 2] = (u8)a1;
        oam[i * 8 + 3] = (u8)(a1 >> 8);
        oam[i * 8 + 4] = (u8)a2;
        oam[i * 8 + 5] = (u8)(a2 >> 8);
        oam[i * 8 + 6] = (u8)Rnd();               /* affine parameters */
        oam[i * 8 + 7] = (u8)Rnd();
    }
}

static void RandomDisplay(void)
{
    int i;

    Put16(0x304, (u16)(0x0203 | (Rnd() % 2 ? 0x8000 : 0) | (Rnd() % 16 == 0 ? 0 : 0)));
    for (i = 0; i < 10; i++) {              /* VRAMCNT A-I (0x247 is WRAM) */
        if (i != 7) {
            NitroPort_IoReg[0x240 + i] = (u8)(Rnd() % 3 == 0 ? Rnd() : 0);
        }
    }
    RandomEngine(0);
    RandomEngine(0x1000);
    RandomGraphics(NitroPort_Pltt, 0x800);
    RandomOam(NitroPort_Oam);
    RandomOam(NitroPort_Oam + 0x400);
    RandomGraphics(NitroPort_BgVram, 0x80000);
    RandomGraphics(NitroPort_ObjVram, 0x40000);
    RandomGraphics(NitroPort_DbBgVram, 0x20000);
    RandomGraphics(NitroPort_DbObjVram, 0x20000);
    RandomGraphics(NitroPort_LcdcVram, 0xA4000);
}

static void test_matches_reference(void)
{
    static u16 refTop[256 * 192], refBottom[256 * 192];
    int n, differ = 0;

    for (n = 0; n < 400 && differ < 5; n++) {
        RandomDisplay();
        if (n % 4 == 0) {
            /* Often: the usual case, mode 0 with all BGs and OBJs. */
            Put32(0, 0x10011F10u | (Rnd() % 2 ? 0x40000000u : 0));
        }
        NitroPort_RenderScreens(sTop, sBottom);
        Ref_RenderScreens(refTop, refBottom);
        if (memcmp(sTop, refTop, sizeof(sTop)) != 0 ||
            memcmp(sBottom, refBottom, sizeof(sBottom)) != 0) {
            int i;

            for (i = 0; i < 256 * 192; i++) {
                if (sTop[i] != refTop[i] || sBottom[i] != refBottom[i]) {
                    printf("display %d: first difference at (%d,%d): %#06x/%#06x, "
                           "expected %#06x/%#06x\n", n, i % 256, i / 256,
                           sTop[i], sBottom[i], refTop[i], refBottom[i]);
                    break;
                }
            }
            differ++;
        }
    }
    CHECK(differ == 0);
}

/* The picture in two layers (NitroPort_Render2DSplit), with the 3D put
 * between them here the way the 3DS's compositor does: the same picture as
 * drawing it in one, where the compositor's blending is the DS's: every
 * layer a second target of the 3D's alpha, eva + evb = 16, effects
 * allowed everywhere by the windows, no master brightness (that's the
 * compositor's too). */
static u16 Blend16(u16 a, u16 b, int ea, int eb)
{
    int r = ((a & 31) * ea + (b & 31) * eb) >> 4;
    int g = (((a >> 5) & 31) * ea + ((b >> 5) & 31) * eb) >> 4;
    int bl = (((a >> 10) & 31) * ea + ((b >> 10) & 31) * eb) >> 4;

    return RGB(r > 31 ? 31 : r, g > 31 ? 31 : g, bl > 31 ? 31 : bl);
}

static u16 Bright(u16 c, int evy, int up)
{
    int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;

    if (up) {
        r += ((31 - r) * evy) >> 4;
        g += ((31 - g) * evy) >> 4;
        b += ((31 - b) * evy) >> 4;
    } else {
        r -= (r * evy) >> 4;
        g -= (g * evy) >> 4;
        b -= (b * evy) >> 4;
    }
    return RGB(r, g, b);
}

static void test_split_layers(void)
{
    static uint32_t rgba[256 * 192];
    static u16 under[256 * 192], over[256 * 192], composed[256 * 192];
    static u8 overAlpha[256 * 192];
    NitroRender2DSplit split;
    int n, i, differ = 0, with3d = 0, blended = 0;

    /* (all of it: the DS's width, the current registers, not a snapshot) */
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    for (n = 0; n < 300 && differ < 5; n++) {
        u16 bldcnt, win;

        RandomDisplay();
        /* Engine A: mode 0 with BG0 as the 3D, the display mode normal,
         * all BGs and OBJs. */
        Put32(0, 0x10011F18u | (Rnd() % 2 ? 0x40000000u : 0) | (Rnd() % 2 ? 0xE000u : 0));
        Put16(0x6C, 0);
        bldcnt = (u16)((Rnd() & 0x3F) | 0x3F00 | ((Rnd() % 4) << 6));
        if (n % 2) {
            bldcnt &= ~1u;   /* half the time the 3D isn't a first target */
        }
        Put16(0x50, bldcnt);
        i = (int)(Rnd() % 17);
        Put16(0x52, (u16)(i | ((16 - i) << 8)));   /* eva + evb = 16 */
        Put16(0x54, (u16)(Rnd() % 17));
        for (win = 0x48; win <= 0x4A; win += 2) {
            Put16(win, (u16)(Rnd() | 0x2121));   /* effects on, and the 3D shown, everywhere */
        }
        if (Rnd() % 3 == 0) {
            Put16(0x10, (u16)(Rnd() % 300));    /* the 3D scrolled */
        } else {
            Put16(0x10, 0);
        }
        /* A 3D image: opaque, see-through, or (rarely) a whole picture. */
        for (i = 0; i < 256 * 192; i++) {
            u32 c = Rnd();

            rgba[i] = (Rnd() % 3 == 0) ? 0 : ((c & 0xF8F8F800u) | 0xFFu);
        }
        NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);

        NitroPort_Render2D(0, sTop);
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.has3d);
        with3d++;
        /* Composed: under, the 3D over it (moved left by the scroll, see-
         * through where its alpha is 0), then the layers in front. Where
         * the 3D is a first target of the effect and covers the pixel,
         * the compositor's result is an approximation (the DS blends or
         * brightens the 3D pixel before anything in front of it blends
         * with it, and doesn't blend the layer behind it with its own
         * second target): those pixels aren't compared. */
        for (i = 0; i < 256 * 192; i++) {
            int x = i % 256, y = i / 256, sx = (x + split.scroll3d) & 0x1FF;
            u16 c = under[i];
            const u16 *image3d = NitroPort_Gx3dAcquireImage();

            if (sx < 256 && (image3d[y * 256 + sx] & 0x8000)) {
                c = image3d[y * 256 + sx] & 0x7FFF;
                if (split.tint3d != 0) {
                    NitroPort_Gx3dReleaseImage(image3d);
                    composed[i] = sTop[i];   /* (not compared) */
                    continue;
                }
                if (split.tint3d == 1) {
                    c = Blend16(c, under[i], split.eva, split.evb);
                } else if (split.tint3d == 2) {
                    c = Bright(c, split.evy, 1);
                } else if (split.tint3d == 3) {
                    c = Bright(c, split.evy, 0);
                }
            }
            NitroPort_Gx3dReleaseImage(image3d);
            if (over[i] & 0x8000) {
                if (overAlpha[i] < 16) {
                    if (((bldcnt >> 6) & 3) != 0 && (bldcnt & 0x3E)) {
                        /* (a BG behind the 3D may be a first target: the
                         * compositor blends with it as under shows it,
                         * already blended or brightened; the DS with the
                         * BG's own colour) */
                        composed[i] = sTop[i];
                        continue;
                    }
                    c = Blend16(over[i] & 0x7FFF, c, overAlpha[i], 16 - overAlpha[i]);
                    blended++;
                } else {
                    c = over[i] & 0x7FFF;
                }
            }
            composed[i] = c;
        }
        if (memcmp(composed, sTop, sizeof(sTop)) != 0) {
            for (i = 0; i < 256 * 192; i++) {
                if (composed[i] != sTop[i]) {
                    {
                        const u16 *im = NitroPort_Gx3dAcquireImage();
                        int sx = ((i % 256) + split.scroll3d) & 0x1FF;
                        u16 px3 = sx < 256 ? im[(i / 256) * 256 + sx] : 0;
                        NitroPort_Gx3dReleaseImage(im);
                        printf("split display %d: first difference at (%d,%d): composed %#06x, drawn %#06x (over %#06x alpha %d, under %#06x, 3D %#06x scroll %d; BLDCNT %#06x BLDALPHA %#06x DISPCNT %#010x)\n",
                               n, i % 256, i / 256, composed[i], sTop[i], over[i], overAlpha[i], under[i], px3, split.scroll3d, bldcnt, NitroPort_IoReg[0x52] | (NitroPort_IoReg[0x53] << 8), *(u32 *)NitroPort_IoReg);
                    }
                    break;
                }
            }
            differ++;
        }
    }
    CHECK(differ == 0);
    CHECK(with3d == n);
    CHECK(blended > 0);   /* (the layers in front blended with the 3D somewhere) */

    /* A window that hides the 3D: there, the layers in front show what's
     * behind the 3D instead (and a pixel that would blend with the 3D
     * blends with that). */
    RandomDisplay();
    Put32(0, 0x10011F18u | 0x2000u);   /* window 0 on */
    Put16(0x6C, 0);
    Put16(0x50, 0x3F00);               /* no effect */
    Put16(0x40, 0x1080);               /* window 0: x 16-128 */
    Put16(0x44, 0x1080);               /* y 16-128 */
    Put16(0x48, 0x3E);                 /* inside: everything but BG0 */
    Put16(0x4A, 0x3F);                 /* outside: everything */
    Put16(0x10, 0);                    /* the 3D not scrolled */
    Put16(0x52, 0x0808);               /* eva + evb = 16 */
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0xF80000FFu;         /* an opaque red 3D image */
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
    NitroPort_Render2D(0, sTop);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.has3d);
    differ = 0;
    for (i = 0; i < 256 * 192; i++) {
        int x = i % 256, y = i / 256;
        u16 c = RED;

        if (over[i] & 0x8000) {
            c = overAlpha[i] < 16 ? Blend16(over[i] & 0x7FFF, RED, overAlpha[i], 16 - overAlpha[i])
                                  : (u16)(over[i] & 0x7FFF);
        }
        if (x >= 16 && x < 128 && y >= 16 && y < 128) {
            differ += !(over[i] & 0x8000) || overAlpha[i] != 16;   /* the 3D hidden: covered */
        }
        differ += c != sTop[i];
    }
    CHECK(differ == 0);

    /* Without a 3D layer the whole picture is under, as drawn in one. */
    RandomDisplay();
    Put32(0, 0x10011F10u);
    Put16(0x6C, 0);
    NitroPort_Render2D(0, sTop);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(!split.has3d);
    CHECK(memcmp(under, sTop, sizeof(sTop)) == 0);
    /* The master brightness is for the compositor. */
    Put16(0x6C, 0x4008);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.masterBright == 0x4008);
    CHECK(memcmp(under, sTop, sizeof(sTop)) == 0);
    memset(rgba, 0, sizeof(rgba));
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
}

/* The wider canvas (NitroRender2DSplit's width and origin): the DS's
 * picture in the middle, the same as drawn at the DS's width, with only the
 * backdrop or OBJs beyond it; and a window of the game's moved to the edge
 * nearer it. */
static void test_wide_canvas(void)
{
    static u16 wide[320 * 192], over[320 * 192];
    static u8 overAlpha[320 * 192];
    NitroRender2DSplit split;
    int n, differ = 0;

    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));
    for (n = 0; n < 200 && differ < 5; n++) {
        int y, x;

        RandomDisplay();
        /* engine A, BG0 2D (not the 3D) */
        Put32(0, (Rd32Test(0) & ~0x8u));
        Put16(0x6C, 0);
        NitroPort_Render2D(0, sTop);
        NitroPort_Render2DSplit(0, wide, &split);
        for (y = 0; y < 192; y++) {
            for (x = 0; x < 256; x++) {
                if (wide[y * 320 + 32 + x] != sTop[y * 256 + x]) {
                    if (differ < 5) {
                        printf("wide canvas %d: (%d,%d) %#06x, at the DS's width %#06x\n", n, x, y,
                               wide[y * 320 + 32 + x], sTop[y * 256 + x]);
                    }
                    differ++;
                    y = 192;
                    break;
                }
            }
        }
    }
    CHECK(differ == 0);

    /* A window of the game's on BG1, at the left of the screen: tiles 0-7 of
     * rows 0-3 (the DS's x 0-63, y 0-31). Anchored to the left, on the wider
     * canvas it goes to the left edge (x 0-63), and where it was (32-95)
     * shows what's behind BG1 (the backdrop). Not anchored, it stays where
     * the DS has it. */
    {
        static u8 tiles[96];
        static u16 map[32 * 32];
        static u16 pltt[16] = { GREY, RED, BLUE };
        static struct { void *config; u8 layer, left, top, width, height; } window = { NULL, 1, 0, 0, 8, 4 };
        int i;

        Reset();
        MakeTile4(tiles + 32, 1);
        MakeTile4(tiles + 64, 2);
        for (i = 0; i < 32 * 32; i++) {
            map[i] = ((i % 32) < 8 && (i / 32) < 4) ? 1 : 0;   /* the window's tiles red */
        }
        G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                         GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
        GX_LoadBG1Char(tiles, 0, sizeof(tiles));
        GX_LoadBG1Scr(map, 0, sizeof(map));
        GX_LoadBGPltt(pltt, 0, sizeof(pltt));
        GX_SetVisiblePlane(GX_PLANEMASK_BG1);
        NitroPort_WindowAdded(&window, 1, 0, 0, 8, 4);
        split.anchorWindows = 1;
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[5 * 320 + 5] == RED);          /* not anchored: where the DS has it... */
        CHECK(wide[5 * 320 + 32] == RED);
        CHECK(wide[5 * 320 + 95] == RED);
        CHECK(wide[5 * 320 + 96] == GREY);
        /* (...and its plain red edge goes on into the band) */
        NitroPort_WindowAnchor(&window, -1, 0);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[5 * 320 + 5] == RED);          /* moved to the left edge */
        CHECK(wide[5 * 320 + 63] == RED);
        CHECK(wide[5 * 320 + 64] == GREY);        /* where it was: the backdrop */
        CHECK(wide[5 * 320 + 95] == GREY);
        CHECK(wide[40 * 320 + 5] == GREY);        /* below the window: the band */
        /* Only its first 4 tiles anchored: they go to the edge; the rest
         * (tiles 4-7, red too) stay where the DS has them. */
        NitroPort_WindowAnchor(&window, -1, 4);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[5 * 320 + 5] == RED);          /* tiles 0-3 at the edge: x 0-31 */
        CHECK(wide[5 * 320 + 31] == RED);
        CHECK(wide[5 * 320 + 32] == GREY);        /* where tiles 0-3 were */
        CHECK(wide[5 * 320 + 63] == GREY);
        CHECK(wide[5 * 320 + 64] == RED);         /* tiles 4-7, where they were */
        CHECK(wide[5 * 320 + 95] == RED);
        CHECK(wide[5 * 320 + 96] == GREY);
        NitroPort_WindowRemoved(&window);
        /* On the picture screens (the opening, the title), a BG with none of
         * the game's windows is a picture: where its edge isn't plain, it
         * used to be mirrored at the DS's edge; now nothing is. Tiles 0 and 1 of row
         * 0: red, blue (each tile's top left pixel blue: MakeTile4); the
         * rest empty. Line 0's edge isn't plain (that pixel), line 5's is. */
        for (i = 0; i < 32 * 32; i++) {
            map[i] = (i == 0) ? 1 : (i == 1) ? 2 : 0;
        }
        GX_LoadBG1Scr(map, 0, sizeof(map));
        NitroPort_WideForcePictures(0);          /* the UI */
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[0 * 320 + 32] == BLUE);
        /* Line 0 carries on the plain lines next to it (lines 1-7: red).
         * Changed October 2026, as asked (a menu's panels reaching the
         * edge left black blocks beside them); was GREY: nothing beside a
         * line whose edge isn't plain. */
        CHECK(wide[0 * 320 + 31] == RED);
        CHECK(wide[5 * 320 + 31] == RED);        /* (a plain edge still goes on) */
        CHECK(wide[20 * 320 + 31] == GREY);      /* (nothing at the edge: nothing beside it) */
        NitroPort_WideForcePictures(1);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[0 * 320 + 32] == BLUE);
        CHECK(wide[0 * 320 + 33] == RED);
        CHECK(wide[0 * 320 + 40] == BLUE);
        /* Not mirrored any more (October 2026: nothing mirrored or
         * stretched; was the DS's 0, 7, 8 at x -1, -8, -9): nothing */
        CHECK(wide[0 * 320 + 31] == GREY);
        CHECK(wide[0 * 320 + 24] == GREY);
        CHECK(wide[0 * 320 + 16] == GREY);
        CHECK(wide[0 * 320 + 0] == GREY);
        /* Line 5 is plain for 8 pixels only (tile 0; tile 1's pixel 0 is
         * blue): on a picture screen that's part of the picture, not a plain
         * edge, so it doesn't go on either. (Was: it went on, as on the UI's
         * screens; that drew the opening strip's ovals out into lines,
         * October 2026.) */
        CHECK(wide[5 * 320 + 31] == GREY);
        CHECK(wide[5 * 320 + 0] == GREY);
        /* plain for a band's width (tiles 0-3 red): it goes on */
        for (i = 0; i < 32 * 32; i++) {
            map[i] = (i < 4) ? 1 : (i == 4) ? 2 : 0;
        }
        GX_LoadBG1Scr(map, 0, sizeof(map));
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[5 * 320 + 31] == RED);
        CHECK(wide[5 * 320 + 0] == RED);
        /* A picture that stops short of the edge (the title's logo) isn't
         * mirrored: tile 0 empty, tile 1 red. */
        for (i = 0; i < 32 * 32; i++) {
            map[i] = (i == 1) ? 1 : 0;
        }
        GX_LoadBG1Scr(map, 0, sizeof(map));
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[0 * 320 + 40] == BLUE);
        CHECK(wide[0 * 320 + 41] == RED);
        CHECK(wide[0 * 320 + 31] == GREY);
        CHECK(wide[0 * 320 + 23] == GREY);
        NitroPort_WideForcePictures(-1);
        split.anchorWindows = 0;
    }
}

/* Hand-drawn pictures (nitro_port_wideart.h): a BG's key, a picture made
 * for it, loaded and drawn in the bands (or all of it), moved with the
 * scroll; another BG's art isn't this one's. */
/* kind: NITRO_WIDE_ART_FULL, NITRO_WIDE_ART_LOOP */
static void WriteArtKind(const char *dir, uint64_t key, int hofs, int vofs, int kind, const u16 *pixels)
{
    static uint8_t rgba[320 * 192 * 4];
    char path[512];
    int i;

    for (i = 0; i < 320 * 192; i++) {
        u16 c = pixels[i];

        rgba[i * 4 + 0] = (uint8_t)((c & 31) << 3);
        rgba[i * 4 + 1] = (uint8_t)(((c >> 5) & 31) << 3);
        rgba[i * 4 + 2] = (uint8_t)(((c >> 10) & 31) << 3);
        rgba[i * 4 + 3] = (c & 0x8000) ? 255 : 0;
    }
    snprintf(path, sizeof(path), "%s/%016llx_%d_%d%s%s.png", dir, (unsigned long long)key, hofs, vofs,
             (kind & NITRO_WIDE_ART_FULL) ? "_full" : "", (kind & NITRO_WIDE_ART_LOOP) ? "_loop" : "");
    CHECK(NitroPort_WideArtWritePng(path, rgba, 320, 192) == 0);
}

/* A PNG's oFFs chunk (x, y pixels: where its top-left goes) put in after
 * its header, as the editor writes it. */
static void AddPngOffset(const char *path, int x, int y)
{
    static uint8_t bytes[64 * 1024];
    uint8_t chunk[21];
    uint32_t crc = 0xFFFFFFFFu;
    size_t n;
    int i, k;
    FILE *f = fopen(path, "rb");

    CHECK(f != NULL);
    if (f == NULL) {
        return;
    }
    n = fread(bytes, 1, sizeof(bytes), f);
    fclose(f);
    CHECK(n > 33 && n < sizeof(bytes));
    chunk[0] = chunk[1] = chunk[2] = 0;
    chunk[3] = 9;
    memcpy(chunk + 4, "oFFs", 4);
    for (i = 0; i < 4; i++) {
        chunk[8 + i] = (uint8_t)((uint32_t)x >> (24 - 8 * i));
        chunk[12 + i] = (uint8_t)((uint32_t)y >> (24 - 8 * i));
    }
    chunk[16] = 0;
    for (i = 4; i < 17; i++) {
        crc ^= chunk[i];
        for (k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
        }
    }
    crc ^= 0xFFFFFFFFu;
    for (i = 0; i < 4; i++) {
        chunk[17 + i] = (uint8_t)(crc >> (24 - 8 * i));
    }
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f == NULL) {
        return;
    }
    fwrite(bytes, 1, 33, f);   /* (the signature and IHDR) */
    fwrite(chunk, 1, sizeof(chunk), f);
    fwrite(bytes + 33, 1, n - 33, f);
    fclose(f);
}

static void WriteArt(const char *dir, uint64_t key, int hofs, int vofs, int full, const u16 *pixels)
{
    WriteArtKind(dir, key, hofs, vofs, full ? NITRO_WIDE_ART_FULL : 0, pixels);
}

static void test_wide_art(void)
{
    static u16 wide[320 * 192], over[320 * 192], art[320 * 192], layerPx[320 * 192];
    static u8 overAlpha[320 * 192];
    static u8 tiles[96];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, BLUE };
    char dir[] = "/tmp/wideartXXXXXX";
    NitroRender2DSplit split;
    uint64_t key, key2;
    int hofs, vofs, prio, full, i, x;

    /* file names */
    CHECK(NitroPort_WideArtParseName("0123456789abcdef_12_3.png", &key, &hofs, &vofs, &full) &&
          key == 0x0123456789abcdefull && hofs == 12 && vofs == 3 && !full);
    CHECK(NitroPort_WideArtParseName("0123456789ABCDEF_0_0_full.png", &key, &hofs, &vofs, &full) && full);
    CHECK(NitroPort_WideArtParseName("0123456789abcdef_0_0_full_loop.png", &key, &hofs, &vofs, &full) &&
          full == (NITRO_WIDE_ART_FULL | NITRO_WIDE_ART_LOOP));
    CHECK(NitroPort_WideArtParseName("0123456789abcdef_0_0_loop.png", &key, &hofs, &vofs, &full) &&
          full == NITRO_WIDE_ART_LOOP);
    CHECK(!NitroPort_WideArtParseName("0123456789abcdef_0_0.bmp", &key, &hofs, &vofs, &full));
    CHECK(!NitroPort_WideArtParseName("0123456789abcde_0_0.png", &key, &hofs, &vofs, &full));
    CHECK(!NitroPort_WideArtParseName("screen.png", &key, &hofs, &vofs, &full));

    /* BG1: tile 1 (red) over the map's left half, empty on the right */
    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = (i % 32) < 16 ? 1 : 0;
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));
    CHECK(NitroPort_Render2DLayer(0, 1, &split, layerPx, &key, &hofs, &vofs, &prio));
    CHECK(key != 0 && hofs == 0 && vofs == 0);
    CHECK(layerPx[5 * 320 + 40] == (RED | 0x8000));
    CHECK(!NitroPort_Render2DLayer(0, 2, &split, layerPx, &key2, &hofs, &vofs, &prio));   /* BG2 off */
    /* the same art elsewhere in VRAM: the same key */
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                     GX_BG_CHARBASE_0x08000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    CHECK(NitroPort_Render2DLayer(0, 1, &split, layerPx, &key2, &hofs, &vofs, &prio) && key2 == key);
    /* different art: a different key */
    map[0] = 2;
    GX_LoadBG1Scr(map, 0, sizeof(map));
    CHECK(NitroPort_Render2DLayer(0, 1, &split, layerPx, &key2, &hofs, &vofs, &prio) && key2 != key);
    map[0] = 1;
    GX_LoadBG1Scr(map, 0, sizeof(map));

    /* a picture for it: blue bands, a green middle (shows only as _full) */
    CHECK(mkdtemp(dir) != NULL);
    for (i = 0; i < 320 * 192; i++) {
        x = i % 320;
        art[i] = (x < 32 || x >= 288) ? (BLUE | 0x8000) : (RGB(0, 31, 0) | 0x8000);
    }
    art[10 * 320 + 3] = 0;   /* a transparent pixel */
    WriteArt(dir, key, 0, 0, 0, art);
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 0] == BLUE);            /* the bands: the picture */
    CHECK(wide[5 * 320 + 319] == BLUE);
    CHECK(wide[10 * 320 + 3] == GREY);           /* (transparent: the backdrop) */
    CHECK(wide[5 * 320 + 40] == RED);            /* the middle: the game's own */
    CHECK(wide[5 * 320 + 200] == GREY);
    /* scrolled 8 pixels right since: the picture moves 8 left with it */
    art[5 * 320 + 12] = RED | 0x8000;
    WriteArt(dir, key, 0, 0, 0, art);
    NitroPort_WideArtLoad(dir);
    G2_SetBG1Offset(8, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 4] == RED);
    CHECK(wide[5 * 320 + 12] == BLUE);
    /* Past the picture's right: the map goes round (256 pixels: a text
     * BG wraps), and so does the picture: canvas x 315 is the picture's
     * x 323, the map's place of its x 67, green. (Was: nothing, the
     * backdrop; that cut off the intro's scrolling strips.) */
    CHECK(wide[5 * 320 + 315] == RGB(0, 31, 0));
    /* ... and scrolled back 8: the left band's x 0 is the picture's -8,
     * the same place of the map as its 248, green */
    G2_SetBG1Offset(512 - 8, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 0] == RGB(0, 31, 0));
    CHECK(wide[5 * 320 + 20] == RED);            /* (the picture's 12, 8 on) */
    G2_SetBG1Offset(0, 0);
    /* the whole picture: the middle too */
    WriteArt(dir, key, 0, 0, 1, art);
    NitroPort_WideArtLoad(dir);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 40] == RGB(0, 31, 0));
    CHECK(wide[5 * 320 + 0] == BLUE);
    /* the DS's own screen (no wider canvas): no art */
    NitroPort_Render2D(0, sTop);
    CHECK(sTop[5 * 256 + 8] == RED);
    /* a capture of the screen: the folder and its files */
    {
        char made[512], path[600];
        FILE *f;
        char line[256];
        int found = 0;

        NitroPort_SetWideScreen(32);
        CHECK(NitroPort_WideArtCapture(dir, made, sizeof(made)) == 0);
        snprintf(path, sizeof(path), "%s/info.txt", made);
        f = fopen(path, "r");
        CHECK(f != NULL);
        while (f != NULL && fgets(line, sizeof(line), f) != NULL) {
            unsigned long long k;
            int b;

            if (sscanf(line, "bg %d prio %*d key %llx", &b, &k) == 2 && b == 1 && k == key) {
                found = 1;
            }
        }
        if (f != NULL) {
            fclose(f);
        }
        CHECK(found);
        snprintf(path, sizeof(path), "%s/bg1.png", made);
        CHECK(access(path, F_OK) == 0);
        snprintf(path, sizeof(path), "%s/screen.png", made);
        CHECK(access(path, F_OK) == 0);
        NitroPort_SetWideScreen(0);
    }
    NitroPort_WideArtLoad("/nonexistent");
    CHECK(NitroPort_WideArtCount() == 0);
    {
        char cmd[600];

        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        CHECK(system(cmd) == 0);
    }
}

/* Built-in pictures (NitroPort_WideArtBuiltIn): none, but in the test
 * below. */
static const NitroWideArtFile *sTestBuiltIn;
static int sTestBuiltInCount;

const NitroWideArtFile *NitroPort_WideArtBuiltIn(int *count)
{
    *count = sTestBuiltInCount;
    return sTestBuiltIn;
}

/* Wide art without the game's art: a picture shared as its screen shows
 * (NitroPort_Render2DShareArt) has the BG's own pixels where it had them
 * (NITRO_WIDE_ART_GAME), its own elsewhere; drawn, the BG's own pixels go
 * back there (from the map where the picture was made, also when the BG
 * has scrolled since); built into the program it's the same, and a file of
 * that name in the folder takes its place. */
static void test_wide_art_shared(void)
{
    static u16 wide[320 * 192], over[320 * 192], art[320 * 192], layerPx[320 * 192];
    static u8 overAlpha[320 * 192];
    static u8 tiles[96];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, BLUE };
    char dir[] = "/tmp/wideshareXXXXXX", share[600], name[64], path[700];
    NitroRender2DSplit split;
    const u16 *got;
    uint64_t key;
    int hofs, vofs, prio, full, i, x, y, game = 0, mine = 0, wrong = 0;

    /* BG1: red (tile 1) on the map's left half, nothing on its right */
    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = (i % 32) < 16 ? 1 : 0;
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    NitroPort_SetWideScreen(32);
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));
    CHECK(NitroPort_Render2DLayer(0, 1, &split, layerPx, &key, &hofs, &vofs, &prio));
    /* a whole picture made at scroll 0: the BG's own in the middle (its
     * tiles' red, a blue pixel at each one's top left; one red pixel
     * painted green), blue bands; transparent where the BG isn't (the
     * map's right half). The game's own pixels in it: those the same as
     * the BG's as the port draws it there (the middle's), or as its map
     * goes on past the DS's edges (the right band's blue pixels over the
     * tiles' blue corners, the map's left half again; nothing in the left
     * band: the right half, empty). */
    for (y = 0; y < 192; y++) {
        for (x = 0; x < 320; x++) {
            u16 c = (x < 32 || x >= 288) ? (BLUE | 0x8000) : layerPx[y * 320 + x];

            art[y * 320 + x] = c;
            game += (c & 0x8000) && layerPx[y * 320 + x] == c;
        }
    }
    game--;
    art[20 * 320 + 50] = (RGB(0, 31, 0) | 0x8000);
    {
        int expected = game + 4 * 24, moved = 0;

        game = 0;
    CHECK(mkdtemp(dir) != NULL);
    WriteArtKind(dir, key, 0, 0, NITRO_WIDE_ART_FULL, art);
    snprintf(name, sizeof(name), "%016llx_0_0_full.png", (unsigned long long)key);
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    CHECK(NitroPort_WideArtUnshared() == 1);
    /* shared as the screen shows */
    CHECK(NitroPort_Render2DShareArt(0) == 1);
    CHECK(NitroPort_WideArtUnshared() == 0);
    CHECK(NitroPort_Render2DShareArt(0) == 0);   /* (once) */
    snprintf(share, sizeof(share), "%s/share", dir);
    snprintf(path, sizeof(path), "%s/%s", share, name);
    CHECK(access(path, F_OK) == 0);
    /* what it holds: the map's red left out, the rest kept */
    CHECK(NitroPort_WideArtLoad(share) == 1);
    got = NitroPort_WideArtFind(key, &hofs, &vofs, &full);
    CHECK(got != NULL);
    for (i = 0; got != NULL && i < 320 * 192; i++) {
        if (NitroPort_WideArtIsGame(got[i])) {
            game++;
            moved += got[i] != NITRO_WIDE_ART_GAME;
            wrong += !(art[i] & 0x8000);
        } else {
            mine += (got[i] & 0x8000) != 0;
            wrong += got[i] != art[i];
        }
    }
    CHECK(wrong == 0);
    CHECK(game == expected && game > 100 * 192);
    CHECK(moved == 0);   /* (nothing of it the BG's moved: its own art isn't) */
    CHECK(game + mine == 128 * 192 + 64 * 192);   /* (every opaque pixel one or the other) */
    }
    /* drawn from the shared picture: the same as from the whole one */
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 40] == RED);          /* the game's own, back */
    CHECK(wide[20 * 320 + 50] == RGB(0, 31, 0));   /* the green kept */
    CHECK(wide[5 * 320 + 3] == BLUE);
    CHECK(wide[5 * 320 + 200] == GREY);        /* (transparent: the backdrop) */
    /* scrolled 8 right since: the picture moves 8 left with it, the red
     * from the map where it was made */
    G2_SetBG1Offset(8, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 32] == RED);          /* (the picture's x 40) */
    CHECK(wide[20 * 320 + 42] == RGB(0, 31, 0));
    CHECK(wide[5 * 320 + 151] == RED);         /* (its 159, the last red) */
    CHECK(wide[5 * 320 + 152] == GREY);
    G2_SetBG1Offset(0, 0);
    /* built in: the same */
    {
        static unsigned char bytes[400000];
        static NitroWideArtFile file;
        FILE *f = fopen(path, "rb");
        size_t n = f != NULL ? fread(bytes, 1, sizeof(bytes), f) : 0;

        if (f != NULL) {
            fclose(f);
        }
        CHECK(n > 0 && n < sizeof(bytes));
        file.name = name;
        file.data = bytes;
        file.size = (unsigned)n;
        sTestBuiltIn = &file;
        sTestBuiltInCount = 1;
        CHECK(NitroPort_WideArtLoad("/nonexistent") == 1);
        CHECK(NitroPort_WideArtUnshared() == 0);   /* (built in: nothing to share) */
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[5 * 320 + 40] == RED);
        CHECK(wide[20 * 320 + 50] == RGB(0, 31, 0));
        CHECK(wide[5 * 320 + 3] == BLUE);
        /* the folder's of the same name in its place (and to share) */
        art[20 * 320 + 50] = BLUE | 0x8000;
        WriteArtKind(dir, key, 0, 0, NITRO_WIDE_ART_FULL, art);
        CHECK(NitroPort_WideArtLoad(dir) == 1);
        CHECK(NitroPort_WideArtUnshared() == 1);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[20 * 320 + 50] == BLUE);
        sTestBuiltIn = NULL;
        sTestBuiltInCount = 0;
    }
    /* A picture of the BG moved along (the editor's Move tool: the
     * opening's Pokemon moved so that they come in from the wide screen's
     * edge), made at scroll 16: its pixels the BG's own from 24 further
     * left (the green one its own). Shared, they're the game's own, moved
     * (the plain red matching where it is, the rest from 24 (or 8, 16: the
     * tiles repeat) further left); drawn, the same picture. */
    {
        static u16 art2[320 * 192];
        uint64_t key2;
        const u16 *got2;
        static u16 unclippedPx[320 * 192];
        int opaque = 0, moved = 0, expected = 0;

        NitroPort_WideArtLoad("/nonexistent");   /* (the BG's own, without the first picture) */
        G2_SetBG1Offset(16, 0);
        CHECK(NitroPort_Render2DLayer(0, 1, &split, layerPx, &key2, &hofs, &vofs, &prio));
        CHECK(key2 == key);
        for (y = 0; y < 192; y++) {
            for (x = 0; x < 320; x++) {
                u16 c = (x < 32 || x >= 288) ? (BLUE | 0x8000) : x >= 32 + 24 ? layerPx[y * 320 + x - 24] : 0;

                art2[y * 320 + x] = c;
                opaque += (c & 0x8000) != 0;
            }
        }
        art2[20 * 320 + 50] = (RGB(0, 31, 0) | 0x8000);
        opaque++;
        /* (its own: the green, and the bands' blue but where the map, going
         * on past the DS's edges, has its tiles' blue corners) */
        {
            NitroRender2DSplit unclipped = split;

            unclipped.clip[1] = 0;
            CHECK(NitroPort_Render2DLayer(0, 1, &unclipped, unclippedPx, &key2, &hofs, &vofs, &prio));
            for (i = 0; i < 320 * 192; i++) {
                if ((i % 320 < 32 || i % 320 >= 288) && unclippedPx[i] != art2[i]) {
                    expected++;
                }
            }
            expected++;
        }
        WriteArtKind(dir, key, 16, 0, NITRO_WIDE_ART_FULL, art2);
        CHECK(NitroPort_WideArtLoad(dir) == 2);
        CHECK(NitroPort_WideArtUnshared() == 2);   /* (the first, changed above, again) */
        CHECK(NitroPort_Render2DShareArt(0) == 2);
        CHECK(NitroPort_WideArtLoad(share) == 2);
        got2 = NitroPort_WideArtFindNear(key, 16, 0, 256, 256, 256, 192, &hofs, &vofs, &full);
        CHECK(got2 != NULL && hofs == 16);
        game = mine = moved = wrong = 0;
        for (i = 0; got2 != NULL && i < 320 * 192; i++) {
            if (NitroPort_WideArtIsGame(got2[i])) {
                game++;
                moved += got2[i] != NITRO_WIDE_ART_GAME;
                wrong += !(art2[i] & 0x8000) || NitroPort_WideArtGameDx(got2[i]) < 0 ||
                         NitroPort_WideArtGameDx(got2[i]) > 24 || NitroPort_WideArtGameDy(got2[i]) != 0;
            } else {
                mine += (got2[i] & 0x8000) != 0;
                wrong += got2[i] != art2[i];
            }
        }
        CHECK(wrong == 0);
        CHECK(moved == 24 * 192);   /* (the stretch past the map's red: moved) */
        CHECK(mine == expected && game + mine == opaque);
        NitroPort_Render2DSplit(0, wide, &split);
        for (y = 0; y < 192; y++) {
            for (x = 32; x < 288; x++) {
                u16 c = art2[y * 320 + x];

                wrong += (c & 0x8000) ? wide[y * 320 + x] != (c & 0x7FFF) : wide[y * 320 + x] != GREY;
            }
        }
        CHECK(wrong == 0);
        CHECK(wide[5 * 320 + 160] == RED);   /* (the map's red ends at 143 here: moved) */
        G2_SetBG1Offset(0, 0);
    }
    NitroPort_SetWideScreen(0);
    NitroPort_WideArtLoad("/nonexistent");
    CHECK(NitroPort_WideArtCount() == 0);
    {
        char cmd[600];

        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        CHECK(system(cmd) == 0);
    }
}

/* A shared picture of a BG the port splits (a plain middle, decorated
 * sides: the halves to the screen's edges, the middle widened): its
 * pixels the game's own are told from the BG's own layout, as the BG
 * is drawn with a picture (the plain one, its map going on past the DS's
 * edges), not the split (the split moves the sides: the game's own pixel
 * drawn back there would be another's). */
static void test_wide_art_split_bg(void)
{
    static u16 wide[320 * 192], over[320 * 192], art[320 * 192];
    static u8 overAlpha[320 * 192];
    static u8 tiles[3 * 32];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, BLUE, GREEN };
    char dir[] = "/tmp/widesplitXXXXXX", share[600];
    NitroRender2DSplit split;
    uint64_t key;
    const u16 *got;
    int hofs, vofs, full, prio, i, x, y, game = 0, mine = 0, wrong = 0;

    Reset();
    /* tile 1: red, blue at its top left and at the left of its row 4 (so
     * that the sides aren't plain on the lines DecideSplits looks at);
     * tile 2: green, plain; the map's columns 12-19 (the DS's x 96-159)
     * green, the rest tile 1 */
    MakeTile4(tiles + 32, 1);
    tiles[32 + 16] = (u8)((1 << 4) | 2);
    MakeTile4(tiles + 64, 3);
    tiles[64] = (u8)((3 << 4) | 3);
    for (i = 0; i < 32 * 32; i++) {
        int col = i % 32;

        map[i] = (u16)(col >= 12 && col < 20 ? 2 : 1);
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    NitroPort_SetWideScreen(32);
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));
    split.over = over;
    split.overAlpha = overAlpha;
    /* without a picture: split (the left half at the left edge: its green
     * from x 96; the right half's green ends at x 223) */
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 100] == GREEN);
    CHECK(wide[20 * 320 + 201] == GREEN);
    /* a whole picture of the plain layout (the map at the DS's x 0-255,
     * nothing in the bands), one pixel its own */
    for (y = 0; y < 192; y++) {
        for (x = 32; x < 288; x++) {
            int mx = x - 32, col = mx / 8;
            u16 c = col >= 12 && col < 20 ? GREEN
                    : (mx % 8 == 0 && (y % 8 == 0 || y % 8 == 4)) ? BLUE
                                                                   : RED;

            art[y * 320 + x] = (u16)(c | 0x8000);
        }
    }
    art[20 * 320 + 150] = (u16)(GREY | 0x8000);
    CHECK(NitroPort_Render2DLayer(0, 1, &split, over, &key, &hofs, &vofs, &prio));
    CHECK(mkdtemp(dir) != NULL);
    WriteArtKind(dir, key, 0, 0, NITRO_WIDE_ART_FULL, art);
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    CHECK(NitroPort_Render2DShareArt(0) == 1);
    snprintf(share, sizeof(share), "%s/share", dir);
    CHECK(NitroPort_WideArtLoad(share) == 1);
    got = NitroPort_WideArtFind(key, &hofs, &vofs, &full);
    CHECK(got != NULL);
    for (i = 0; got != NULL && i < 320 * 192; i++) {
        if (NitroPort_WideArtIsGame(got[i])) {
            game++;
            wrong += got[i] != NITRO_WIDE_ART_GAME;
        } else if (got[i] & 0x8000) {
            mine++;
        }
    }
    CHECK(wrong == 0 && game == 256 * 192 - 1 && mine == 1);   /* (told from the plain layout: all of it) */
    /* drawn: the picture as made (the plain layout), the grey pixel */
    NitroPort_Render2DSplit(0, wide, &split);
    wrong = 0;
    for (y = 0; y < 192; y++) {
        for (x = 32; x < 288; x++) {
            wrong += wide[y * 320 + x] != (art[y * 320 + x] & 0x7FFF);
        }
    }
    CHECK(wrong == 0);
    CHECK(wide[20 * 320 + 100] == RED);   /* (not split: the map's x 68) */
    CHECK(wide[20 * 320 + 201] == RED);
    CHECK(wide[20 * 320 + 150] == GREY);
    NitroPort_SetWideScreen(0);
    NitroPort_WideArtLoad("/nonexistent");
    {
        char cmd[600];

        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        CHECK(system(cmd) == 0);
    }
}

/* An H-blank effect (NitroPort_LineRegs): each line drawn with its own
 * registers, the BGs' scroll and the windows; the 3D's scroll on each line
 * for the compositor (scroll3dLine), only when the lines differ; the
 * snapshot taken with them. */
static void test_line_regs(void)
{
    static u8 tiles[64];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, BLUE };
    static u16 under[256 * 192], over[256 * 192];
    static u8 overAlpha[256 * 192];
    NitroRender2DSplit split;
    int i, y;

    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = (i % 32) < 16 ? 1 : 0;   /* red on the map's x 0-127 */
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    /* odd lines scrolled 8 left; line 100 with window 0 (x 0-49) showing
     * BG1, nothing outside it */
    for (y = 0; y < 192; y++) {
        memcpy(NitroPort_LineRegs.regs[0][y], NitroPort_IoReg, NITRO_LINE_REGS);
        memcpy(NitroPort_LineRegs.regs[1][y], NitroPort_IoReg + 0x1000, NITRO_LINE_REGS);
        if (y & 1) {
            NitroPort_LineRegs.regs[0][y][0x14] = 8;
        }
    }
    {
        u8 *l = NitroPort_LineRegs.regs[0][100];
        u32 dispcnt = (u32)l[0] | ((u32)l[1] << 8) | ((u32)l[2] << 16) | ((u32)l[3] << 24);

        dispcnt |= 0x2000;   /* window 0 */
        l[0] = (u8)dispcnt;
        l[1] = (u8)(dispcnt >> 8);
        l[0x40] = 50;        /* WIN0H: 0-50 */
        l[0x41] = 0;
        l[0x44] = 192;       /* WIN0V: 0-192 */
        l[0x45] = 0;
        l[0x48] = 0x02;      /* in: BG1 */
        l[0x4A] = 0x00;      /* out: nothing */
    }
    NitroPort_LineRegs.active = 1;
    NitroPort_Render2D(0, sTop);
    CHECK(sTop[0 * 256 + 124] == RED);    /* (the map's x 124) */
    CHECK(sTop[1 * 256 + 124] == GREY);   /* (its x 132: nothing, the backdrop) */
    CHECK(sTop[1 * 256 + 116] == RED);
    CHECK(sTop[2 * 256 + 124] == RED);
    CHECK(sTop[100 * 256 + 40] == RED);   /* (in window 0) */
    CHECK(sTop[100 * 256 + 60] == GREY);  /* (out of it) */
    CHECK(sTop[102 * 256 + 60] == RED);   /* (no window on the lines either side) */
    /* the snapshot has them too; and without them, the frame's own */
    NitroPort_Render2DTakeState(0);
    NitroPort_LineRegs.active = 0;
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.snapshot = 1;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(under[1 * 256 + 124] == GREY);
    CHECK(under[100 * 256 + 60] == GREY);
    CHECK(!split.scroll3dLines);   /* (no 3D) */
    split.snapshot = 0;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(under[1 * 256 + 124] == RED);
    CHECK(under[100 * 256 + 60] == RED);
    /* the 3D's scroll on each line (BG0, the 3D): lines 40-59 slid 16 left */
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1);
    for (y = 0; y < 192; y++) {
        memcpy(NitroPort_LineRegs.regs[0][y], NitroPort_IoReg, NITRO_LINE_REGS);
        memcpy(NitroPort_LineRegs.regs[1][y], NitroPort_IoReg + 0x1000, NITRO_LINE_REGS);
        if (y >= 40 && y < 60) {
            NitroPort_LineRegs.regs[0][y][0x10] = 16;
        }
    }
    NitroPort_LineRegs.active = 1;
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.has3d);
    CHECK(split.scroll3dLines);
    CHECK(split.scroll3d == 0 && split.scroll3dLine[39] == 0 && split.scroll3dLine[40] == 16 &&
          split.scroll3dLine[59] == 16 && split.scroll3dLine[60] == 0);
    NitroPort_LineRegs.active = 0;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(!split.scroll3dLines);
    GX_SetVisiblePlane(0);
}

/* Wide art for a group of OBJs (a sprite background): its key doesn't
 * change with where the OBJs are or where their tiles are, the picture
 * goes into the OBJ layer where no OBJ is, at the group's priority, and
 * moves with the group. */
static void test_wide_art_objs(void)
{
    static u16 wide[320 * 192], over[320 * 192], art[320 * 192], layerPx[320 * 192];
    static u8 overAlpha[320 * 192];
    static u8 tiles[4 * 32];
    static u16 objPltt[16 * 16];
    static GXOamAttr oam[128];
    char dir[] = "/tmp/wideartobjXXXXXX";
    NitroRender2DSplit split;
    NitroObjGroup groups[8], groups2[8];
    int n, i, x, g3 = -1;

    Reset();
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    MakeTile4(tiles, 1);
    MakeTile4(tiles + 32, 2);
    GX_LoadOBJ(tiles, 0, sizeof(tiles));
    objPltt[1] = BLUE;
    objPltt[2] = GREEN;
    objPltt[5 * 16 + 1] = RED;
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));
    /* the group behind: two 8x8 OBJs of palette 0, priority 3 */
    G2_SetOBJAttr(&oam[0], 60, 40, 3, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 0, 0);
    G2_SetOBJAttr(&oam[1], 100, 40, 3, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 1, 0, 0);
    /* another: palette 5, priority 0 */
    G2_SetOBJAttr(&oam[2], 10, 100, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 5, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_OBJ);
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));

    n = NitroPort_Render2DObjGroups(0, &split, groups, 8);
    CHECK(n == 2);
    for (i = 0; i < n; i++) {
        if (groups[i].group == (3 << 5)) {
            g3 = i;
        }
    }
    CHECK(g3 >= 0 && groups[g3].prio == 3 && groups[g3].count == 2);
    CHECK(NitroPort_Render2DObjLayer(0, 3 << 5, &split, layerPx));
    CHECK(layerPx[42 * 320 + 32 + 62] == (BLUE | 0x8000));      /* OBJ 0 */
    CHECK(layerPx[102 * 320 + 32 + 12] == 0);                     /* (the other group's) */
    CHECK(!NitroPort_Render2DObjLayer(0, 3 << 5 | 7, &split, layerPx));
    /* moved, in the other order, its tiles elsewhere: the same key */
    GX_LoadOBJ(tiles, 64, sizeof(tiles));
    G2_SetOBJAttr(&oam[0], 108, 50, 3, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 3, 0, 0);
    G2_SetOBJAttr(&oam[1], 68, 50, 3, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 2, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    CHECK(NitroPort_Render2DObjGroups(0, &split, groups2, 8) == 2);
    for (i = 0; i < 2; i++) {
        if (groups2[i].group == (3 << 5)) {
            CHECK(groups2[i].key == groups[g3].key);
            CHECK(groups2[i].x - groups[g3].x == 8 && groups2[i].y - groups[g3].y == 10);
        }
    }
    /* a different colour: a different key */
    objPltt[2] = RED;
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    CHECK(NitroPort_Render2DObjGroups(0, &split, groups2, 8) == 2);
    for (i = 0; i < 2; i++) {
        if (groups2[i].group == (3 << 5)) {
            CHECK(groups2[i].key != groups[g3].key);
        }
    }
    objPltt[2] = GREEN;
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    /* back where they were captured */
    G2_SetOBJAttr(&oam[0], 100, 40, 3, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 3, 0, 0);
    G2_SetOBJAttr(&oam[1], 60, 40, 3, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 2, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));

    /* its picture: yellow all over (bands only), a BG of priority 1 in
     * front of priority 3 hides it, the backdrop doesn't */
    CHECK(mkdtemp(dir) != NULL);
    for (i = 0; i < 320 * 192; i++) {
        art[i] = RGB(31, 31, 0) | 0x8000;
    }
    art[5 * 320 + 0] = RGB(31, 0, 31) | 0x8000;          /* (a mark, to see it move) */
    WriteArt(dir, groups[g3].key, groups[g3].x, groups[g3].y, 0, art);
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 0] == RGB(31, 0, 31));          /* the bands */
    CHECK(wide[5 * 320 + 3] == RGB(31, 31, 0));
    CHECK(wide[5 * 320 + 300] == RGB(31, 31, 0));
    CHECK(wide[5 * 320 + 100] != RGB(31, 31, 0));        /* not the middle */
    CHECK(wide[102 * 320 + 32 + 12] == RED);             /* the other group's OBJ */
    /* the group moved 8 right: so did the picture; its left 8 columns are
     * its x -8 to -1, a screen's width on (248-255): a strip of sprites
     * that scrolls round goes on. (Was: empty, which cut the intro's
     * strips short of the screen's edge.) */
    G2_SetOBJAttr(&oam[0], 108, 40, 3, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 3, 0, 0);
    G2_SetOBJAttr(&oam[1], 68, 40, 3, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 2, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 8] == RGB(31, 0, 31));
    CHECK(wide[5 * 320 + 3] == RGB(31, 31, 0));
    CHECK(wide[5 * 320 + 10] == RGB(31, 31, 0));
    /* the capture: an obj line for each group, and its picture */
    {
        char made[512], path[600], line[256];
        FILE *f;
        int found = 0;

        NitroPort_SetWideScreen(32);
        CHECK(NitroPort_WideArtCapture(dir, made, sizeof(made)) == 0);
        snprintf(path, sizeof(path), "%s/info.txt", made);
        f = fopen(path, "r");
        CHECK(f != NULL);
        while (f != NULL && fgets(line, sizeof(line), f) != NULL) {
            unsigned long long k;
            int g;

            if (sscanf(line, "obj %d prio 3 key %llx", &g, &k) == 2 && g == (3 << 5) && k == groups[g3].key) {
                found = 1;
            }
        }
        if (f != NULL) {
            fclose(f);
        }
        CHECK(found);
        snprintf(path, sizeof(path), "%s/obj%d.png", made, 3 << 5);
        CHECK(access(path, F_OK) == 0);
        NitroPort_SetWideScreen(0);
    }
    NitroPort_WideArtLoad("/nonexistent");
    {
        char cmd[600];

        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        CHECK(system(cmd) == 0);
    }
    (void)x;
}

/* Where a layer's pictures show: the one made nearest the layer's scroll,
 * not one of another part of its map; what was drawn in a picture's bands
 * never over the DS's part. */
static void test_wide_art_places(void)
{
    static u16 wide[320 * 192], over[320 * 192], art[320 * 192];
    static u8 overAlpha[320 * 192];
    static u8 tiles[96];
    static u16 map[32 * 64];
    static u16 pltt[16] = { GREY, RED, BLUE };
    char dir[] = "/tmp/wideartplXXXXXX";
    NitroRender2DSplit split;
    uint64_t key;
    int hofs, vofs, prio, i, x, y;
    const u16 SKY = RGB(0, 0, 31) | 0x8000, STRIP = RGB(0, 31, 0) | 0x8000, MADE = RGB(31, 0, 31) | 0x8000;
    static u16 layerPx[320 * 192];

    /* BG1, 256x512: red tiles (the sky) in the map's top half, blue (the
     * strip) in the bottom */
    Reset();
    MakeTile4(tiles + 32, 1);
    MakeTile4(tiles + 64, 2);
    for (i = 0; i < 32 * 64; i++) {
        map[i] = i < 32 * 32 ? 1 : 2;
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x512, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));
    CHECK(NitroPort_Render2DLayer(0, 1, &split, layerPx, &key, &hofs, &vofs, &prio));

    /* two pictures of it: the sky's (bands only) at vofs 0, the strip's at
     * 256; (going round with it: _loop, so their bands show wherever) */
    CHECK(mkdtemp(dir) != NULL);
    for (i = 0; i < 320 * 192; i++) {
        art[i] = SKY;
    }
    WriteArtKind(dir, key, 0, 0, NITRO_WIDE_ART_LOOP, art);
    for (i = 0; i < 320 * 192; i++) {
        art[i] = STRIP;
    }
    WriteArtKind(dir, key, 0, 256, NITRO_WIDE_ART_LOOP, art);
    CHECK(NitroPort_WideArtLoad(dir) == 2);
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 3] == (SKY & 0x7FFF));               /* at 0: the sky's */
    G2_SetBG1Offset(0, 256);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 3] == (STRIP & 0x7FFF));             /* at 256: the strip's */
    G2_SetBG1Offset(0, 100);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 3] == (SKY & 0x7FFF));               /* nearer the sky's */
    G2_SetBG1Offset(0, 200);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 320 + 3] == (STRIP & 0x7FFF));           /* nearer the strip's (line 100: map line 300) */
    /* the strip's picture of its bands only (its middle clear), moved round
     * with the strip so far that its middle comes in beside the DS's
     * screen: there the BG's own pixels, what the middle was (the
     * opening's blue strip, 2026-10-23: nothing there before) */
    for (y = 0; y < 192; y++) {
        for (x = 0; x < 320; x++) {
            art[y * 320 + x] = (x >= 32 && x < 288) ? 0 : STRIP;
        }
    }
    WriteArtKind(dir, key, 0, 256, NITRO_WIDE_ART_LOOP, art);
    CHECK(NitroPort_WideArtLoad(dir) == 2);
    G2_SetBG1Offset(8, 256);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 320 + 3] == (STRIP & 0x7FFF));           /* its band, moved 8 */
    CHECK(wide[100 * 320 + 26] == BLUE);                      /* its middle come in: the BG's own */
    G2_SetBG1Offset(100, 256);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 320 + 3] == BLUE && wide[100 * 320 + 300] == BLUE);
    for (i = 0; i < 320 * 192; i++) {
        art[i] = STRIP;
    }
    G2_SetBG1Offset(0, 200);
    /* not going round (the usual): its bands only where it was made */
    {
        char path[600];

        snprintf(path, sizeof(path), "%s/%016llx_0_256_loop.png", dir, (unsigned long long)key);
        remove(path);
        snprintf(path, sizeof(path), "%s/%016llx_0_0_loop.png", dir, (unsigned long long)key);
        remove(path);
    }
    WriteArt(dir, key, 0, 256, 0, art);
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 320 + 3] == (STRIP & 0x7FFF));           /* 56 down: there (up and down doesn't matter) */
    G2_SetBG1Offset(40, 256);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 320 + 3] == GREY);                       /* 40 sideways: none */
    G2_SetBG1Offset(4, 252);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 320 + 3] == (STRIP & 0x7FFF));           /* 4 sideways: there */

    /* only one picture, a screen or more away: not used (the port's own
     * band, here the plain edge going on) */
    WriteArtKind(dir, key, 0, 0, NITRO_WIDE_ART_LOOP, art);   /* (the strip colour at 0) */
    {
        char path[600];

        snprintf(path, sizeof(path), "%s/%016llx_0_256.png", dir, (unsigned long long)key);
        remove(path);
    }
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    G2_SetBG1Offset(0, 256);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 3] == BLUE);
    G2_SetBG1Offset(0, 0);

    /* a whole picture: its own middle (purple), green bands; scrolled 20
     * right, its right band doesn't come over the DS's part: the BG's own
     * there */
    for (y = 0; y < 192; y++) {
        for (x = 0; x < 320; x++) {
            art[y * 320 + x] = (x >= 32 && x < 288) ? MADE : STRIP;
        }
    }
    WriteArt(dir, key, 0, 0, 1, art);
    {
        char path[600];

        snprintf(path, sizeof(path), "%s/%016llx_0_0_loop.png", dir, (unsigned long long)key);
        remove(path);
    }
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 100] == (MADE & 0x7FFF));
    CHECK(wide[5 * 320 + 300] == (STRIP & 0x7FFF));
    /* Scrolled 20 right (October 2026: a whole picture is the whole
     * layer, moved with it, so that a Pokemon sliding in isn't cut at the
     * DS's edge; was: the picture's middle only, the map's own beside it,
     * nothing in the bands): its right band 20 to the left, over the DS's
     * part; past its right edge the map's own. */
    G2_SetBG1Offset(20, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 100] == (MADE & 0x7FFF));            /* the picture's middle, moved */
    CHECK(wide[5 * 320 + 280] == (STRIP & 0x7FFF));           /* its band */
    CHECK(wide[5 * 320 + 300] == RED);                        /* past it: the map's own */
    CHECK(wide[5 * 320 + 12] == (MADE & 0x7FFF));
    CHECK(wide[5 * 320 + 5] == (STRIP & 0x7FFF));             /* its left band, 20 on */
    G2_SetBG1Offset(4, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 300] == (STRIP & 0x7FFF));           /* 4 away: the bands */
    G2_SetBG1Offset(0, 0);

    NitroPort_WideArtLoad("/nonexistent");
    {
        char cmd[600];

        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        CHECK(system(cmd) == 0);
    }
}

/* A whole picture of a layer that slides in (the opening's Pokemon): the
 * whole layer from the picture, moved with it, never cut at the DS's edge;
 * its slide widened so that it comes in from the wide screen's edge, and
 * what's waiting beyond the DS's edge stays hidden. */
static void test_wide_art_sliding(void)
{
    static u16 wide[320 * 192], over[320 * 192], art[320 * 192], layerPx[320 * 192];
    static u8 overAlpha[320 * 192];
    static u8 tiles[96];
    static u16 map[64 * 32];
    static u16 pltt[16] = { GREY, RED, BLUE };
    const u16 MON = RGB(31, 20, 0) | 0x8000;
    char dir[] = "/tmp/wideartslXXXXXX";
    NitroRender2DSplit split;
    uint64_t key;
    int hofs, vofs, prio, i, x, y, left, right;

    /* the widening itself: a picture whose opaque columns are 150-199 */
    CHECK(NitroPort_WideArtMovedOffset(0, 150, 200) == 0);
    CHECK(NitroPort_WideArtMovedOffset(50, 150, 200) == 50);      /* well inside: as far */
    CHECK(NitroPort_WideArtMovedOffset(106, 150, 200) == 106);
    CHECK(NitroPort_WideArtMovedOffset(122, 150, 200) == 138);    /* the last 32: twice as far */
    CHECK(NitroPort_WideArtMovedOffset(138, 150, 200) == 170);    /* at the DS's edge: at the wide one's */
    CHECK(NitroPort_WideArtMovedOffset(152, 150, 200) == 184);    /* beyond: 32 more */
    CHECK(NitroPort_WideArtMovedOffset(-50, 150, 200) == -50);    /* going left: the same */
    CHECK(NitroPort_WideArtMovedOffset(-168, 150, 200) == -200);  /* right edge at the DS's: at the screen's */
    for (i = 0; i <= 260; i++) {                                  /* never back, never cut */
        int a = NitroPort_WideArtMovedOffset(i, 150, 200), b = NitroPort_WideArtMovedOffset(i + 1, 150, 200);

        CHECK(b >= a);
        CHECK((150 + i < 288) || (150 + a >= 320));               /* hidden on the DS: hidden */
        CHECK(-NitroPort_WideArtMovedOffset(-i, 150, 200) >= i);
    }

    /* BG1, 512x256, a tile far off (map x 400) so it has art */
    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 64 * 32; i++) {
        map[i] = 0;
    }
    map[32 * 32 + 18] = 1;   /* (the right 256x256 screen block, column 18) */
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_512x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));
    CHECK(NitroPort_Render2DLayer(0, 1, &split, layerPx, &key, &hofs, &vofs, &prio));

    /* its whole picture at scroll 0: a Pokemon at columns 150-199, its
     * right edge marked blue */
    CHECK(mkdtemp(dir) != NULL);
    for (y = 0; y < 192; y++) {
        for (x = 0; x < 320; x++) {
            art[y * 320 + x] = (x >= 150 && x < 200) ? (x == 199 ? (BLUE | 0x8000) : MON) : 0;
        }
    }
    WriteArt(dir, key, 0, 0, 1, art);
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 150] == (MON & 0x7FFF));
    CHECK(NitroPort_WideArtExtent(NitroPort_WideArtFindNear(key, 0, 0, 512, 256, 256, 192, &hofs, &vofs, &i),
                                  &left, &right) && left == 150 && right == 200);
    /* waiting beyond the DS's edge (152 to the right: its columns 302-351,
     * on the DS hidden): hidden on the wide screen too */
    G2_SetBG1Offset(512 - 152, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    for (x = 0; x < 320; x++) {
        CHECK(wide[5 * 320 + x] == GREY);
    }
    /* coming in, 122 to the right (the DS shows its columns 272-287): 138
     * on the wide screen, whole up to its edge */
    G2_SetBG1Offset(512 - 122, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 287] == GREY);
    CHECK(wide[5 * 320 + 288] == (MON & 0x7FFF));
    CHECK(wide[5 * 320 + 319] == (MON & 0x7FFF));
    /* 50 to the right: where the DS has it, whole (its blue right edge at
     * 249, inside), the BG's own past the picture */
    G2_SetBG1Offset(512 - 50, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 199] == GREY);
    CHECK(wide[5 * 320 + 200] == (MON & 0x7FFF));
    CHECK(wide[5 * 320 + 249] == BLUE);
    CHECK(wide[5 * 320 + 250] == GREY);
    /* 100 to the right: its edge in the right band, not cut at the DS's */
    G2_SetBG1Offset(512 - 100, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 290] == (MON & 0x7FFF));
    CHECK(wide[5 * 320 + 299] == BLUE);
    G2_SetBG1Offset(0, 0);

    /* Two pictures of it, each cut by the wide screen's right edge (the
     * opening's Torterra): at 0, columns 200-319; at 452 (60 to the right),
     * green, 260-319. At 464 the nearer one, moved 12 left, would show its
     * cut edge at 308: the one at 0 instead, moved 48 right. */
    for (y = 0; y < 192; y++) {
        for (x = 0; x < 320; x++) {
            art[y * 320 + x] = x >= 200 ? MON : 0;
        }
    }
    WriteArt(dir, key, 0, 0, 1, art);
    for (y = 0; y < 192; y++) {
        for (x = 0; x < 320; x++) {
            art[y * 320 + x] = x >= 260 ? (GREEN | 0x8000) : 0;
        }
    }
    WriteArt(dir, key, 452, 0, 1, art);
    CHECK(NitroPort_WideArtLoad(dir) == 2);
    G2_SetBG1Offset(456, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 312] == GREEN);                      /* 4 from 452: that one */
    G2_SetBG1Offset(464, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[5 * 320 + 312] == (MON & 0x7FFF));             /* the one at 0, not cut */
    CHECK(wide[5 * 320 + 247] == GREY);
    CHECK(wide[5 * 320 + 248] == (MON & 0x7FFF));
    G2_SetBG1Offset(0, 0);

    NitroPort_WideArtLoad("/nonexistent");
    {
        char cmd[600];

        snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
        CHECK(system(cmd) == 0);
    }
}

/* A window over the screen from 0 to 255 (the DS's register can't say
 * 256: its last column is left out) covers the wider screen's bands too. */
static void test_wide_window_edges(void)
{
    static u16 wide[320 * 192], over[320 * 192];
    static u8 overAlpha[320 * 192];
    static u8 tiles[64];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED };
    NitroRender2DSplit split;
    int i;

    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 1;
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    G2_SetWnd0Position(0, 32, 255, 160);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG1, FALSE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_NONE, FALSE);
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 0, sizeof(split.clip));   /* (the map goes on: a full-screen picture) */
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 320 + 3] == RED);            /* the left band */
    CHECK(wide[100 * 320 + 32 + 255] == RED);     /* the DS's last column */
    CHECK(wide[100 * 320 + 310] == RED);          /* the right band */
    CHECK(wide[10 * 320 + 310] == GREY);          /* (above the window: outside it) */
    /* the DS's own screen: its last column outside the window, as on the DS */
    NitroPort_Render2D(0, sTop);
    CHECK(sTop[100 * 256 + 255] == GREY);
    CHECK(sTop[100 * 256 + 254] == RED);
    /* the remaster's lower screen (the DS's width, drawn bigger): the last
     * column inside, no black strip down its right edge */
    memset(&split, 0, sizeof(split));
    split.width = 256;
    split.origin = 0;
    memset(split.clip, 1, sizeof(split.clip));
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 256 + 255] == GREY);   /* (without windowsToEdge: as the DS) */
    split.windowsToEdge = 1;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 256 + 255] == RED);
    CHECK(wide[100 * 256 + 0] == RED);
    CHECK(wide[10 * 256 + 255] == GREY);
    /* An empty window (x 0-0: a circle wipe's lines past its circle) covers
     * nothing on the wider canvas either, the bands included (they showed
     * the Town Map's side bars while its circle closed); a window across
     * the middle leaves the bands outside. */
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    split.windowsToEdge = 1;
    split.over = over;
    split.overAlpha = overAlpha;
    G2_SetWnd0Position(0, 32, 0, 160);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 320 + 3] == GREY);
    CHECK(wide[100 * 320 + 32 + 100] == GREY);
    CHECK(wide[100 * 320 + 310] == GREY);
    G2_SetWnd0Position(100, 32, 156, 160);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[100 * 320 + 3] == GREY);
    CHECK(wide[100 * 320 + 32 + 120] == RED);
    CHECK(wide[100 * 320 + 310] == GREY);
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
}

/* A circle fade's window (NitroPort_SetWindowCircle: walking into Eterna
 * Forest) drawn as a circle across the whole canvas, the wider screen's
 * bands and a tall field's lines above and below the DS's included,
 * whatever the game's windows on each line say (theirs stop at the DS's
 * columns: the lines it covers whole reached the screen's edges). */
/* The screen opening as a band of lines (walking out of a building): the
 * window empty, each line's WINOUT showing all or nothing (an H-blank
 * effect). Drawn in the picture; drawn by the compositor with gpuCircle
 * (gpuCircleOn 2): the picture whole, the band's lines on the canvas, the
 * band growing not a change. */
static void SetBandLines(int top, int bottom)
{
    int y;

    for (y = 0; y < 192; y++) {
        memcpy(NitroPort_LineRegs.regs[0][y], NitroPort_IoReg, NITRO_LINE_REGS);
        memcpy(NitroPort_LineRegs.regs[1][y], NitroPort_IoReg + 0x1000, NITRO_LINE_REGS);
        /* (DISPSTAT and VCOUNT: 0 in a line's copy, as the port makes them;
         * the frame's say V-blank) */
        memset(NitroPort_LineRegs.regs[0][y] + 4, 0, 4);
        if (y >= top && y < bottom) {
            NitroPort_LineRegs.regs[0][y][0x48] = 0x20;   /* WININ: nothing */
            NitroPort_LineRegs.regs[0][y][0x4A] = 0x3F;   /* WINOUT: all */
        }
    }
    NitroPort_LineRegs.active = 1;
    NitroPort_LineRegs.serial++;
}

static void test_window_rows(void)
{
    static u16 wide[400 * 240], over[400 * 240];
    static u8 overAlpha[400 * 240];
    static u8 tiles[64];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED };
    NitroRender2DSplit split;
    int i, x = 0, y = 0, r = 0;

    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 1;
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    G2_SetWnd0Position(0, 0, 0, 0);   /* (empty) */
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG1, TRUE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_NONE, TRUE);
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    NitroPort_IoReg[4] = 0x18;      /* (DISPSTAT: in the V-blank) */
    NitroPort_IoReg[6] = 192;       /* (VCOUNT) */
    SetBandLines(64, 128);
    memset(&split, 0, sizeof(split));
    split.width = 400;
    split.origin = 72;
    split.top = 24;
    split.height = 240;
    split.windowsToEdge = 1;
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[(24 + 100) * 400 + 210] == RED);       /* in the band */
    CHECK(wide[(24 + 100) * 400 + 3] == RED);         /* in it, beside the DS's screen */
    CHECK(wide[(24 + 30) * 400 + 210] == GREY);       /* above it */
    CHECK(wide[(24 + 150) * 400 + 210] == GREY);      /* below it */
    CHECK(split.gpuCircleOn == 0);
    split.gpuCircle = 1;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 2 && split.gpuCircleY == 24 + 64 && split.gpuCircleR == 24 + 128);
    CHECK(split.gpuCircleColor == GREY);
    CHECK(wide[(24 + 30) * 400 + 210] == RED);        /* drawn whole */
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 2 && y == 24 + 64 && r == 24 + 128);
    NitroPort_Render2DSplitIfChanged(0, wide, &split);
    NitroPort_Render2DSplitIfChanged(0, wide, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, wide, &split) == 0);
    SetBandLines(32, 160);
    CHECK(NitroPort_Render2DSplitIfChanged(0, wide, &split) == 0);   /* (taller: not a change) */
    /* (the VRAM it doesn't show not read: the quick check, not all of it,
     * though there's an H-blank effect: its lines differ in the windows
     * alone) */
    {
        extern u8 NitroPort_ObjVram[];

        NitroPort_ObjVram[0x1000] ^= 0x5A;
        CHECK(NitroPort_Render2DSplitIfChanged(0, wide, &split) == 0);
        NitroPort_ObjVram[0x1000] ^= 0x5A;
    }
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 2 && y == 24 + 32 && r == 24 + 160);
    /* the whole screen: to the canvas's edges; none: an empty band in the middle */
    SetBandLines(0, 192);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 2 && split.gpuCircleY == 0 && split.gpuCircleR == 240);
    SetBandLines(0, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 2 && split.gpuCircleY == 24 + 96 && split.gpuCircleR == 24 + 96);
    /* two bands, or a line showing only some: drawn in the picture */
    SetBandLines(32, 64);
    for (i = 100; i < 120; i++) {
        NitroPort_LineRegs.regs[0][i][0x48] = 0x20;
        NitroPort_LineRegs.regs[0][i][0x4A] = 0x3F;
    }
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 0);
    SetBandLines(32, 64);
    NitroPort_LineRegs.regs[0][40][0x4A] = 0x01;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 0);
    /* the window not empty on the band's lines, which show then the columns
     * outside it, only some lines: not a band */
    SetBandLines(32, 64);
    for (i = 0; i < 192; i++) {
        NitroPort_LineRegs.regs[0][i][0x40] = 200;   /* (WIN0H: 0 to 200) */
        NitroPort_LineRegs.regs[0][i][0x44] = 192;   /* (WIN0V: 0 to 192) */
    }
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 0);
    /* not on any line (WIN0V empty): the window is no window, a band */
    SetBandLines(32, 64);
    for (i = 0; i < 192; i++) {
        NitroPort_LineRegs.regs[0][i][0x40] = 200;
    }
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 2 && split.gpuCircleX == 0 && split.gpuCircleY == 24 + 32 &&
          split.gpuCircleR == 24 + 64);
    /* a wipe from one side (leaving the gate between Route 208 and
     * Hearthome City): every line shows the columns outside the window
     * (from 0 to 212), or inside it (from 0 to 42): its columns across the
     * canvas as across the DS's screen, every line on the canvas; only with
     * the 3D on, as on the field */
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1);
    for (i = 0; i < 192; i++) {
        memcpy(NitroPort_LineRegs.regs[0][i], NitroPort_IoReg, NITRO_LINE_REGS);
        memset(NitroPort_LineRegs.regs[0][i] + 4, 0, 4);
        NitroPort_LineRegs.regs[0][i][0x40] = 212;   /* (WIN0H: 0 to 212) */
        NitroPort_LineRegs.regs[0][i][0x41] = 0;
        NitroPort_LineRegs.regs[0][i][0x44] = 192;   /* (WIN0V: 0 to 192) */
        NitroPort_LineRegs.regs[0][i][0x45] = 0;
        NitroPort_LineRegs.regs[0][i][0x48] = 0x20;  /* WININ: nothing */
        NitroPort_LineRegs.regs[0][i][0x4A] = 0x3F;  /* WINOUT: all */
    }
    NitroPort_LineRegs.serial++;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 2 && split.gpuCircleY == 0 && split.gpuCircleR == 240);
    CHECK(split.gpuCircleX == ((212 * 400 / 256) | (400 << 16)));
    {
        int x = 0, y = 0, r = 0;

        CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 2 && x == split.gpuCircleX && y == 0 && r == 240);
    }
    for (i = 0; i < 192; i++) {
        NitroPort_LineRegs.regs[0][i][0x40] = 42;
        NitroPort_LineRegs.regs[0][i][0x48] = 0x3F;  /* WININ: all */
        NitroPort_LineRegs.regs[0][i][0x4A] = 0x20;  /* WINOUT: nothing */
    }
    NitroPort_LineRegs.serial++;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 2 && split.gpuCircleY == 0 && split.gpuCircleR == 240);
    CHECK(split.gpuCircleX == (0 | ((42 * 400 / 256) << 16)));
    /* columns in the middle (shown either side, or a window from 20 to 42
     * showing inside it): not a band */
    for (i = 0; i < 192; i++) {
        NitroPort_LineRegs.regs[0][i][0x41] = 20;
    }
    NitroPort_LineRegs.serial++;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 0);
    for (i = 0; i < 192; i++) {
        NitroPort_LineRegs.regs[0][i][0x48] = 0x20;
        NitroPort_LineRegs.regs[0][i][0x4A] = 0x3F;
    }
    NitroPort_LineRegs.serial++;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 0);
    /* (the columns without the 3D, the screen of a menu: in the picture) */
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_2D);
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    for (i = 0; i < 192; i++) {
        memcpy(NitroPort_LineRegs.regs[0][i], NitroPort_IoReg, NITRO_LINE_REGS);
        memset(NitroPort_LineRegs.regs[0][i] + 4, 0, 4);
        NitroPort_LineRegs.regs[0][i][0x40] = 212;
        NitroPort_LineRegs.regs[0][i][0x41] = 0;
        NitroPort_LineRegs.regs[0][i][0x44] = 192;
        NitroPort_LineRegs.regs[0][i][0x45] = 0;
        NitroPort_LineRegs.regs[0][i][0x48] = 0x20;
        NitroPort_LineRegs.regs[0][i][0x4A] = 0x3F;
    }
    NitroPort_LineRegs.serial++;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 0);
    /* a band starting after pictures drawn without one (one not for the
     * compositor's circles, then one for them with none): noted from its
     * first frame, before a picture with it is drawn (the drawer behind:
     * walking out of a building) */
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
    NitroPort_LineRegs.active = 0;
    split.gpuCircle = 0;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == -1);
    split.gpuCircle = 1;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.gpuCircleOn == 0);
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == -1);
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    SetBandLines(80, 112);
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 2 && y == 24 + 80 && r == 24 + 112);
    SetBandLines(0, 0);
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 2 && y == 24 + 96 && r == 24 + 96);
    NitroPort_LineRegs.active = 0;
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
}

/* One BG in a band of lines, the rest outside it (the HM cut-in's band,
 * gpuCircleOn 3): left to the compositor, the picture as outside the window
 * everywhere with that BG too, alone in front of the 3D; its lines noted
 * each frame and not a change. */
static void test_bg_rows(void)
{
    static u8 tiles[64];
    static u16 map1[32 * 32], map2[32 * 32];
    static u16 pltt[16] = { GREY, RED };
    static u16 pltt1[16] = { 0, GREEN };
    static uint32_t rgba[256 * 192];
    static u16 under[256 * 192], over[256 * 192];
    static u8 overAlpha[256 * 192];
    NitroRender2DSplit split;
    int i, x = 0, y = 0, r = 0;

    Reset();
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map1[i] = 1;                  /* (BG1: red everywhere) */
        map2[i] = 1 | (1 << 12);      /* (BG2: palette 1, green everywhere) */
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    G2_SetBG2ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                         GX_BG_CHARBASE_0x04000);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map1, 0, sizeof(map1));
    GX_LoadBG2Scr(map2, 0, sizeof(map2));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_LoadBGPltt(pltt1, 32, sizeof(pltt1));
    G2_SetBG0Priority(2);
    G2_SetBG1Priority(3);             /* (behind the 3D) */
    G2_SetBG2Priority(1);             /* (in front of it: the band) */
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1 | GX_PLANEMASK_BG2);
    G2_SetWnd0Position(0, 64, 255, 128);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG2 | GX_WND_PLANEMASK_OBJ, FALSE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG1 | GX_WND_PLANEMASK_OBJ, TRUE);
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.gpuCircle = 1;   /* (not asked for: the DS's window in the picture) */
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 0);
    CHECK(over[100 * 256 + 128] == (GREEN | 0x8000));   /* in the band: BG2 */
    CHECK(!(over[30 * 256 + 128] & 0x8000));            /* above it: none in front */
    split.gpuCircle = 3;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 3 && split.gpuCircleY == 64 && split.gpuCircleR == 128);
    CHECK(split.gpuCircleColor == GREY);
    CHECK(over[30 * 256 + 128] == (GREEN | 0x8000));    /* the BG all over, in front */
    CHECK(under[30 * 256 + 128] == RED);                 /* the rest as outside */
    CHECK(under[100 * 256 + 128] == RED);
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 3 && y == 64 && r == 128);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    G2_SetWnd0Position(0, 80, 255, 112);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);   /* (its lines: not a change) */
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 3 && y == 80 && r == 112);
    /* its BG off as it ends: the band the backdrop alone, still the compositor's */
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 3 && split.gpuCircleY == 80 && split.gpuCircleR == 112);
    CHECK(!(over[30 * 256 + 128] & 0x8000));            /* (nothing in front) */
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 3 && y == 80 && r == 112);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1 | GX_PLANEMASK_BG2);
    /* not: another BG in front of the 3D; another BG inside too; not across
     * the whole screen */
    G2_SetBG1Priority(0);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn != 3);
    {
        /* (one showing nothing: its map all one tile, that tile's pixels 0,
         * as the message box's BG once closed) */
        static u16 blank[32 * 32];

        GX_LoadBG1Scr(blank, 0, sizeof(blank));
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuCircleOn == 3);
        GX_LoadBG1Scr(map1, 0, sizeof(map1));
    }
    G2_SetBG1Priority(3);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG1 | GX_WND_PLANEMASK_BG2, FALSE);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn != 3);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG2, FALSE);
    /* not across the whole screen (the cut-in's stripe sliding on from
     * the right): its columns too, to the canvas's edge from 255 */
    G2_SetWnd0Position(10, 64, 255, 128);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 3 && split.gpuCircleX == 10 && split.gpuCircleRight == 256);
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 3 && x == (10 | (256 << 16)) && y == 64 && r == 128);
    G2_SetWnd0Position(100, 64, 200, 128);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 3 && split.gpuCircleX == 100 && split.gpuCircleRight == 200);
    G2_SetWnd0Position(0, 64, 255, 128);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 3 && split.gpuCircleX == 0 && split.gpuCircleRight == 256);
    /* a fog in front of the 3D outside the band (Eterna Forest's: BG3
     * here), blended onto it, the compositor's (gpuBgs): left out, and the
     * band the compositor's too, its lines filled over the fog */
    {
        static u16 map3[32 * 32];
        static u16 pltt2[16] = { 0, BLUE };

        for (i = 0; i < 32 * 32; i++) {
            map3[i] = 1 | (2 << 12);   /* (palette 2, blue everywhere) */
        }
        G2_SetBG3ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x1000,
                             GX_BG_CHARBASE_0x04000);
        GX_LoadBG3Scr(map3, 0, sizeof(map3));
        GX_LoadBGPltt(pltt2, 64, sizeof(pltt2));
        G2_SetBG3Priority(0);
        G2_SetBlendAlpha(GX_BLEND_PLANEMASK_BG3, GX_BLEND_PLANEMASK_BG0, 8, 8);
        GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1 | GX_PLANEMASK_BG2 | GX_PLANEMASK_BG3);
        G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG1 | GX_WND_PLANEMASK_BG3 | GX_WND_PLANEMASK_OBJ,
                              TRUE);
        split.gpuBgs = 0;   /* (not the compositor's: the band can't be either) */
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuCircleOn != 3 && split.gpuBgLeftOut == 0);
        split.gpuBgs = 1 << 3;
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuCircleOn == 3 && split.gpuCircleY == 64 && split.gpuCircleR == 128);
        CHECK(split.gpuBgLeftOut == 1 << 3 && split.gpuBgEva == 8 && split.gpuBgEvb == 8);
        CHECK(over[30 * 256 + 128] == (GREEN | 0x8000));    /* (the band's BG alone in front: no fog) */
        CHECK(under[30 * 256 + 128] == RED);
        CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 3 && y == 64 && r == 128);
        NitroPort_Render2DSplitIfChanged(0, under, &split);
        NitroPort_Render2DSplitIfChanged(0, under, &split);
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
        G2_SetBG3Offset(5, 3);   /* (the fog moved: the compositor's, not a change) */
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
        G2_SetWnd0Position(0, 80, 255, 112);
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
        CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 3 && y == 80 && r == 112);
        /* (the band not the compositor's, a BG in front of the 3D: the fog
         * the 2D's; but the compositor's again while the window shows
         * nothing, its lines none) */
        G2_SetBG1Priority(0);
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuCircleOn != 3 && split.gpuBgLeftOut == 0);
        G2_SetWnd0Position(0, 192, 255, 192);
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuCircleOn != 3 && split.gpuBgLeftOut == 1 << 3);
        G2_SetBG1Priority(3);
        G2_SetWnd0Position(0, 80, 255, 112);
        /* (the fog inside the band too: not left out, the band not the compositor's) */
        G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG2 | GX_WND_PLANEMASK_BG3, FALSE);
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuCircleOn != 3 && split.gpuBgLeftOut == 0);
        G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG2 | GX_WND_PLANEMASK_OBJ, FALSE);
        G2_SetBG3Offset(0, 0);
        G2_SetBlendAlpha(GX_BLEND_PLANEMASK_NONE, GX_BLEND_PLANEMASK_NONE, 0, 0);
        GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1 | GX_PLANEMASK_BG2);
        split.gpuBgs = 0;
    }
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
}

/* A BG's scroll finer than a pixel (NitroPort_SetBgFineScroll): taken
 * near the register's (the picture repeating every 256), not far from it,
 * nor once the game stops setting it. */
static void test_bg_fine_scroll(void)
{
    uint16_t ofs[8];
    int32_t fine[8];
    int i;

    Reset();
    G2_SetBG2Offset(464, 49);
    NitroPort_SetBgFineScroll(2, (208 << 12) + 0x800, (49 << 12) + 0x100);
    NitroPort_Render2DBgOffsetsFine(ofs, fine);
    CHECK(ofs[4] == 464 && ofs[5] == 49);
    CHECK(fine[4] == (208 << 12) + 0x800 && fine[5] == (49 << 12) + 0x100);   /* (464 is 208 on the picture) */
    CHECK(fine[0] == ofs[0] << 12);                                             /* (another BG: its register) */
    NitroPort_SetBgFineScroll(2, 300 << 12, 49 << 12);                          /* (far from it: the register) */
    NitroPort_Render2DBgOffsetsFine(ofs, fine);
    CHECK(fine[4] == 464 << 12 && fine[5] == 49 << 12);
    NitroPort_SetBgFineScroll(2, (465 << 12) + 0x400, 49 << 12);
    for (i = 0; i < 4; i++) {
        NitroPort_Render2DBgOffsetsFine(ofs, fine);
    }
    CHECK(fine[4] == 464 << 12);                                                /* (not set for a while: the register) */
    G2_SetBG2Offset(0, 0);
}

static void test_window_circle(void)
{
    static u16 wide[400 * 240], over[400 * 240];
    static u8 overAlpha[400 * 240];
    static u8 tiles[64];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED };
    NitroRender2DSplit split;
    int i;

    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 1;
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    G2_SetWnd0Position(0, 0, 255, 192);   /* (the game's, the whole DS's screen: not used) */
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG1, FALSE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_NONE, FALSE);
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    NitroPort_SetWindowCircle(0, 0, 128, 96, 150);
    memset(&split, 0, sizeof(split));
    split.width = 400;
    split.origin = 72;
    split.top = 24;
    split.height = 240;
    split.windowsToEdge = 1;
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[120 * 400 + 210] == RED);              /* the middle */
    CHECK(wide[120 * 400 + 200 - 149] == RED);        /* in the left band, within the radius */
    CHECK(wide[120 * 400 + 200 - 151] == GREY);       /* past it: outside */
    CHECK(wide[120 * 400 + 200 + 149] == RED);
    CHECK(wide[120 * 400 + 399] == GREY);
    CHECK(wide[0 * 400 + 210] == RED);                /* above the DS's lines: 120 up, within */
    CHECK(wide[0 * 400 + 200 + 100] == GREY);         /* (sqrt(150^2 - 120^2) = 90) */
    CHECK(wide[0 * 400 + 200 + 89] == RED);
    CHECK(wide[239 * 400 + 210] == RED);              /* below them */
    /* drawn by the compositor (gpuCircle): left out, the picture as
     * inside it everywhere, its middle and radius on the canvas; its
     * radius alone not a change */
    {
        int x = 0, y = 0, r = 0;

        split.gpuCircle = 1;
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(split.gpuCircleOn == 1 && split.gpuCircleX == 200 && split.gpuCircleY == 120 && split.gpuCircleR == 150);
        CHECK(split.gpuCircleColor == GREY);
        CHECK(wide[120 * 400 + 399] == RED);          /* outside it: drawn as inside */
        CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 1 && x == 200 && y == 120 && r == 150);
        NitroPort_Render2DSplitIfChanged(0, wide, &split);
        NitroPort_Render2DSplitIfChanged(0, wide, &split);
        CHECK(NitroPort_Render2DSplitIfChanged(0, wide, &split) == 0);
        NitroPort_SetWindowCircle(0, 0, 128, 96, 120);
        CHECK(NitroPort_Render2DSplitIfChanged(0, wide, &split) == 0);
        CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 1 && r == 120);
        /* something shown outside it: drawn in the picture */
        G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG1, FALSE);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(split.gpuCircleOn == 0);
        G2_SetWndOutsidePlane(GX_WND_PLANEMASK_NONE, FALSE);
        /* not everything shown inside it: drawn in the picture */
        G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_NONE, TRUE);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(split.gpuCircleOn == 0);
        G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG1, TRUE);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(split.gpuCircleOn == 1);
        G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG1, FALSE);
        NitroPort_SetWindowCircle(0, 0, 128, 96, 150);
        split.gpuCircle = 0;
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(split.gpuCircleOn == 0 && NitroPort_Render2DCircleNow(0, &x, &y, &r) == -1);
    }
    /* closed: nothing inside */
    NitroPort_SetWindowCircle(0, 0, 128, 96, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[120 * 400 + 210] == GREY);
    /* off: the game's windows again */
    NitroPort_SetWindowCircle(0, 0, 0, 0, -1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[120 * 400 + 210] == RED);
    CHECK(wide[120 * 400 + 3] == RED);
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
}

/* A BG whose map goes on past the DS's edges (the battle's background,
 * clip off): a 512-wide map, its picture then the same picture mirrored
 * (tiles flipped sideways), but for a few tiles of a picture of its own
 * just left of the DS's edge (the player's platform's left part, which
 * the game draws there). Beside the DS: those tiles as they are; where
 * the map only has the mirror, the map's pixel next to the DS's edge
 * repeated (the background's own edge), not the DS's edge pixel (the
 * platform's, drawn out into lines, 2026-10-16), nothing mirrored. */
static void test_wide_map_past_edges(void)
{
    static u16 wide[320 * 192], over[320 * 192];
    static u8 overAlpha[320 * 192], tiles[4 * 32];
    static u16 map[64 * 32];
    static u16 pltt[16] = { GREY, RED, BLUE, GREEN, WHITE };
    NitroRender2DSplit split;
    int i, x, y;

    Reset();
    /* tile 1 red, tile 2 blue, tile 3 green on its left half and white on
     * its right (so a flip shows) */
    memset(tiles, 0, sizeof(tiles));
    memset(tiles + 32, 0x11, 32);
    memset(tiles + 64, 0x22, 32);
    for (i = 0; i < 32; i++) {
        tiles[96 + i] = (u8)((i & 3) < 2 ? 0x33 : 0x44);
    }
    for (y = 0; y < 32; y++) {
        for (x = 0; x < 32; x++) {
            /* the picture: its first column blue (a platform at the DS's edge) */
            map[y * 32 + x] = (u16)(x == 0 ? 2 : 1);
            /* the mirror (the right 256x256 block): red, flipped */
            map[32 * 32 + y * 32 + x] = (u16)(1 | 0x400);
        }
    }
    for (y = 8; y < 16; y++) {
        for (x = 28; x < 32; x++) {
            map[32 * 32 + y * 32 + x] = 3;   /* (the platform's own, map x 480-511) */
        }
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_512x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    G2_SetBG1Offset(0, 0);
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 0, sizeof(split.clip));
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[10 * 320 + 32] == BLUE && wide[10 * 320 + 40] == RED);   /* (the DS's) */
    CHECK(wide[10 * 320 + 0] == RED && wide[10 * 320 + 31] == RED);     /* the mirror: the map's next pixel */
    CHECK(wide[70 * 320 + 0] == GREEN && wide[70 * 320 + 4] == WHITE);  /* its own: as it is */
    CHECK(wide[70 * 320 + 24] == GREEN && wide[70 * 320 + 31] == WHITE);
    CHECK(wide[10 * 320 + 288] == RED && wide[10 * 320 + 319] == RED);  /* the right: the mirror */
    /* scrolled 8 to the right (the slide): the same, moved */
    G2_SetBG1Offset(8, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[70 * 320 + 0] == GREEN && wide[70 * 320 + 23] == WHITE);  /* (map x 488-511) */
    CHECK(wide[70 * 320 + 24] == BLUE && wide[70 * 320 + 31] == BLUE);   /* (map x 0-7) */
    CHECK(wide[70 * 320 + 32] == RED);
    G2_SetBG1Offset(0, 0);
}

/* One 4bpp tile all colour index `index`. */
/* (the remaster's compositor) A repeating BG it draws itself
 * (NitroRender2DSplit.gpuBgs: the field's weather): left out of the
 * picture when it's alpha-blended alone onto the 3D right in front of it,
 * its scroll then no reason to draw the picture again; its whole map as a
 * picture (NitroPort_Render2DBgPicture). Not with an OBJ between it and
 * the 3D. */
static void test_gpu_bg(void)
{
    static u8 tiles[2 * 32];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, GREEN, BLUE };
    static uint32_t rgba[256 * 192];
    static u16 under[256 * 192], over[256 * 192], picture[256 * 256];
    static u8 overAlpha[256 * 192];
    NitroRender2DSplit split;
    int i, any;

    Reset();
    MakeTile4(tiles + 32, 1);           /* tile 1: red, green top-left */
    memset(map, 0, sizeof(map));
    map[0] = 1;
    map[1] = 1 | 0x400;                 /* (8,0): flipped horizontally */
    map[32 * 31 + 31] = 1;              /* the map's last tile */
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    G2_SetBG2ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                         GX_BG_CHARBASE_0x04000);
    GX_LoadBG2Char(tiles, 0, sizeof(tiles));
    GX_LoadBG2Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    G2_SetBG0Priority(2);
    G2_SetBG2Priority(1);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG2);
    G2_SetBlendAlpha(GX_BLEND_PLANEMASK_BG2, GX_BLEND_PLANEMASK_BG0, 6, 10);
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);

    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.has3d);
    CHECK(split.gpuBgLeftOut == 0);     /* not asked for: drawn */
    CHECK(over[3 * 256 + 3] & 0x8000);

    split.gpuBgs = 1 << 2;
    G2_SetBG2Offset(5, 7);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuBgLeftOut == 1 << 2);
    CHECK(split.gpuBgEva == 6 && split.gpuBgEvb == 10);
    CHECK(split.gpuBgHofs == 5 && split.gpuBgVofs == 7);
    for (i = 0, any = 0; i < 256 * 192; i++) {
        any |= over[i] & 0x8000;
    }
    CHECK(any == 0);                    /* nothing of it in front of the 3D */

    /* its picture: the whole map, RGBA5551, 0 where it's clear */
    CHECK(NitroPort_Render2DBgPicture(2, 0, picture));
    CHECK(picture[0] == (u16)((0 << 11) | (31 << 6) | (0 << 1) | 1));        /* green top-left */
    CHECK(picture[3 * 256 + 3] == (u16)((31 << 11) | 1));                     /* red */
    CHECK(picture[15] == (u16)((0 << 11) | (31 << 6) | 1));                   /* flipped: green at the right */
    CHECK(picture[20 * 256 + 20] == 0);                                      /* clear */
    CHECK(picture[255 * 256 + 255] == (u16)((31 << 11) | 1));                 /* the map's last tile */

    /* its scroll alone: not drawn again; anything else: drawn (the first
     * two times: drawn, then the VRAM noted) */
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    G2_SetBG2Offset(9, 12);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    G2_SetBG2Offset(10, 12);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    split.gpuBgs = 0;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    G2_SetBG2Offset(11, 12);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    split.gpuBgs = 1 << 2;

    /* an OBJ between it and the 3D (priority 2): drawn as before */
    {
        u16 obj[4] = { 0, 0, (u16)(2 << 10), 0 };

        memcpy(NitroPort_Oam, obj, sizeof(obj));
        GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG2 | GX_PLANEMASK_OBJ);
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuBgLeftOut == 0);
        obj[2] = (u16)(1 << 10);        /* in front of it: fine */
        memcpy(NitroPort_Oam, obj, sizeof(obj));
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuBgLeftOut == 1 << 2);
        obj[0] = (u16)(1 << 10);        /* in front of it, semi-transparent: drawn as before */
        memcpy(NitroPort_Oam, obj, sizeof(obj));
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuBgLeftOut == 0);
        MI_CpuClearFast(NitroPort_Oam, 0x800);
    }
    /* blended with something else too, or behind the 3D: drawn */
    G2_SetBlendAlpha(GX_BLEND_PLANEMASK_BG2 | GX_BLEND_PLANEMASK_BG1, GX_BLEND_PLANEMASK_BG0, 6, 10);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuBgLeftOut == 0);
    G2_SetBlendAlpha(GX_BLEND_PLANEMASK_BG2, GX_BLEND_PLANEMASK_BG0, 6, 10);
    G2_SetBG2Priority(3);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuBgLeftOut == 0);
}

/* (the remaster's compositor) A band of a BG it draws itself as the BG
 * scrolls (NitroRender2DSplit.gpuSigns: the place name sign sliding in and
 * out, BG3 in front of everything, its window's 5 rows of tiles anchored to
 * the canvas's left edge): left out of the picture, and the picture with
 * its band (NitroPort_Render2DSignPicture) moved up by the scroll the same,
 * pixel for pixel, as the picture drawn with it, on the DS's canvas, the
 * wider one and the tall field's; its scroll then no reason to draw the
 * picture again. Not with a sprite shown, a BG in front of it, a colour
 * effect on it, or more of its map shown than 7 rows of tiles. */
static void test_gpu_sign(void)
{
    static u8 tiles[3 * 32];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, GREEN, BLUE };
    static uint32_t rgba[256 * 192];
    static u16 under[400 * 240], over[400 * 240], plainUnder[400 * 240], plainOver[400 * 240];
    static u16 picture[400 * NITRO_SIGN_MAX_ROWS];
    static u8 overAlpha[400 * 240], plainAlpha[400 * 240];
    static struct { void *config; u8 layer, left, top, width, height; } window = { NULL, 3, 0, 0, 32, 5 };
    static const int scrolls[] = { 38, 34, 30, 18, 2, 0 };
    NitroRender2DSplit split, plain;
    int layout, s, i, x, y;

    Reset();
    MakeTile4(tiles + 32, 1);
    MakeTile4(tiles + 64, 3);
    memset(map, 0, sizeof(map));
    for (y = 0; y < 5; y++) {
        for (x = 0; x < 17; x++) {
            map[y * 32 + x] = (u16)((x + y) & 1 ? 1 : 2);   /* the sign: 17 x 5 tiles, red and blue */
        }
    }
    map[2 * 32 + 3] |= 0x400;               /* (one flipped) */
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    G2_SetBG3ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                         GX_BG_CHARBASE_0x04000);
    GX_LoadBG3Char(tiles, 0, sizeof(tiles));
    GX_LoadBG3Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    G2_SetBG0Priority(1);
    G2_SetBG3Priority(0);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG3);
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
    NitroPort_WindowAdded(&window, 3, 0, 0, 32, 5);
    NitroPort_WindowAnchor(&window, -1, 17);

    /* the DS's canvas; the wider one (the sign at its left edge); the tall
     * field's (the sign at its top), its BG clipped or not */
    for (layout = 0; layout < 4; layout++) {
        int w = layout == 0 ? 256 : layout == 1 ? 320 : 400, h = layout >= 2 ? 240 : 192;

        memset(&split, 0, sizeof(split));
        split.over = over;
        split.overAlpha = overAlpha;
        if (layout >= 1) {
            split.width = w;
            split.origin = (w - 256) / 2;
            split.anchorWindows = 1;
        }
        if (layout >= 2) {
            split.top = 24;
            split.height = 240;
            split.clip[3] = (u8)(layout == 3);
        }
        split.gpuSigns = 1 << 3;
        plain = split;
        plain.over = plainOver;
        plain.overAlpha = plainAlpha;
        plain.gpuSigns = 0;
        for (s = 0; s < (int)(sizeof(scrolls) / sizeof(scrolls[0])); s++) {
            int v = scrolls[s], bad = 0, signShown = 0;

            G2_SetBG3Offset(0, v);
            NitroPort_Render2DSplit(0, plainUnder, &plain);
            NitroPort_Render2DSplit(0, under, &split);
            CHECK(plain.gpuSignLeftOut == 0);
            CHECK(split.gpuSignLeftOut == 1 << 3);
            CHECK(split.gpuSignY == 0 && split.gpuSignRows == 40 && split.gpuSignVofs == v);
            CHECK(NitroPort_Render2DSignPicture(&split, 3, picture));
            for (y = 0; y < h; y++) {
                for (x = 0; x < w; x++) {
                    int sy = y - (split.gpuSignY - v), k = y * w + x;
                    u16 c = over[k];
                    u8 a = overAlpha[k];

                    if (sy >= 0 && sy < split.gpuSignRows && (picture[sy * w + x] & 1)) {
                        u16 b = picture[sy * w + x];

                        c = (u16)(0x8000 | ((b >> 11) & 31) | (((b >> 6) & 31) << 5) | (((b >> 1) & 31) << 10));
                        a = 16;
                        signShown++;
                    }
                    bad += under[k] != plainUnder[k] || c != plainOver[k] || ((c & 0x8000) && a != plainAlpha[k]);
                }
            }
            CHECK(bad == 0);
            CHECK(signShown > 0 || v >= 40);
            if (bad) {
                printf("  (layout %d, scroll %d: %d pixels not as drawn with it)\n", layout, v, bad);
            }
        }
    }
    /* on the wider canvas, the sign's first tiles at its left edge */
    CHECK(picture[0 * 400 + 0] != 0 && picture[39 * 400 + 135] != 0 && picture[20 * 400 + 136] == 0);

    /* with a wipe the compositor draws (leaving the gate between Route 208
     * and Hearthome City: the window over columns 0 to 212 of every line,
     * nothing inside it, all outside): left out still, the picture with no
     * windows the same as with it (the band drawn over both) */
    G2_SetWnd0Position(0, 0, 212, 192);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_NONE, TRUE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG3, TRUE);
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    split.gpuCircle = plain.gpuCircle = 1;
    for (s = 0; s < (int)(sizeof(scrolls) / sizeof(scrolls[0])); s++) {
        int v = scrolls[s], bad = 0;

        G2_SetBG3Offset(0, v);
        NitroPort_Render2DSplit(0, plainUnder, &plain);
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(plain.gpuCircleOn == 2 && split.gpuCircleOn == 2 && split.gpuCircleX == plain.gpuCircleX &&
              split.gpuCircleX == ((212 * 400 / 256) | (400 << 16)));
        CHECK(plain.gpuSignLeftOut == 0 && split.gpuSignLeftOut == 1 << 3);
        CHECK(NitroPort_Render2DSignPicture(&split, 3, picture));
        for (y = 0; y < 240; y++) {
            for (x = 0; x < 400; x++) {
                int sy = y - (split.gpuSignY - v), k = y * 400 + x;
                u16 c = over[k];

                if (sy >= 0 && sy < split.gpuSignRows && (picture[sy * 400 + x] & 1)) {
                    u16 b = picture[sy * 400 + x];

                    c = (u16)(0x8000 | ((b >> 11) & 31) | (((b >> 6) & 31) << 5) | (((b >> 1) & 31) << 10));
                }
                bad += under[k] != plainUnder[k] || c != plainOver[k];
            }
        }
        CHECK(bad == 0);
    }
    {
        uint32_t content = 0;

        CHECK(NitroPort_Render2DSignNow(&content) == 3 && content == split.gpuSignContent);
    }
    /* (a window that isn't such a band: the sign in the picture) */
    G2_SetWnd0Position(20, 0, 212, 192);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 0 && split.gpuSignLeftOut == 0);
    /* (a band of lines, a building's door: the compositor's band, the sign
     * in the picture as before) */
    G2_SetWnd0Position(0, 64, 255, 128);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG3, TRUE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_NONE, TRUE);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 2 && split.gpuCircleX == 0 && split.gpuSignLeftOut == 0);
    {
        uint32_t content = 0;

        CHECK(NitroPort_Render2DSignNow(&content) == -1);
    }
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
    split.gpuCircle = plain.gpuCircle = 0;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuSignLeftOut == 1 << 3);

    /* the frame's own (NitroPort_Render2DSignNow, the live state): the same
     * sign as the picture's; another once its pixels change; none once
     * they're cleared (the game taking it away) */
    {
        uint32_t content = 0;
        static u8 other[32];

        CHECK(NitroPort_Render2DSignNow(&content) == 3 && content == split.gpuSignContent);
        MakeTile4(other, 2);
        GX_LoadBG3Char(other, 32, sizeof(other));
        CHECK(NitroPort_Render2DSignNow(&content) == 3 && content != split.gpuSignContent);
        memset(other, 0, sizeof(other));
        GX_LoadBG3Char(other, 32, sizeof(other));
        GX_LoadBG3Char(other, 64, sizeof(other));
        CHECK(NitroPort_Render2DSignNow(&content) == -1 && content == 0);
        GX_LoadBG3Char(tiles, 0, sizeof(tiles));
        CHECK(NitroPort_Render2DSignNow(&content) == 3 && content == split.gpuSignContent);
    }

    /* its scroll alone: not drawn again (the first two times: drawn, then
     * the VRAM noted; the next, the picture having left it out) */
    G2_SetBG3Offset(0, 38);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    G2_SetBG3Offset(0, 34);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    G2_SetBG3Offset(0, 30);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    G2_SetBG3Offset(1, 30);                 /* (its other scroll is in the picture's key: drawn) */
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    G2_SetBG3Offset(0, 30);
    split.gpuSigns = 0;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    G2_SetBG3Offset(0, 26);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    split.gpuSigns = 1 << 3;

    /* not left out: a sprite shown (one hidden, or off the picture, is
     * fine); a BG in front of it; a colour effect on it; its map shown
     * further down too; the 3D off */
    {
        u16 obj[4] = { 0, 0, 0, 0 };

        GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG3 | GX_PLANEMASK_OBJ);
        for (i = 0; i < 128; i++) {
            obj[0] = 0x200;                 /* hidden */
            memcpy(NitroPort_Oam + i * 8, obj, sizeof(obj));
        }
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuSignLeftOut == 1 << 3);
        obj[0] = 0;
        memcpy(NitroPort_Oam, obj, sizeof(obj));
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuSignLeftOut == 0);
        /* (a weather's behind it: drawn under it, fine; one in front not) */
        split.gpuObjs = 2;
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuSignLeftOut == 0);
        obj[2] = 1 << 10;                   /* priority 1, the 3D's: behind BG3's 0 */
        memcpy(NitroPort_Oam, obj, sizeof(obj));
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuSignLeftOut == 1 << 3);
        split.gpuObjs = 0;
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuSignLeftOut == 0);
        obj[2] = 0;
        obj[0] = 220;                       /* y 220: below the tall field's lines (from its 216) */
        memcpy(NitroPort_Oam, obj, sizeof(obj));
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuSignLeftOut == 1 << 3);
        obj[0] = 0x200;
        memcpy(NitroPort_Oam, obj, sizeof(obj));
        GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG3);
    }
    G2_SetBG3Priority(1);                   /* the 3D in front of it */
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuSignLeftOut == 0);
    G2_SetBG3Priority(0);
    G2_SetBlendBrightness(GX_BLEND_PLANEMASK_BG3, 4);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuSignLeftOut == 0);
    G2_BlendNone();
    map[20 * 32 + 5] = 1;
    GX_LoadBG3Scr(map, 0, sizeof(map));
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuSignLeftOut == 0);
    map[20 * 32 + 5] = 0;
    GX_LoadBG3Scr(map, 0, sizeof(map));
    /* a band in the lower half (a text box at the screen's bottom): not a sign */
    {
        static u16 low[32 * 32];

        memset(low, 0, sizeof(low));
        for (i = 0; i < 17 * 5; i++) {
            low[(19 + i / 17) * 32 + i % 17] = 1;
        }
        GX_LoadBG3Scr(low, 0, sizeof(low));
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuSignLeftOut == 0);
        GX_LoadBG3Scr(map, 0, sizeof(map));
    }
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuSignLeftOut == 1 << 3);
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_2D);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuSignLeftOut == 0);
    NitroPort_WindowRemoved(&window);
    G2_SetBG3Offset(0, 0);
}

/* The HM cut-in's band (gpuCircleOn 3) in the rain: the cut-in's sprites in
 * front of the band's BG and a drop behind it, all left out for the
 * compositor (the drop under the band: gpuObjsUnder); a sprite that
 * can't be (semi-transparent here) keeps the band and the sprites in the
 * picture, as the DS has them (in the picture with the band the
 * compositor's, the drops showed in the band's lines only, 2026-11-05). */
static void test_band_objs(void)
{
    static u8 tiles[64], objTiles[32];
    static u16 map1[32 * 32], map2[32 * 32];
    static u16 pltt[16] = { GREY, RED };
    static u16 pltt1[16] = { 0, GREEN };
    static u16 objPltt[16] = { 0, BLUE };
    static uint32_t rgba[256 * 192];
    static u16 under[256 * 192], over[256 * 192], atlas[NITRO_GPU_OBJ_ATLAS_W * NITRO_GPU_OBJ_ATLAS_H];
    static u8 overAlpha[256 * 192];
    static GXOamAttr oam[128];
    static NitroGpuObj objs[NITRO_GPU_OBJ_MAX];
    NitroRender2DSplit split;
    int i, x = 0, y = 0, r = 0;

    Reset();
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    MakeTile4(tiles + 32, 1);
    MakeTile4(objTiles, 1);
    for (i = 0; i < 32 * 32; i++) {
        map1[i] = 1;                  /* (BG1: red everywhere) */
        map2[i] = 1 | (1 << 12);      /* (BG2: palette 1, green everywhere) */
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    G2_SetBG2ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                         GX_BG_CHARBASE_0x04000);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map1, 0, sizeof(map1));
    GX_LoadBG2Scr(map2, 0, sizeof(map2));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_LoadBGPltt(pltt1, 32, sizeof(pltt1));
    GX_LoadOBJ(objTiles, 0, sizeof(objTiles));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    G2_SetBG0Priority(2);
    G2_SetBG1Priority(3);             /* (behind the 3D) */
    G2_SetBG2Priority(1);             /* (in front of it: the band) */
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));   /* all hidden */
    G2_SetOBJAttr(&oam[0], 40, 90, 1, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 0, 0);   /* (the cut-in's: in front of the band) */
    G2_SetOBJAttr(&oam[1], 100, 20, 2, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 0, 0);   /* (a drop: behind its BG) */
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1 | GX_PLANEMASK_BG2 | GX_PLANEMASK_OBJ);
    G2_SetWnd0Position(0, 64, 255, 128);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG2 | GX_WND_PLANEMASK_OBJ, FALSE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG1 | GX_WND_PLANEMASK_OBJ, TRUE);
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.gpuObjs = 1;
    split.gpuObj = objs;
    split.gpuObjAtlas = atlas;
    /* (no band the compositor's: the drop behind a BG, all in the picture, as before) */
    split.gpuCircle = 1;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 0 && split.gpuObjsLeftOut == 0 && split.gpuObjsUnder == 0);
    CHECK(over[22 * 256 + 102] == (BLUE | 0x8000));      /* the drop over the field */
    /* the band the compositor's: all the sprites left out, the drop under the band */
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.gpuObjs = 1;
    split.gpuObj = objs;
    split.gpuObjAtlas = atlas;
    split.gpuCircle = 3;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 3 && split.gpuCircleY == 64 && split.gpuCircleR == 128);
    CHECK(split.gpuObjsLeftOut == 1 && split.gpuObjCount == 2);
    CHECK(split.gpuObjsUnder == 1 + 1);              /* (BG2's priority, 1) */
    CHECK(over[22 * 256 + 102] == (GREEN | 0x8000));     /* (the band's BG all over, not the drop) */
    CHECK(over[92 * 256 + 42] == (GREEN | 0x8000));      /* (nor the cut-in's) */
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) == 3 && y == 64 && r == 128);
    /* their places not a change */
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    G2_SetOBJPosition(&oam[1], 104, 30);
    GX_LoadOAM(oam, 0, sizeof(oam));
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    /* the cut-in's alone (no rain): none under the band, as before */
    G2_SetOBJAttr(&oam[1], 100, 20, 2, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 0, 0);
    oam[1].attr0 = (u16)((oam[1].attr0 & ~0x0300) | 0x0200);   /* (hidden) */
    GX_LoadOAM(oam, 0, sizeof(oam));
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.gpuObjs = 1;
    split.gpuObj = objs;
    split.gpuObjAtlas = atlas;
    split.gpuCircle = 3;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn == 3 && split.gpuObjsLeftOut == 1 && split.gpuObjsUnder == 0);
    /* a drop that can't be left out (semi-transparent): the band and the
     * sprites the picture's, the drop over the field */
    G2_SetOBJAttr(&oam[1], 100, 20, 2, GX_OAM_MODE_XLU, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 0, 0);
    GX_LoadOAM(oam, 0, sizeof(oam));
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.gpuObjs = 1;
    split.gpuObj = objs;
    split.gpuObjAtlas = atlas;
    split.gpuCircle = 3;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuCircleOn != 3 && split.gpuObjsLeftOut == 0);
    CHECK(over[22 * 256 + 102] & 0x8000);                /* the drop, in the picture */
    CHECK(over[92 * 256 + 42] == (BLUE | 0x8000));       /* the cut-in's, in the band */
    CHECK(NitroPort_Render2DCircleNow(0, &x, &y, &r) != 3);
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
}

/* A text box up in the rain (a weather's sprites, gpuObjs 2): the drops
 * behind the box's BG, in front of the 3D, left out to be drawn under the
 * layer in front of the 3D (gpuObjsUnder), their places then no change;
 * not with that BG alpha blended, nor a drop behind the 3D. With the box
 * up, the picture was drawn again for every step the drops took
 * (2026-11-05). */
static void test_text_box_objs(void)
{
    static u8 tiles[64], objTiles[32];
    static u16 map1[32 * 32], map3[32 * 32];
    static u16 pltt[16] = { GREY, RED };
    static u16 pltt1[16] = { 0, GREEN };
    static u16 objPltt[16] = { 0, BLUE };
    static uint32_t rgba[256 * 192];
    static u16 under[256 * 192], over[256 * 192], atlas[NITRO_GPU_OBJ_ATLAS_W * NITRO_GPU_OBJ_ATLAS_H];
    static u8 overAlpha[256 * 192];
    static GXOamAttr oam[128];
    static NitroGpuObj objs[NITRO_GPU_OBJ_MAX];
    NitroRender2DSplit split;
    int i;

    Reset();
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    MakeTile4(tiles + 32, 1);
    MakeTile4(objTiles, 1);
    for (i = 0; i < 32 * 32; i++) {
        map1[i] = 1;                                 /* (BG1: red everywhere, behind the 3D) */
        map3[i] = i / 32 >= 18 ? 1 | (1 << 12) : 0;  /* (BG3: the box, green, rows 18 on) */
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    G2_SetBG3ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x1000,
                         GX_BG_CHARBASE_0x04000);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map1, 0, sizeof(map1));
    GX_LoadBG3Scr(map3, 0, sizeof(map3));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_LoadBGPltt(pltt1, 32, sizeof(pltt1));
    GX_LoadOBJ(objTiles, 0, sizeof(objTiles));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    G2_SetBG0Priority(1);
    G2_SetBG1Priority(3);
    G2_SetBG3Priority(0);             /* (the box, in front of the 3D) */
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));   /* all hidden */
    G2_SetOBJAttr(&oam[0], 100, 20, 1, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 0, 0);   /* (a drop above the box) */
    G2_SetOBJAttr(&oam[1], 40, 150, 1, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 0, 0);   /* (one behind the box) */
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1 | GX_PLANEMASK_BG3 | GX_PLANEMASK_OBJ);
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(over[22 * 256 + 102] == (BLUE | 0x8000));      /* (drawn alone: the drop in front of the 3D) */
    CHECK(over[152 * 256 + 42] == (GREEN | 0x8000));     /* (the box over the other) */
    split.gpuObjs = 2;
    split.gpuObj = objs;
    split.gpuObjAtlas = atlas;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 1 && split.gpuObjCount == 2 && split.gpuObjsUnder == 1 + 0);
    CHECK(!(over[22 * 256 + 102] & 0x8000));             /* (left out) */
    CHECK(over[152 * 256 + 42] == (GREEN | 0x8000));     /* (the box) */
    /* their places no change */
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    G2_SetOBJPosition(&oam[0], 104, 40);
    GX_LoadOAM(oam, 0, sizeof(oam));
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    /* one in front of it all too: both left out, the drops under */
    G2_SetOBJAttr(&oam[2], 60, 60, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 0, 0);
    GX_LoadOAM(oam, 0, sizeof(oam));
    split.gpuObjsLeftOut = 0;
    split.gpuObjsUnder = 0;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 1 && split.gpuObjCount == 3 && split.gpuObjsUnder == 1 + 0);
    oam[2].attr0 = (u16)((oam[2].attr0 & ~0x0300) | 0x0200);
    GX_LoadOAM(oam, 0, sizeof(oam));
    /* not: the box alpha blended (onto the 3D: the DS blends it with the drop) */
    G2_SetBlendAlpha(GX_BLEND_PLANEMASK_BG3, GX_BLEND_PLANEMASK_BG0, 8, 8);
    split.gpuObjsLeftOut = 0;
    split.gpuObjsUnder = 0;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 0);
    G2_SetBlendAlpha(GX_BLEND_PLANEMASK_NONE, GX_BLEND_PLANEMASK_NONE, 0, 0);
    /* nor a drop behind the 3D */
    G2_SetOBJPriority(&oam[1], 2);
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 0);
    G2_SetOBJPriority(&oam[1], 1);
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 1 && split.gpuObjsUnder == 1);
}

/* (the remaster's compositor) Engine A's sprites drawn by the compositor
 * itself (NitroRender2DSplit.gpuObjs: the HM cut-in): left out of the
 * picture when they're all in front of everything, each with its place,
 * size and flips, back to front, its pixels in the atlas once for the
 * sprites showing the same; their places then no reason to draw the
 * picture again. Found again in the next frame's OAM
 * (NitroPort_Render2DObjPlaces) for the in-between frames' halfway
 * places (NitroPort_GpuObjHalfway). */
/* (test_vram_written_while_drawing) The clock the 2D renderer times its
 * parts with, writing to a shown BG's tiles at its nth call: the game
 * writing the VRAM on its own core while the drawer draws a picture. */
static int sWriteAtCall, sClockCalls;
static u8 *sWriteAt;

static uint64_t WritingClock(void)
{
    if (++sClockCalls == sWriteAtCall && sWriteAt != NULL) {
        *sWriteAt ^= 0x11;
    }
    return (uint64_t)sClockCalls;
}

/* The VRAM a picture is drawn from is noted before it's drawn, never
 * after: what the game writes while it's drawn (after the picture read it)
 * is a change the next time. Noted after the drawing, such a write was in
 * the note and not in the picture, never drawn (the Underground's lower
 * screen black, the battle's bars moving in jumps). */
static void test_vram_written_while_drawing(void)
{
    static u8 tiles[64];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, BLUE };
    static u16 under[256 * 192], over[256 * 192];
    static u8 overAlpha[256 * 192];
    extern u8 NitroPort_BgVram[];
    NitroRender2DSplit split;
    int i, calls;

    Reset();
    MakeTile4(tiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 1;
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    /* (how many times a picture drawn whole asks the clock: the write goes
     * at the last, after the picture's drawn) */
    sClockCalls = 0;
    sWriteAt = NULL;
    NitroPort_Render2DSetClock(WritingClock);
    G2_SetBG1Offset(1, 0);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    calls = sClockCalls;
    CHECK(calls >= 2);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    /* a register changed, and the tile the BG shows written as it's drawn */
    sClockCalls = 0;
    sWriteAtCall = calls;
    sWriteAt = NitroPort_BgVram + 0x4000 + 32 + 5;   /* (tile 1, at the BG's characters) */
    G2_SetBG1Offset(2, 0);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    sWriteAt = NULL;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);   /* (the write: drawn again) */
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    NitroPort_Render2DSetClock(NULL);
}

/* The change check's OBJ VRAM, with the sprites in the picture: all of
 * it, as before the rain's check (a battle's HP and EXP bars, written every
 * frame, moved in jumps on the 3DS with the tiles alone); a change only
 * outside the tiles of the sprites shown counted for the log. As before,
 * not worked out with a change to the rest: a sprite moved is drawn again
 * the next time, to be sure. */
static void test_obj_vram_check(void)
{
    static u8 tiles[16 * 64];
    static u16 objPltt[256] = { 0, BLUE, GREEN };
    static u16 under[256 * 192], over[256 * 192];
    static u8 overAlpha[256 * 192];
    static GXOamAttr oam[128];
    extern u8 NitroPort_ObjVram[];
    NitroRender2DSplit split;
    int i;

    Reset();
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    for (i = 0; i < 16; i++) {
        MakeTile4(tiles + i * 32, 1 + (i & 1));
    }
    GX_LoadOBJ(tiles, 0, sizeof(tiles));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));   /* all hidden */
    G2_SetOBJAttr(&oam[0], 40, 30, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 2, 0, 0);    /* tile 2: bytes 64-95 */
    G2_SetOBJAttr(&oam[1], 100, 50, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_16x16, GX_OAM_COLORMODE_256, 8, 0, 0); /* tile 8: bytes 256-511 */
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_OBJ);
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);   /* (to be sure) */
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    (void)NitroPort_Render2DObjTilesUnseen(0);
    /* a tile no OBJ shows: a change too, and counted */
    NitroPort_ObjVram[40 * 32 + 4] ^= 0x5A;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DObjTilesUnseen(0) == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    NitroPort_ObjVram[0x1F000] ^= 0x5A;   /* (far from any) */
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    CHECK(NitroPort_Render2DObjTilesUnseen(0) == 1);
    /* one that shows: a change, not counted, then the same */
    NitroPort_ObjVram[2 * 32 + 5] ^= 0x11;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    CHECK(NitroPort_Render2DObjTilesUnseen(0) == 0);
    /* the 8-bit OBJ's last tile's second half; and back */
    NitroPort_ObjVram[256 + 3 * 64 + 40] ^= 0x22;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    NitroPort_ObjVram[256 + 3 * 64 + 40] ^= 0x22;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DObjTilesUnseen(0) == 0);
    /* a sprite moved: drawn, and again the next time to be sure */
    G2_SetOBJPosition(&oam[0], 44, 30);
    GX_LoadOAM(oam, 0, sizeof(oam));
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    /* moved again with its tiles written in the same frame: the same */
    G2_SetOBJPosition(&oam[0], 48, 30);
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_ObjVram[2 * 32 + 6] ^= 0x11;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    NitroPort_ObjVram[2 * 32 + 6] ^= 0x11;
    NitroPort_ObjVram[40 * 32 + 4] ^= 0x5A;
    NitroPort_ObjVram[0x1F000] ^= 0x5A;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    /* a bitmap OBJ: all of the OBJs' VRAM */
    G2_SetOBJAttr(&oam[1], 100, 50, 0, GX_OAM_MODE_BITMAPOBJ, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 0, 15, 0);
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    NitroPort_ObjVram[0x30000] ^= 0x44;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    NitroPort_ObjVram[0x30000] ^= 0x44;
    (void)NitroPort_Render2DObjTilesUnseen(0);
}

/* The same with the sprites drawn by the compositor (the rain's drops):
 * only the tiles the OBJs shown use (each once). */
static void test_obj_vram_check_tiles(void)
{
    static u8 tiles[16 * 64];
    static u16 objPltt[256] = { 0, BLUE, GREEN };
    static uint32_t rgba[256 * 192];
    static u16 under[256 * 192], over[256 * 192], atlas[NITRO_GPU_OBJ_ATLAS_W * NITRO_GPU_OBJ_ATLAS_H];
    static u8 overAlpha[256 * 192];
    static GXOamAttr oam[128];
    static NitroGpuObj objs[NITRO_GPU_OBJ_MAX];
    extern u8 NitroPort_ObjVram[];
    NitroRender2DSplit split;
    int i;

    Reset();
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    for (i = 0; i < 16; i++) {
        MakeTile4(tiles + i * 32, 1 + (i & 1));
    }
    GX_LoadOBJ(tiles, 0, sizeof(tiles));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));   /* all hidden */
    G2_SetOBJAttr(&oam[0], 40, 30, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 2, 0, 0);    /* tile 2: bytes 64-95 */
    G2_SetOBJAttr(&oam[1], 120, 70, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 2, 0, 0);    /* (tile 2 again) */
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_OBJ);
    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.gpuObjs = 1;
    split.gpuObj = objs;
    split.gpuObjAtlas = atlas;
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    (void)NitroPort_Render2DObjTilesUnseen(0);
    /* a tile no OBJ shows: not a change, nor counted */
    NitroPort_ObjVram[40 * 32 + 4] ^= 0x5A;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    CHECK(NitroPort_Render2DObjTilesUnseen(0) == 0);
    /* one that shows: a change, then the same */
    NitroPort_ObjVram[2 * 32 + 5] ^= 0x11;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    NitroPort_ObjVram[2 * 32 + 5] ^= 0x11;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    /* 2D mapping, 32 tiles a row: a 16x16 OBJ at tile 4 is tiles 4, 5, 36, 37 */
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_2D);
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));
    G2_SetOBJAttr(&oam[0], 40, 30, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_16x16, GX_OAM_COLORMODE_16, 4, 0, 0);
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    NitroPort_ObjVram[6 * 32] ^= 0x33;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    NitroPort_ObjVram[37 * 32 + 31] ^= 0x33;
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
    NitroPort_ObjVram[40 * 32 + 4] ^= 0x5A;
    NitroPort_ObjVram[6 * 32] ^= 0x33;
    NitroPort_ObjVram[37 * 32 + 31] ^= 0x33;
}

static void test_gpu_objs(void)
{
    static u8 tiles[2 * 32], bgTiles[2 * 32];
    static u16 map[32 * 32];
    static u16 bgPltt[16] = { GREY, RED };
    static u16 objPltt[16] = { 0, BLUE, GREEN };
    static uint32_t rgba[256 * 192];
    static u16 under[256 * 192], over[256 * 192], atlas[NITRO_GPU_OBJ_ATLAS_W * NITRO_GPU_OBJ_ATLAS_H];
    static u8 overAlpha[256 * 192];
    static GXOamAttr oam[128];
    static NitroGpuObj objs[NITRO_GPU_OBJ_MAX], places[NITRO_GPU_OBJ_MAX];
    NitroRender2DSplit split;
    const u16 blue = (u16)((31 << 1) | 1), green = (u16)((31 << 6) | 1);
    int i, x, y;

    Reset();
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    MakeTile4(tiles, 1);                /* OBJ tile 0: blue (green top-left) */
    MakeTile4(tiles + 32, 2);           /* OBJ tile 1: green */
    GX_LoadOBJ(tiles, 0, sizeof(tiles));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    MakeTile4(bgTiles + 32, 1);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 1;
    }
    G2_SetBG2ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                         GX_BG_CHARBASE_0x04000);
    GX_LoadBG2Char(bgTiles, 0, sizeof(bgTiles));
    GX_LoadBG2Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(bgPltt, 0, sizeof(bgPltt));
    G2_SetBG0Priority(2);
    G2_SetBG2Priority(1);
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);

    MI_CpuFillFast(oam, 0x0200, sizeof(oam));   /* all hidden */
    G2_SetOBJAttr(&oam[0], 40, 30, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_16x8, GX_OAM_COLORMODE_16, 0, 0, 0);
    G2_SetOBJAttr(&oam[1], 100, 50, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_FLIP_H,
                  GX_OAM_SHAPE_16x8, GX_OAM_COLORMODE_16, 0, 0, 0);
    G2_SetOBJAttr(&oam[2], 500, 70, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 1, 0, 0);   /* x -12: off the picture */
    G2_SetOBJAttr(&oam[3], 508, 90, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_8x8, GX_OAM_COLORMODE_16, 1, 0, 0);   /* x -4: half of it shows */
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG2 | GX_PLANEMASK_OBJ);

    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 0);   /* not asked for: drawn */
    CHECK(over[32 * 256 + 42] == (BLUE | 0x8000));

    split.gpuObjs = 1;
    split.gpuObj = objs;
    split.gpuObjAtlas = atlas;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 1);
    CHECK(over[32 * 256 + 42] == (RED | 0x8000));   /* the BG there, not the sprite */
    CHECK(split.gpuObjCount == 4);      /* (the one off the picture too: its picture for later) */
    /* back to front: OAM's last first */
    CHECK(objs[0].x == -4 && objs[0].y == 90 && objs[0].w == 8 && objs[0].h == 8 && objs[0].rawX == 508);
    CHECK(objs[1].x == -12 && objs[1].y == 70);
    CHECK(objs[2].x == 100 && objs[2].y == 50 && objs[2].hflip == 1 && objs[2].vflip == 0);
    CHECK(objs[3].x == 40 && objs[3].y == 30 && objs[3].w == 16 && objs[3].h == 8 && objs[3].hflip == 0);
    CHECK(objs[2].ax == objs[3].ax && objs[2].ay == objs[3].ay);   /* the same picture, once */
    CHECK(objs[0].ax != objs[3].ax || objs[0].ay != objs[3].ay);
    CHECK(objs[0].ax == objs[1].ax && objs[0].ay == objs[1].ay);
    CHECK(objs[3].key != objs[2].key);                               /* (flipped) */
    x = objs[3].ax;
    y = objs[3].ay;
    CHECK(atlas[y * NITRO_GPU_OBJ_ATLAS_W + x] == green);             /* tile 0's top left */
    CHECK(atlas[(y + 2) * NITRO_GPU_OBJ_ATLAS_W + x + 2] == blue);
    CHECK(atlas[(y + 2) * NITRO_GPU_OBJ_ATLAS_W + x + 10] == green);  /* tile 1 */
    CHECK(atlas[(y + 2) * NITRO_GPU_OBJ_ATLAS_W + x + 16] == 0);      /* a clear pixel after it */

    /* their places alone: not drawn again; what they show: drawn */
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    NitroPort_Render2DSplitIfChanged(0, under, &split);
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    G2_SetOBJPosition(&oam[0], 64, 31);
    GX_LoadOAM(oam, 0, sizeof(oam));
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
    CHECK(NitroPort_Render2DObjPlaces(0, places, NITRO_GPU_OBJ_MAX) == 3);
    CHECK(places[0].x == 64 && places[0].y == 31 && places[0].key == objs[3].key && places[2].x == -4);
    CHECK(places[0].moved == 0 && places[1].moved == 0);
    /* (what the game told of each entry: with its place) */
    {
        uint8_t told[128] = { 0 };
        int16_t mx[128] = { 0 }, my[128] = { 0 };

        told[0] = 1, mx[0] = -3, my[0] = 7;
        told[1] = 2, mx[1] = 5;
        NitroPort_SetOamMoves(told, mx, my);
        CHECK(NitroPort_Render2DObjPlaces(0, places, NITRO_GPU_OBJ_MAX) == 3);
        CHECK(places[0].moved == 1 && places[0].mdx == -3 && places[0].mdy == 7);
        CHECK(places[1].moved == 2 && places[1].mdx == 0 && places[2].moved == 0);
        told[0] = told[1] = 0;
        NitroPort_SetOamMoves(told, mx, my);
    }
    /* (nor which entry shows which, nor one going, while all that show
     * are of those the picture left out: the rain's drops come and go,
     * OAM's entries taken in turn) */
    {
        GXOamAttr keep[4];

        memcpy(keep, oam, sizeof(keep));
        oam[0] = keep[2];
        oam[2] = keep[0];   /* (the two swapped) */
        GX_LoadOAM(oam, 0, sizeof(oam));
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
        oam[3].attr0 = (u16)((oam[3].attr0 & ~0x0300) | 0x0200);   /* (one hidden) */
        oam[2].attr0 = (u16)((oam[2].attr0 & ~0x0300) | 0x0200);
        GX_LoadOAM(oam, 0, sizeof(oam));
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
        memcpy(oam, keep, sizeof(keep));
        GX_LoadOAM(oam, 0, sizeof(oam));
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);   /* (all back) */
    }
    G2_SetOBJCharName(&oam[0], 1);
    GX_LoadOAM(oam, 0, sizeof(oam));
    CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);   /* (a picture the last didn't have) */
    G2_SetOBJCharName(&oam[0], 0);
    G2_SetOBJPosition(&oam[0], 40, 30);
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_Render2DSplit(0, under, &split);

    /* What they show alone changed (the HM cut-in's sprites each step):
     * only they are made again, the layers as they were, and all of it the
     * same as drawn whole; anything else changed with them, or the layers
     * drawn into otherwise since: drawn whole */
    {
        static u16 under2[256 * 192], over2[256 * 192], saved[256 * 192], savedOver[256 * 192];
        static u16 atlas2[NITRO_GPU_OBJ_ATLAS_W * NITRO_GPU_OBJ_ATLAS_H];
        static u8 overAlpha2[256 * 192];
        static NitroGpuObj objs2[NITRO_GPU_OBJ_MAX];
        NitroRender2DSplit whole;
        int k, same;

        G2_SetBG2Offset(3, 0);   /* (a change of the picture: drawn whole, and noted) */
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
        (void)NitroPort_Render2DSpritesOnly(0);
        memcpy(saved, under, sizeof(saved));
        memcpy(savedOver, over, sizeof(savedOver));
        G2_SetOBJCharName(&oam[0], 1);
        GX_LoadOAM(oam, 0, sizeof(oam));
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
        CHECK(NitroPort_Render2DSpritesOnly(0) == 1);
        CHECK(memcmp(under, saved, sizeof(saved)) == 0 && memcmp(over, savedOver, sizeof(savedOver)) == 0);
        CHECK(split.gpuObjsLeftOut == 1 && split.gpuObjCount == 4 && split.has3d == 1);
        memset(&whole, 0, sizeof(whole));
        whole.over = over2;
        whole.overAlpha = overAlpha2;
        whole.gpuObjs = 1;
        whole.gpuObj = objs2;
        whole.gpuObjAtlas = atlas2;
        NitroPort_Render2DSplit(0, under2, &whole);
        CHECK(memcmp(under2, under, sizeof(under2)) == 0 && memcmp(over2, over, sizeof(over2)) == 0);
        CHECK(memcmp(overAlpha2, overAlpha, sizeof(overAlpha2)) == 0);
        CHECK(memcmp(&whole, &split, offsetof(NitroRender2DSplit, over)) == 0);   /* (all it says of the picture) */
        same = whole.gpuObjCount == split.gpuObjCount && memcmp(atlas2, atlas, sizeof(atlas2)) == 0;
        for (k = 0; k < whole.gpuObjCount && same; k++) {
            same = memcmp(&objs2[k], &objs[k], sizeof(objs[k])) == 0;
        }
        CHECK(same);
        /* (the other one drawn into these layers since, as the 3DS draws a
         * picture whole when none was free: whole again the next time) */
        G2_SetBG2Offset(9, 0);
        NitroPort_Render2DSplit(0, under, &split);
        G2_SetBG2Offset(3, 0);
        G2_SetOBJCharName(&oam[0], 0);
        GX_LoadOAM(oam, 0, sizeof(oam));
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
        CHECK(NitroPort_Render2DSpritesOnly(0) == 0);
        memset(&whole, 0, sizeof(whole));
        whole.over = over2;
        whole.overAlpha = overAlpha2;
        whole.gpuObjs = 1;
        whole.gpuObj = objs2;
        whole.gpuObjAtlas = atlas2;
        NitroPort_Render2DSplit(0, under2, &whole);
        CHECK(memcmp(under2, under, sizeof(under2)) == 0 && memcmp(over2, over, sizeof(over2)) == 0);
        /* (a sprite and a BG's scroll together: whole) */
        /* (the VRAM noted as it was drawn, the sprites' tiles too: not
         * drawn again to be sure) */
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
        CHECK(NitroPort_Render2DSpritesOnly(0) == 0);
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);
        G2_SetOBJCharName(&oam[0], 1);
        GX_LoadOAM(oam, 0, sizeof(oam));
        G2_SetBG2Offset(4, 0);
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
        CHECK(NitroPort_Render2DSpritesOnly(0) == 0);
        NitroPort_Render2DSplit(0, under2, &whole);
        CHECK(memcmp(under2, under, sizeof(under2)) == 0 && memcmp(over2, over, sizeof(over2)) == 0);
        /* (the sprites' colours alone: theirs only) */
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 0);   /* (the VRAM noted as it was drawn) */
        (void)NitroPort_Render2DSpritesOnly(0);
        {
            static u16 objPltt2[16] = { 0, RED, GREEN };

            GX_LoadOBJPltt(objPltt2, 0, sizeof(objPltt2));
        }
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
        CHECK(NitroPort_Render2DSpritesOnly(0) == 1);
        NitroPort_Render2DSplit(0, under2, &whole);
        CHECK(memcmp(under2, under, sizeof(under2)) == 0 && memcmp(atlas2, atlas, sizeof(atlas2)) == 0);
        /* (a sprite turned affine: not left out, drawn whole with it in) */
        GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
        (void)NitroPort_Render2DSpritesOnly(0);
        G2_SetOBJAttr(&oam[1], 100, 50, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_AFFINE,
                      GX_OAM_SHAPE_16x8, GX_OAM_COLORMODE_16, 0, 0, 0);
        GX_LoadOAM(oam, 0, sizeof(oam));
        CHECK(NitroPort_Render2DSplitIfChanged(0, under, &split) == 1);
        CHECK(NitroPort_Render2DSpritesOnly(0) == 0 && split.gpuObjsLeftOut == 0);
        G2_SetOBJAttr(&oam[1], 100, 50, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_FLIP_H,
                      GX_OAM_SHAPE_16x8, GX_OAM_COLORMODE_16, 0, 0, 0);
        G2_SetOBJCharName(&oam[0], 0);
        GX_LoadOAM(oam, 0, sizeof(oam));
        G2_SetBG2Offset(0, 0);
        NitroPort_Render2DSplit(0, under, &split);
    }

    /* the frame between two: each where it is halfway (the nearest of its
     * kind, each the other's nearest); one going off or come on moved as
     * most of its kind; back to front */
    {
        NitroGpuObj before[4], after[4], out[8];
        int n;

        memset(before, 0, sizeof(before));
        memset(after, 0, sizeof(after));
        before[0] = objs[3];                                     /* (40, 30) */
        before[1] = objs[3];
        before[1].x = 200, before[1].rawX = 200;                 /* another of its kind */
        before[2] = objs[3];
        before[2].x = 300, before[2].rawX = 300;                 /* a third, going off */
        after[0] = objs[3];
        after[0].x = 64, after[0].rawX = 64;
        after[1] = before[1];
        after[1].x = 224, after[1].rawX = 224;
        after[2] = before[1];
        after[2].x = -30, after[2].rawX = 482;                   /* a fourth, come on */
        n = NitroPort_GpuObjsBetween(before, 3, after, 3, out, 8);
        CHECK(n == 4);
        /* (OAM's last first: the one come on behind, then before's) */
        CHECK(out[0].x == -42 && out[0].y == 30);                /* come on: half of 24 back */
        CHECK(out[1].x == 312 && out[1].y == 30);                /* going off: half of 24 on */
        CHECK(out[2].x == 212 && out[2].y == 30);
        CHECK(out[3].x == 52 && out[3].y == 30);
        /* none before: after's as they are, back to front */
        n = NitroPort_GpuObjsBetween(before, -1, after, 3, out, 8);
        CHECK(n == 3 && out[0].x == -30 && out[2].x == 64 && out[2].y == 30);
        /* round OAM's 512: 504 to 16 is 24 to the right */
        before[3] = objs[3];
        before[3].rawX = 504, before[3].x = -8;
        after[3] = before[3];
        after[3].rawX = 16, after[3].x = 16, after[3].rawY = 40, after[3].y = 40;   /* and 10 down */
        n = NitroPort_GpuObjsBetween(&before[3], 1, &after[3], 1, out, 8);
        CHECK(n == 1 && out[0].x == 4 && out[0].y == 35);
        after[3].rawX = 120;                                     /* too far: not it, and nothing moves */
        n = NitroPort_GpuObjsBetween(&before[3], 1, &after[3], 1, out, 8);
        CHECK(n == 1 && out[0].x == -8);
        /* one leaving, another of its kind coming on nearer to a third:
         * each the other's nearest, or not one moving */
        before[0].rawX = before[0].x = 100;
        after[0] = before[0];
        after[0].rawX = after[0].x = 190;                        /* 90 from before[0], 10 from before[1] (200) */
        n = NitroPort_GpuObjsBetween(before, 2, after, 1, out, 8);
        CHECK(n == 2 && out[0].x == 195 && out[1].x == 95);   /* (the other, on its own, as its kind) */
        /* another picture, one of its size near: its next frame (the
         * newer picture, halfway); another size: not it */
        after[0].key ^= 1;
        after[0].rawX = after[0].x = 120;
        n = NitroPort_GpuObjsBetween(before, 1, after, 1, out, 8);
        CHECK(n == 1 && out[0].x == 110 && out[0].key == after[0].key);
        after[0].w = 32;
        n = NitroPort_GpuObjsBetween(before, 1, after, 1, out, 8);
        CHECK(n == 1 && out[0].x == 100 && out[0].key == before[0].key);
        /* told of by the game (a weather's drops, NitroGpuObj.moved: further
         * a step than one's found): after's half its move back, one just
         * come on half the middle move of its kind's; before's not drawn */
        {
            NitroGpuObj b2[2], a2[3];

            b2[0] = objs[3];
            b2[0].x = b2[0].rawX = 100, b2[0].y = b2[0].rawY = 20, b2[0].moved = 1;
            b2[1] = objs[3];
            b2[1].x = b2[1].rawX = 300, b2[1].moved = 2;
            a2[0] = b2[0];
            a2[0].x = a2[0].rawX = 90, a2[0].y = a2[0].rawY = 80, a2[0].mdx = -10, a2[0].mdy = 60;
            a2[1] = b2[1];
            a2[1].x = a2[1].rawX = 292, a2[1].y = a2[1].rawY = 70, a2[1].moved = 1, a2[1].mdx = -8, a2[1].mdy = 40;
            a2[2] = objs[3];
            a2[2].x = a2[2].rawX = 50, a2[2].y = a2[2].rawY = 10, a2[2].moved = 2;   /* (come on) */
            n = NitroPort_GpuObjsBetween(b2, 2, a2, 3, out, 8);
            CHECK(n == 3);
            CHECK(out[0].x == 54 && out[0].y == -20);    /* (-8, 60: the middle of -10, -8 and of 40, 60) */
            CHECK(out[1].x == 296 && out[1].y == 50);
            CHECK(out[2].x == 95 && out[2].y == 50);
            /* none before: as they are */
            n = NitroPort_GpuObjsBetween(b2, -1, a2, 3, out, 8);
            CHECK(n == 3 && out[0].x == 50 && out[2].x == 90 && out[2].y == 80);
            /* one not told of isn't found among those told of */
            b2[0].moved = 0;
            a2[0].moved = 1;
            a2[0].x = a2[0].rawX = 104, a2[0].y = a2[0].rawY = 20, a2[0].mdx = 30, a2[0].mdy = 0;
            n = NitroPort_GpuObjsBetween(b2, 1, a2, 1, out, 8);
            CHECK(n == 2 && out[0].x == 89 && out[1].x == 100);   /* (after's 15 back; before's, on its own, where it is) */
        }
    }

    /* not all in front of everything: drawn in the picture */
    G2_SetOBJPriority(&oam[1], 2);      /* behind BG2 */
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 0);
    G2_SetOBJPriority(&oam[1], 0);
    G2_SetOBJMode(&oam[1], GX_OAM_MODE_XLU, GX_OAM_COLORMODE_16);   /* semi-transparent */
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 0);
    G2_SetOBJMode(&oam[1], GX_OAM_MODE_NORMAL, GX_OAM_COLORMODE_16);
    GX_LoadOAM(oam, 0, sizeof(oam));
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 1);
    /* a weather's (gpuObjs 2): a BG in front of them showing nothing doesn't
     * count (the message box's, closed); one showing something does */
    {
        static u16 blank[32 * 32];

        G2_SetOBJPriority(&oam[1], 2);      /* behind BG2 */
        GX_LoadOAM(oam, 0, sizeof(oam));
        split.gpuObjs = 2;
        NitroPort_Render2DSplit(0, under, &split);
        /* (BG2 the one in front of the 3D, the sprite in front of the 3D:
         * left out to be drawn under that layer, test_text_box_objs) */
        CHECK(split.gpuObjsLeftOut == 1 && split.gpuObjsUnder == 1 + 1);
        G2_SetBG0Priority(1);               /* (behind the 3D too: in the picture) */
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuObjsLeftOut == 0);
        G2_SetBG0Priority(2);
        memset(blank, 0, sizeof(blank));
        GX_LoadBG2Scr(blank, 0, sizeof(blank));
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuObjsLeftOut == 1 && split.gpuObjCount == 4);
        split.gpuObjs = 1;
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuObjsLeftOut == 0);   /* (the cut-in's as before) */
        GX_LoadBG2Scr(map, 0, sizeof(map));
        G2_SetOBJPriority(&oam[1], 0);
        GX_LoadOAM(oam, 0, sizeof(oam));
        NitroPort_Render2DSplit(0, under, &split);
        CHECK(split.gpuObjsLeftOut == 1);
    }
    /* a window: shown inside and outside it, fine; hidden outside: drawn */
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    G2_SetWnd0Position(0, 40, 128, 100);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG2 | GX_WND_PLANEMASK_OBJ, FALSE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_OBJ, TRUE);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 1);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG0, TRUE);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 0);
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
    /* a colour effect on them: drawn */
    G2_SetBlendBrightness(GX_BLEND_PLANEMASK_OBJ, 8);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 0);
    G2_BlendNone();
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 1);
    /* the sprites' layer off: none to draw */
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG2);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuObjsLeftOut == 1 && split.gpuObjCount == 0);
    CHECK(NitroPort_Render2DObjPlaces(0, places, NITRO_GPU_OBJ_MAX) == 0);
    MI_CpuClearFast(NitroPort_Oam, 0x800);
}

/* The field at the DS's pixel size (NitroRender2DSplit.top): a 400 x 240
 * picture, the DS's in its middle (line 0 at 24, x 0 at 72). A clipped
 * BG's map past the DS's lines isn't shown (its leftover tiles), but a
 * line one colour across goes on; the OBJs go on above and below as on a
 * taller screen; an unclipped BG's map goes on; the 3D on every line. */
/* Squeeze against the DS (NitroRender2DSplit.stretch): squeezed pixel x
 * covers [mid2 * 128 + (x * 256 - mid2 * 128) * 5 / 4, + 320) of the DS's
 * line in 1/256 pixels; the DS pixels whose middles fall there are its.
 * holes: DS pixels shown whose squeezed pixel is clear. extra: squeezed
 * pixels shown not in the colour of one of their DS pixels shown. */
static void SqueezeParity(const u16 *ds, const u16 *sq, int y0, int y1, int mid2, int *holes, int *extra)
{
    int y, x, sx;

    for (y = y0; y < y1; y++) {
        const u16 *dl = ds + y * 256, *sl = sq + y * 256;

        for (x = 0; x < 256; x++) {
            int lo = mid2 * 128 + (x * 256 - mid2 * 128) * 5 / 4;
            int match = 0;

            for (sx = 0; sx < 256; sx++) {
                int c = sx * 256 + 128;

                if (c < lo || c >= lo + 320 || !(dl[sx] & 0x8000)) {
                    continue;
                }
                if (!(sl[x] & 0x8000)) {
                    ++*holes;
                } else if (sl[x] == dl[sx]) {
                    match = 1;
                }
            }
            if ((sl[x] & 0x8000) && !match) {
                ++*extra;
            }
        }
    }
}

/* SqueezeParity over a 16 x 16 OBJ at (100, 50) drawn through each matrix
 * of a sweep (normal and double size), plus the matrices that showed holes
 * in the trainer battle intro's Poké Ball; the OBJ's tiles already loaded. */
static void SqueezeParitySweep(GXOamAttr *oam, u16 *under, u16 *over, u16 *ds, NitroRender2DSplit *split)
{
    /* OAM 8.8 */
    static const s16 guardMats[][4] = {
        { 119, 48, -48, 119 }, { 118, 48, -48, 118 }, { 120, 48, -48, 120 },
        { 119, 47, -47, 119 }, { 119, 49, -49, 119 }, { 237, 95, -95, 237 },
        { 178, 72, -72, 178 }, { 89, 36, -36, 89 }, { 192, 0, 0, 192 },
        { 128, 0, 0, 128 }, { 256, 0, 0, 256 }, { 320, 0, 0, 320 },
    };
    static const int scales[] = { 96, 128, 192, 256, 320, 512 };   /* 8.8: texels per pixel */
    int nGuard = (int)(sizeof(guardMats) / sizeof(guardMats[0]));
    int nSweep = 24 * (int)(sizeof(scales) / sizeof(scales[0]));
    int caseN, dbl, holes = 0, extra = 0, shown = 0;

    for (dbl = 0; dbl < 2; dbl++) {
        for (caseN = 0; caseN < nGuard + nSweep; caseN++) {
            GXOamEffect effect = dbl ? GX_OAM_EFFECT_AFFINE_DOUBLE : GX_OAM_EFFECT_AFFINE;
            int box = dbl ? 32 : 16, i, m[4];
            MtxFx22 matrix;

            if (caseN < nGuard) {
                for (i = 0; i < 4; i++) {
                    m[i] = guardMats[caseN][i];
                }
            } else {
                int k = caseN - nGuard;
                double a = (k % 24) * (3.14159265358979 / 12) + 0.07;   /* off the axes */
                double s = scales[k / 24];

                m[0] = (int)lround(cos(a) * s);
                m[1] = (int)lround(sin(a) * s);
                m[2] = (int)lround(-sin(a) * s);
                m[3] = (int)lround(cos(a) * s);
            }
            matrix._00 = (fx32)m[0] << 4;   /* (G2_SetOBJAffine: fx32 >> 4) */
            matrix._01 = (fx32)m[1] << 4;
            matrix._10 = (fx32)m[2] << 4;
            matrix._11 = (fx32)m[3] << 4;
            MI_CpuFillFast(oam, 0x0200, 128 * sizeof(GXOamAttr));
            G2_SetOBJAttr(&oam[0], 100, 50, 0, GX_OAM_MODE_NORMAL, FALSE, effect, GX_OAM_SHAPE_16x16,
                          GX_OAM_COLORMODE_16, 0, 0, 0);
            G2_SetOBJEffect(&oam[0], effect, 0);
            G2_SetOBJAffine((GXOamAffine *)&oam[0], &matrix);
            DC_FlushRange(oam, 128 * sizeof(GXOamAttr));
            GX_LoadOAM(oam, 0, 128 * sizeof(GXOamAttr));
            split->stretch = 0;
            memset(over, 0, 256 * 192 * sizeof(u16));
            NitroPort_Render2DSplit(0, under, split);
            memcpy(ds, over, 256 * 192 * sizeof(u16));
            split->stretch = 1;
            memset(over, 0, 256 * 192 * sizeof(u16));
            NitroPort_Render2DSplit(0, under, split);
            for (i = 0; i < 256 * 192; i++) {
                shown += (ds[i] & 0x8000) != 0;
            }
            SqueezeParity(ds, over, 50, 50 + box, 2 * 100 + box, &holes, &extra);
        }
    }
    CHECK(shown > 0);
    CHECK(holes == 0);
    CHECK(extra == 0);
    if (holes || extra) {
        printf("squeeze parity: %d holes, %d extra (%d DS pixels shown)\n", holes, extra, shown);
    }
}

/* A battle's start stretched over the wider screen (NitroRender2DSplit.
 * stretch): the DS's layout, each OBJ 4/5 as wide round its middle. */
static void test_stretch_squeeze(void)
{
    static u8 objTile[4 * 32];
    static u16 objPltt[16] = { 0, BLUE };
    static GXOamAttr oam[128];
    static uint32_t rgba[256 * 192];
    static u16 under[256 * 192], over[256 * 192];
    static u8 overAlpha[256 * 192];
    NitroRender2DSplit split;
    int i, x, first = -1, last = -1;

    Reset();
    memset(objTile, 0x11, sizeof(objTile));   /* a 16 x 16 OBJ, all blue */
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    G2_SetBG0Priority(3);
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    GX_LoadOBJ(objTile, 0, sizeof(objTile));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));
    G2_SetOBJAttr(&oam[0], 100, 50, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_16x16,
                  GX_OAM_COLORMODE_16, 0, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_OBJ);
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);

    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.stretch = 1;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.has3d);
    for (x = 0; x < 256; x++) {
        if (over[58 * 256 + x] & 0x8000) {
            if (first < 0) {
                first = x;
            }
            last = x;
        }
    }
    /* 16 wide at x 100, now 13 round its middle (108): 102-114 */
    CHECK(first == 102 && last == 114);
    /* its height as it was */
    CHECK((over[50 * 256 + 108] & 0x8000) && (over[65 * 256 + 108] & 0x8000) && !(over[66 * 256 + 108] & 0x8000));
    /* without: 100-115 */
    split.stretch = 0;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK((over[58 * 256 + 100] & 0x8000) && (over[58 * 256 + 115] & 0x8000) && !(over[58 * 256 + 116] & 0x8000));

    /* two OBJs side by side, one picture (x 100-131): narrower round its
     * middle (116) as one, no gap between them: 104-128 */
    G2_SetOBJAttr(&oam[1], 116, 50, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_16x16,
                  GX_OAM_COLORMODE_16, 0, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    split.stretch = 1;
    NitroPort_Render2DSplit(0, under, &split);
    first = last = -1;
    for (x = 0; x < 256; x++) {
        if (over[58 * 256 + x] & 0x8000) {
            if (first < 0) {
                first = x;
            }
            last = x;
        } else if (first >= 0 && last == x - 1) {
            break;   /* (the end of the first run) */
        }
    }
    /* (103 shows most of the DS's pixel 100: 12.5 either side of 116) */
    CHECK(first == 103 && last == 128);

    /* Squeezed OBJs against the DS's: every pixel the DS shows lands in a
     * squeezed pixel shown, and nothing shown the DS wouldn't (no holes
     * where squeeze steps past a column, no edges grown over clear
     * texels), for fine stripes, a two-colour checker and an outlined
     * ball with a clear seam, rotated and scaled, plain and flipped. */
    {
        static u8 tiles[3][4 * 32];
        static const u16 pltt[16] = { 0, BLUE, RED };
        static u16 ds[256 * 192];
        int p, row, col, flip;

        memset(tiles, 0, sizeof(tiles));
        for (row = 0; row < 16; row++) {
            for (col = 0; col < 16; col++) {
                int byte = ((row / 8) * 2 + (col / 8)) * 32 + (row & 7) * 4 + ((col & 7) >> 1);
                int shift = (col & 1) ? 4 : 0;
                int dx = 2 * col - 15, dy = 2 * row - 15, d2 = dx * dx + dy * dy;
                int idx[3];

                idx[0] = (col & 1) ? 1 : 0;                      /* odd columns */
                idx[1] = ((row ^ col) & 1) ? 0 : 1 + (row & 1);  /* checker, two colours */
                idx[2] = d2 > 15 * 15 ? 0 : d2 > 12 * 12 ? 2 : row == 7 ? 0 : 1;   /* ball */
                for (p = 0; p < 3; p++) {
                    tiles[p][byte] = (u8)(tiles[p][byte] | idx[p] << shift);
                }
            }
        }
        GX_LoadOBJPltt(pltt, 0, sizeof(pltt));
        for (p = 0; p < 3; p++) {
            GX_LoadOBJ(tiles[p], 0, sizeof(tiles[p]));
            SqueezeParitySweep(oam, under, over, ds, &split);
            for (flip = 0; flip < 2; flip++) {
                int holes = 0, extra = 0;

                MI_CpuFillFast(oam, 0x0200, sizeof(oam));
                G2_SetOBJAttr(&oam[0], 100, 50, 0, GX_OAM_MODE_NORMAL, FALSE,
                              flip ? GX_OAM_EFFECT_FLIP_HV : GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_16x16,
                              GX_OAM_COLORMODE_16, 0, 0, 0);
                DC_FlushRange(oam, sizeof(oam));
                GX_LoadOAM(oam, 0, sizeof(oam));
                split.stretch = 0;
                memset(over, 0, sizeof(over));
                NitroPort_Render2DSplit(0, under, &split);
                memcpy(ds, over, sizeof(ds));
                split.stretch = 1;
                memset(over, 0, sizeof(over));
                NitroPort_Render2DSplit(0, under, &split);
                SqueezeParity(ds, over, 50, 66, 2 * 100 + 16, &holes, &extra);
                CHECK(holes == 0 && extra == 0);
            }
        }
        GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    }
}

/* The grass's battle start (encounter_effect.c's ScreenSlice) on each
 * line, as its V-blank and H-blank set it for the value v (fx32): slices of
 * pps lines, each other one scrolled the other way; window 0 the part a
 * slice scrolled right shows (everything), window 1 the part of one
 * scrolled left it hides (nothing), outside the one on, the other. */
static void SetSliceLines(fx32 v, int pps)
{
    int y, x = v >> FX32_SHIFT;

    if (x >= 0) {
        G2_SetWnd0Position(0, 0, 255 - x, 192);
        G2_SetWnd1Position(0, 0, 1 + x, 192);
    } else {
        G2_SetWnd0Position(0, 0, 255 + x, 192);
        G2_SetWnd1Position(0, 0, 1 - x, 192);
    }
    for (y = 0; y < 192; y++) {
        int cur = ((y / pps) % 2) == 0 ? v >> FX32_SHIFT : -v >> FX32_SHIFT, bg;
        u8 *l = NitroPort_LineRegs.regs[0][y];

        memcpy(l, NitroPort_IoReg, NITRO_LINE_REGS);
        memcpy(NitroPort_LineRegs.regs[1][y], NitroPort_IoReg + 0x1000, NITRO_LINE_REGS);
        for (bg = 0; bg < 4; bg++) {
            l[0x10 + bg * 4] = (u8)cur;
            l[0x11 + bg * 4] = (u8)((cur >> 8) & 1);
        }
        l[1] = (u8)((l[1] & 0x1F) | (cur >= 0 ? 0x20 : 0x40));   /* (DISPCNT: window 0, or 1) */
        l[0x4A] = cur >= 0 ? 0x00 : 0x3F;                       /* (WINOUT) */
    }
    NitroPort_LineRegs.active = 1;
    NitroPort_LineRegs.serial++;
}

/* The windows of an H-blank effect left out of the picture for the
 * compositor (NitroRender2DSplit.gpuSpans): the grass's slices, each
 * line's shown part; the picture the same but where the windows hide the
 * 3D (over shows nothing there: the backdrop's the compositor's), and
 * NitroPort_Render2DLineSpansNow the same; not where it can't be. And the
 * lines halfway from one frame to the next. */
static void test_gpu_spans(void)
{
    static u8 tiles[3 * 32];
    static u16 map1[32 * 32], map2[32 * 32], pltt[16] = { GREY, WHITE, RED };
    static uint32_t rgba[256 * 192];
    static u16 under0[256 * 192], over0[256 * 192], under1[256 * 192], over1[256 * 192];
    static u8 alpha0[256 * 192], alpha1[256 * 192];
    static NitroRender2DSplit split0, split1;
    static NitroLineSpans now, before, after;
    static float scroll[192], lo[192], hi[192];
    int i, x, y, same = 1, edges = 1, spansOk = 1;

    Reset();
    memset(tiles + 32, 0x11, 32);   /* tile 1: white */
    memset(tiles + 64, 0x22, 32);   /* tile 2: red */
    for (i = 0; i < 32 * 32; i++) {
        map1[i] = 1;
        map2[i] = (i / 32 >= 10 && i / 32 < 12 && i % 32 < 16) ? 2 : 0;   /* (red on lines 80-95, x 0-127) */
    }
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    G2_SetBG0Priority(1);
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    G2_SetBG2ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                         GX_BG_CHARBASE_0x04000);
    G2_SetBG1Priority(3);
    G2_SetBG2Priority(0);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map1, 0, sizeof(map1));
    GX_LoadBG2Scr(map2, 0, sizeof(map2));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1);   /* (BG2, in front of the 3D, below) */
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG1 | GX_WND_PLANEMASK_BG2 | GX_WND_PLANEMASK_BG3 |
                              GX_WND_PLANEMASK_OBJ,
                          TRUE);
    G2_SetWnd1InsidePlane(GX_WND_PLANEMASK_NONE, FALSE);
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);

    /* the first step out: 10.3 pixels (slices of 2 lines: the first two
     * lines scrolled 11 right, their 12 on the left hidden; the next two
     * 10 left, their 12 on the right) */
    SetSliceLines(-FX32_CONST(10.3), 2);
    memset(&split0, 0, sizeof(split0));
    split0.over = over0;
    split0.overAlpha = alpha0;
    split0.stretch = 1;
    split0.windowsToEdge = 1;
    split1 = split0;
    split1.over = over1;
    split1.overAlpha = alpha1;
    split1.gpuSpans = 1;
    NitroPort_Render2DSplit(0, under0, &split0);
    NitroPort_Render2DSplit(0, under1, &split1);
    CHECK(split0.has3d && split0.scroll3dLines && !split0.gpuSpansOn);
    CHECK(split1.gpuSpansOn);
    CHECK(split1.spanLo[0] == 12 && split1.spanHi[0] == 256 && split1.spanLo[1] == 12);
    CHECK(split1.spanLo[2] == 0 && split1.spanHi[2] == 244 && split1.spanHi[3] == 244);
    CHECK(split1.spanLo[4] == 12 && split1.spanLo[191] == 0);
    for (y = 0; y < 192; y++) {
        for (x = 0; x < 256; x++) {
            int k = y * 256 + x, hidden = x < split1.spanLo[y] || x >= split1.spanHi[y];

            same &= under0[k] == under1[k];
            if (hidden) {
                /* (the picture's own: the backdrop in front of it all) */
                edges &= over0[k] == (GREY | 0x8000) && alpha0[k] == 16 && !(over1[k] & 0x8000);
            } else {
                same &= over0[k] == over1[k] && (!(over0[k] & 0x8000) || alpha0[k] == alpha1[k]);
            }
        }
    }
    CHECK(same);
    CHECK(edges);
    /* (nothing in front of the 3D) */
    for (i = 0, x = 0; i < 256 * 192; i++) {
        x |= over1[i] & 0x8000;
    }
    CHECK(x == 0);
    /* the frame's lines, as the picture has them */
    NitroPort_Render2DLineSpansNow(1, &now);
    CHECK(now.on && now.slices);
    for (y = 0; y < 192; y++) {
        spansOk &= now.lo[y] == split1.spanLo[y] && now.hi[y] == split1.spanHi[y] &&
                   now.scroll[y] == split1.scroll3dLine[y];
    }
    CHECK(spansOk);
    CHECK(now.scroll[0] == 512 - 11 && now.scroll[2] == 10);

    /* something in front of the 3D (BG2 on lines 80-95; a trainer's battle
     * start's Poke Ball halves, sprites, moving with the screen's halves):
     * the windows in the picture, all of it as without */
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1 | GX_PLANEMASK_BG2);
    NitroPort_Render2DSplit(0, under0, &split0);
    NitroPort_Render2DSplit(0, under1, &split1);
    CHECK(!split1.gpuSpansOn && split1.scroll3dLines);
    CHECK((over1[80 * 256 + 50] & 0x7FFF) == RED && (over1[82 * 256 + 50] & 0x7FFF) == RED);
    CHECK(memcmp(under0, under1, sizeof(under0)) == 0 && memcmp(over0, over1, sizeof(over0)) == 0 &&
          memcmp(alpha0, alpha1, sizeof(alpha0)) == 0);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1);

    /* not stretched: the windows in the picture */
    split1.stretch = 0;
    NitroPort_Render2DSplit(0, under1, &split1);
    CHECK(!split1.gpuSpansOn);
    split1.stretch = 1;
    /* a line with a window showing some layers only: in the picture */
    NitroPort_LineRegs.regs[0][50][0x4A] = 0x02;
    NitroPort_Render2DSplit(0, under1, &split1);
    CHECK(!split1.gpuSpansOn && split1.scroll3dLines);
    CHECK(over1[51 * 256 + 250] == (GREY | 0x8000));   /* (line 51's right: hidden, the backdrop in it) */
    NitroPort_Render2DLineSpansNow(1, &now);
    CHECK(!now.on);
    NitroPort_LineRegs.regs[0][50][0x4A] = 0x3F;
    /* an OBJ window on a line: the same */
    NitroPort_LineRegs.regs[0][60][1] |= 0x80;
    NitroPort_Render2DSplit(0, under1, &split1);
    CHECK(!split1.gpuSpansOn);
    NitroPort_LineRegs.regs[0][60][1] &= 0x7F;
    /* every line scrolled the same (a wipe, not slices): the same */
    for (y = 0; y < 192; y++) {
        NitroPort_LineRegs.regs[0][y][0x10] = 5;
        NitroPort_LineRegs.regs[0][y][0x11] = 0;
    }
    NitroPort_Render2DSplit(0, under1, &split1);
    CHECK(!split1.gpuSpansOn);
    NitroPort_Render2DLineSpansNow(1, &now);
    CHECK(now.on && !now.slices && now.scroll[0] == 5 && now.scroll[2] == 5);   /* (its lines known all the same) */
    /* no H-blank effect: none */
    NitroPort_LineRegs.active = 0;
    NitroPort_Render2DSplit(0, under1, &split1);
    CHECK(!split1.gpuSpansOn);
    NitroPort_Render2DLineSpansNow(1, &now);
    CHECK(!now.on && !now.slices);

    /* halfway from the effect's first frame (nothing moved, all shown:
     * known, not slices) to its first step out: the first two lines 5.5
     * right, as much hidden on the left; the next two 5 left, as much on
     * the right */
    SetSliceLines(0, 2);
    NitroPort_Render2DLineSpansNow(1, &before);
    CHECK(before.on && !before.slices && before.lo[0] == 0 && before.hi[0] == 256 && before.hi[2] == 256);
    NitroPort_Render2DSplit(0, under1, &split1);
    CHECK(!split1.gpuSpansOn);
    SetSliceLines(-FX32_CONST(10.3), 2);
    NitroPort_Render2DLineSpansNow(1, &after);
    NitroPort_LineSpansHalfway(&before, &after, scroll, lo, hi);
    CHECK(scroll[0] == -5.5f && lo[0] == 5.5f && hi[0] == 256.0f);
    CHECK(scroll[2] == 5.0f && lo[2] == 0.0f && hi[2] == 251.0f);

    /* halfway: the slices from 3 pixels one way to 29 the other (as they
     * start going apart): the first two lines from 3 right (4 hidden on the
     * left) to 29 left (30 on the right): 13 left, none hidden on the left,
     * 13 on the right; the next two from 3 left to 30 right (30 hidden on
     * the left): 13.5 right, 13.5 hidden on the left, none on the right */
    SetSliceLines(-FX32_CONST(3), 2);
    NitroPort_Render2DLineSpansNow(1, &before);
    SetSliceLines(FX32_CONST(29.2), 2);
    NitroPort_Render2DLineSpansNow(1, &after);
    CHECK(before.on && after.on);
    CHECK(before.lo[0] == 4 && before.hi[0] == 256 && after.lo[0] == 0 && after.hi[0] == 226);
    CHECK(before.lo[2] == 0 && before.hi[2] == 252 && after.lo[2] == 30 && after.hi[2] == 256);
    NitroPort_LineSpansHalfway(&before, &after, scroll, lo, hi);
    CHECK(scroll[0] == 13.0f && lo[0] == 0.0f && hi[0] == 243.0f);
    CHECK(scroll[2] == -13.5f && lo[2] == 13.5f && hi[2] == 256.0f);
    /* going on the same way: each edge halfway (the DS's column more
     * hidden than the 3D moved, both frames: kept) */
    SetSliceLines(FX32_CONST(65.7), 2);
    NitroPort_Render2DLineSpansNow(1, &before);
    SetSliceLines(FX32_CONST(106.5), 2);
    NitroPort_Render2DLineSpansNow(1, &after);
    NitroPort_LineSpansHalfway(&before, &after, scroll, lo, hi);
    CHECK(scroll[0] == 85.5f && lo[0] == 0.0f && hi[0] == 169.5f);   /* (190 and 149 shown) */
    CHECK(scroll[2] == -86.5f && lo[2] == 86.5f && hi[2] == 256.0f); /* (from -66 and -107; 66 and 107 hidden) */
    /* the same frame twice: as it is; without the frame before: after's */
    NitroPort_LineSpansHalfway(&after, &after, scroll, lo, hi);
    CHECK(scroll[0] == 106.0f && lo[0] == 0.0f && hi[0] == 149.0f && scroll[2] == -107.0f && lo[2] == 107.0f);
    NitroPort_LineSpansHalfway(NULL, &after, scroll, lo, hi);
    CHECK(scroll[0] == 106.0f && hi[0] == 149.0f);
    before.on = 0;
    NitroPort_LineSpansHalfway(&before, &after, scroll, lo, hi);
    CHECK(scroll[0] == 106.0f && hi[0] == 149.0f);
    /* a line moved more than 128 pixels: after's */
    NitroPort_Render2DLineSpansNow(1, &before);
    before.scroll[0] = 512 - 40;
    NitroPort_LineSpansHalfway(&before, &after, scroll, lo, hi);
    CHECK(scroll[0] == 106.0f && lo[0] == 0.0f && hi[0] == 149.0f);
    CHECK(scroll[2] == -107.0f && lo[2] == 107.0f);   /* (the next line: the same frame) */
    /* a part shrunk away to nothing: towards the side it touched */
    before.scroll[0] = 200;
    before.lo[0] = 0;
    before.hi[0] = 50;
    after.scroll[0] = 250;
    after.lo[0] = after.hi[0] = 0;
    NitroPort_LineSpansHalfway(&before, &after, scroll, lo, hi);
    CHECK(scroll[0] == 225.0f && lo[0] == 0.0f && hi[0] == 25.0f);
    NitroPort_LineRegs.active = 0;
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
    GX_SetVisiblePlane(0);
}

/* A battle's start stretched (NitroRender2DSplit.stretch): the weather BG
 * the compositor draws (gpuBgs: Eterna Forest's patches of light) stays
 * left out even when ScreenSlice's windows and H-blank are on — else it
 * lands in the 256-wide picture and grows with the stretch. And a Flash
 * circle's interior window chords / settled BG2 hole are drawn 4/5 as wide
 * round the middle (as the sprites), so stretched 1.5625× they keep the
 * field's size; a wipe to the DS's right edge (hi 255) or from the left
 * is left alone so it still reaches the sides. */
static void test_stretch_weather_and_flash(void)
{
    static u8 tiles[2 * 32];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, GREEN, BLUE };
    static uint32_t rgba[256 * 192];
    static u16 under[256 * 192], over[256 * 192], over0[256 * 192];
    static u8 overAlpha[256 * 192];
    NitroRender2DSplit split;
    int i, x, y, first, last, same;

    Reset();
    MakeTile4(tiles + 32, 1);
    memset(map, 0, sizeof(map));
    map[0] = 1;
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    G2_SetBG2ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                         GX_BG_CHARBASE_0x04000);
    GX_LoadBG2Char(tiles, 0, sizeof(tiles));
    GX_LoadBG2Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    G2_SetBG0Priority(2);
    G2_SetBG2Priority(1);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG2);
    G2_SetBlendAlpha(GX_BLEND_PLANEMASK_BG2, GX_BLEND_PLANEMASK_BG0, 6, 10);
    G2_SetBG2Offset(5, 7);
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);

    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.stretch = 1;
    split.gpuBgs = 1 << 2;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuBgLeftOut == 1 << 2);
    CHECK(split.gpuBgHofs == 5 && split.gpuBgVofs == 7);

    /* ScreenSlice's windows and H-blank (the grass's battle start): still
     * left out — without the fix, GpuBgOf refused lines/windows and the
     * weather went into the stretched picture. The scroll stays the one
     * from before the slices rewrote every BG's offset. */
    SetSliceLines(-FX32_CONST(10.3), 2);
    G2_SetBG2Offset(11, 0);   /* (as ScreenSlice's V-blank: every BG scrolled) */
    split.gpuSpans = 1;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.gpuBgLeftOut == 1 << 2);
    CHECK(split.gpuBgHofs == 5 && split.gpuBgVofs == 7);
    for (i = 0, x = 0; i < 256 * 192; i++) {
        x |= over[i] & 0x8000;
    }
    CHECK(x == 0);
    NitroPort_LineRegs.active = 0;
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
    G2_SetBG2Offset(0, 0);

    /* Flash's circle opening: window 1 an interior chord (not from the left
     * edge). Outside dark (BG2), inside the 3D. Stretched, 4/5 as wide
     * round 128. */
    Reset();
    MakeTile4(tiles + 32, 1);
    memset(map, 0, sizeof(map));
    for (i = 0; i < 32 * 32; i++) {
        map[i] = 1;   /* dark red everywhere */
    }
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    G2_SetBG2ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                         GX_BG_CHARBASE_0x04000);
    GX_LoadBG2Char(tiles, 0, sizeof(tiles));
    GX_LoadBG2Scr(map, 0, sizeof(map));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    G2_SetBG0Priority(1);
    G2_SetBG2Priority(0);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG2);
    G2_SetWnd1InsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG1 | GX_WND_PLANEMASK_BG3 | GX_WND_PLANEMASK_OBJ,
                          TRUE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG2, FALSE);
    G2_SetWnd1Position(48, 0, 208, 192);   /* (half-width 80 round 128) */
    GX_SetVisibleWnd(GX_WNDMASK_W1);
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);

    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.stretch = 0;
    NitroPort_Render2DSplit(0, under, &split);
    first = last = -1;
    for (x = 0; x < 256; x++) {
        if (!(over[96 * 256 + x] & 0x8000)) {
            if (first < 0) {
                first = x;
            }
            last = x;
        }
    }
    CHECK(first == 48 && last == 207);

    split.stretch = 1;
    NitroPort_Render2DSplit(0, under, &split);
    first = last = -1;
    for (x = 0; x < 256; x++) {
        if (!(over[96 * 256 + x] & 0x8000)) {
            if (first < 0) {
                first = x;
            }
            last = x;
        }
    }
    /* 128 + (48-128)*4/5 = 64; 128 + (208-128)*4/5 = 192 */
    CHECK(first == 64 && last == 191);

    /* a slice window from the left edge: not squeezed (reaches the side) */
    G2_SetWnd1Position(0, 0, 200, 192);
    NitroPort_Render2DSplit(0, under, &split);
    first = last = -1;
    for (x = 0; x < 256; x++) {
        if (!(over[96 * 256 + x] & 0x8000)) {
            if (first < 0) {
                first = x;
            }
            last = x;
        }
    }
    CHECK(first == 0 && last == 199);

    /* a wipe to the DS's right edge (hi 255: the trainer-battle split):
     * not squeezed — stretched and unstretched match (else a backdrop
     * strip on the right). */
    G2_SetWnd1Position(40, 0, 255, 192);
    split.stretch = 0;
    NitroPort_Render2DSplit(0, under, &split);
    memcpy(over0, over, sizeof(over0));
    split.stretch = 1;
    NitroPort_Render2DSplit(0, under, &split);
    for (i = 0, same = 1; i < 256 * 192; i++) {
        same &= over[i] == over0[i];
    }
    CHECK(same);

    GX_SetVisibleWnd(GX_WNDMASK_NONE);

    /* Flash settled: window off, the circle is a hole in BG2. Stretched,
     * the hole is 4/5 as wide round 128 (edge colour fills the sides) —
     * only while dark Flash is on, and only for BG2. */
    NitroPort_SetDarkFlash(1);
    for (y = 0; y < 32; y++) {
        for (x = 0; x < 32; x++) {
            map[y * 32 + x] = (x >= 6 && x < 26) ? 0 : 1;   /* clear x 48-207 */
        }
    }
    GX_LoadBG2Scr(map, 0, sizeof(map));
    split.stretch = 0;
    NitroPort_Render2DSplit(0, under, &split);
    first = last = -1;
    for (x = 0; x < 256; x++) {
        if (!(over[96 * 256 + x] & 0x8000)) {
            if (first < 0) {
                first = x;
            }
            last = x;
        }
    }
    CHECK(first == 48 && last == 207);

    split.stretch = 1;
    NitroPort_Render2DSplit(0, under, &split);
    first = last = -1;
    for (x = 0; x < 256; x++) {
        if (!(over[96 * 256 + x] & 0x8000)) {
            if (first < 0) {
                first = x;
            }
            last = x;
        }
    }
    CHECK(first == 64 && last == 191);

    /* Wild cave starts end with FADE_TYPE_CIRCLE_OUT: window 0 on over the
     * settled hole (inside the circle: the field, BG2 included). Still
     * squeezed (dark Flash, BG2). */
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG1 | GX_WND_PLANEMASK_BG2 |
                              GX_WND_PLANEMASK_BG3 | GX_WND_PLANEMASK_OBJ,
                          TRUE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_NONE, FALSE);
    NitroPort_SetWindowCircle(0, 0, 128, 96, 200);   /* covers row 96 whole */
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    NitroPort_Render2DSplit(0, under, &split);
    first = last = -1;
    for (x = 0; x < 256; x++) {
        if (!(over[96 * 256 + x] & 0x8000)) {
            if (first < 0) {
                first = x;
            }
            last = x;
        }
    }
    CHECK(first == 64 && last == 191);
    NitroPort_SetWindowCircle(0, 0, 0, 0, -1);
    GX_SetVisibleWnd(GX_WNDMASK_NONE);
    NitroPort_SetDarkFlash(0);

    /* Plain BG1 and BG3 under stretch with windows off: unchanged (the
     * 4/5 path is BG2 + dark Flash only). Grass battle starts have windows
     * off for their opening frames; trainer water/cave wipes use BG3. */
    {
        static u8 tiles13[3 * 32];
        static u16 map1[32 * 32], map3[32 * 32];

        Reset();
        MakeTile4(tiles13 + 32, 1);
        MakeTile4(tiles13 + 64, 2);
        memset(map1, 0, sizeof(map1));
        memset(map3, 0, sizeof(map3));
        for (x = 0; x < 32; x++) {
            map1[12 * 32 + x] = (x & 1) ? 1 : 0;   /* stripe on row 96 */
            map3[0] = 1;
            map3[1] = 1;   /* opaque run at x 0..15 */
        }
        GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
        G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                         GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
        G2_SetBG3ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x1000,
                             GX_BG_CHARBASE_0x04000);
        GX_LoadBG1Char(tiles13, 0, sizeof(tiles13));
        GX_LoadBG3Char(tiles13, 0, sizeof(tiles13));
        GX_LoadBG1Scr(map1, 0, sizeof(map1));
        GX_LoadBG3Scr(map3, 0, sizeof(map3));
        GX_LoadBGPltt(pltt, 0, sizeof(pltt));
        G2_SetBG0Priority(3);
        G2_SetBG1Priority(1);
        G2_SetBG3Priority(0);
        GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1 | GX_PLANEMASK_BG3);
        for (i = 0; i < 256 * 192; i++) {
            rgba[i] = 0x404040FFu;
        }
        NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
        memset(&split, 0, sizeof(split));
        split.over = over;
        split.overAlpha = overAlpha;
        split.stretch = 0;
        NitroPort_Render2DSplit(0, under, &split);
        memcpy(over0, over, sizeof(over0));
        split.stretch = 1;
        NitroPort_Render2DSplit(0, under, &split);
        for (i = 0, same = 1; i < 256 * 192; i++) {
            same &= over[i] == over0[i];
        }
        CHECK(same);
    }

    /* A cave's closing circle (NitroPort_SetWindowCircle): under stretch its
     * outline matches the unstretched one (no step where CircleRange used
     * to squeeze interior chords but leave edge ones alone). */
    {
        int r, rowA, rowB, lo[2], hi[2], loS[2], hiS[2];

        Reset();
        MakeTile4(tiles + 32, 1);
        memset(map, 0, sizeof(map));
        for (i = 0; i < 32 * 32; i++) {
            map[i] = 1;
        }
        GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
        G2_SetBG2ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                             GX_BG_CHARBASE_0x04000);
        GX_LoadBG2Char(tiles, 0, sizeof(tiles));
        GX_LoadBG2Scr(map, 0, sizeof(map));
        GX_LoadBGPltt(pltt, 0, sizeof(pltt));
        G2_SetBG0Priority(1);
        G2_SetBG2Priority(0);
        GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG2);
        G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG1 | GX_WND_PLANEMASK_BG3 | GX_WND_PLANEMASK_OBJ,
                              TRUE);
        G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG2, FALSE);
        GX_SetVisibleWnd(GX_WNDMASK_W0);
        for (i = 0; i < 256 * 192; i++) {
            rgba[i] = 0x404040FFu;
        }
        NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);
        memset(&split, 0, sizeof(split));
        split.over = over;
        split.overAlpha = overAlpha;

        for (r = 0; r < 2; r++) {
            int radius = r == 0 ? 149 : 140;

            rowA = r == 0 ? 0 : 36;
            rowB = r == 0 ? 24 : 42;
            NitroPort_SetWindowCircle(0, 0, 128, 96, radius);
            split.stretch = 0;
            NitroPort_Render2DSplit(0, under, &split);
            lo[0] = hi[0] = lo[1] = hi[1] = -1;
            for (x = 0; x < 256; x++) {
                if (!(over[rowA * 256 + x] & 0x8000)) {
                    if (lo[0] < 0) {
                        lo[0] = x;
                    }
                    hi[0] = x;
                }
                if (!(over[rowB * 256 + x] & 0x8000)) {
                    if (lo[1] < 0) {
                        lo[1] = x;
                    }
                    hi[1] = x;
                }
            }
            split.stretch = 1;
            NitroPort_Render2DSplit(0, under, &split);
            loS[0] = hiS[0] = loS[1] = hiS[1] = -1;
            for (x = 0; x < 256; x++) {
                if (!(over[rowA * 256 + x] & 0x8000)) {
                    if (loS[0] < 0) {
                        loS[0] = x;
                    }
                    hiS[0] = x;
                }
                if (!(over[rowB * 256 + x] & 0x8000)) {
                    if (loS[1] < 0) {
                        loS[1] = x;
                    }
                    hiS[1] = x;
                }
            }
            CHECK(loS[0] == lo[0] && hiS[0] == hi[0]);
            CHECK(loS[1] == lo[1] && hiS[1] == hi[1]);
            /* And the outline is monotonic toward the centre: the nearer
             * row's hole is at least as wide. */
            CHECK(lo[1] <= lo[0] && hi[1] >= hi[0]);
        }
        NitroPort_SetWindowCircle(0, 0, 0, 0, -1);
    }
}

static void test_tall_field(void)
{
    enum { TW = 400, TH = 240, TOP = 24, OX = 72 };
    static u8 tiles[3 * 32], objTile[32];
    static u16 map1[32 * 32], map2[32 * 32], pltt[16] = { GREY, RED, GREEN, BLUE };
    static u16 objPltt[16] = { 0, BLUE };
    static GXOamAttr oam[128];
    static uint32_t rgba[256 * 192];
    static u16 under[TW * TH], over[TW * TH];
    static u8 overAlpha[TW * TH];
    NitroRender2DSplit split;
    int i;

#define TALL_PX(buf, x, y) ((buf)[(y) * TW + (x)] & 0x7FFF)
    Reset();
    for (i = 0; i < 32; i++) {
        tiles[32 + i] = 0x11;   /* tile 1: red */
        tiles[64 + i] = 0x22;   /* tile 2: green */
        objTile[i] = 0x11;      /* blue */
    }
    memset(map1, 0, sizeof(map1));
    map1[0] = 1;                 /* the DS's line 0: red at x 0-7 */
    map1[32 * 31] = 2;           /* map row 31 (above the DS's line 0): leftover green */
    memset(map2, 0, sizeof(map2));
    for (i = 0; i < 32; i++) {
        map2[32 * 23 + i] = 2;   /* BG2's last DS line's row: green across */
    }
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    G2_SetBG2ControlText(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x1000,
                         GX_BG_CHARBASE_0x04000);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBG1Scr(map1, 0, sizeof(map1));
    GX_LoadBG2Scr(map2, 0, sizeof(map2));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    G2_SetBG0Priority(3);
    G2_SetBG1Priority(0);
    G2_SetBG2Priority(1);
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    GX_LoadOBJ(objTile, 0, sizeof(objTile));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));   /* all hidden */
    /* an OBJ 6 lines above the DS's screen (y 250), at x 100 */
    G2_SetOBJAttr(&oam[0], 100, 250, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_8x8,
                  GX_OAM_COLORMODE_16, 0, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_BG1 | GX_PLANEMASK_BG2 | GX_PLANEMASK_OBJ);
    for (i = 0; i < 256 * 192; i++) {
        rgba[i] = 0x404040FFu;
    }
    NitroPort_Gx3dPublishRGBA8(rgba, 256 * 192);

    memset(&split, 0, sizeof(split));
    split.over = over;
    split.overAlpha = overAlpha;
    split.width = TW;
    split.origin = OX;
    split.height = TH;
    split.top = TOP;
    split.clip[0] = split.clip[1] = split.clip[2] = split.clip[3] = 1;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(split.has3d);
    /* BG1 (in front of the 3D): its line 0 at the picture's line 24 */
    CHECK(TALL_PX(over, OX, TOP) == RED && (over[TOP * TW + OX] & 0x8000));
    CHECK(TALL_PX(over, OX + 7, TOP + 7) == RED);
    /* its map row 31 (the DS's line -8..-1) not shown: nothing in front there */
    CHECK(!(over[(TOP - 4) * TW + OX] & 0x8000));
    /* the OBJ at the DS's line -6 (the picture's 18), x 100 (172) */
    CHECK(TALL_PX(over, OX + 100, TOP - 6) == BLUE && (over[(TOP - 6) * TW + OX + 100] & 0x8000));
    CHECK(TALL_PX(over, OX + 100, TOP + 1) == BLUE);
    CHECK(!(over[(TOP - 7) * TW + OX + 100] & 0x8000));
    /* BG2 (in front of the 3D): its last DS line green across, so on below
     * it to the picture's bottom (the DS's line 191: the picture's 215) */
    CHECK(TALL_PX(over, OX + 50, TOP + 191) == GREEN);
    CHECK(TALL_PX(over, OX + 50, TH - 1) == GREEN && (over[(TH - 1) * TW + OX + 50] & 0x8000));
    /* and its first line clear: nothing above it */
    CHECK(!(over[2 * TW + OX + 50] & 0x8000));
    /* the 3D on every line: nothing in front of it at the picture's top
     * left, the 3D under it there (under: nothing drawn, the backdrop) */
    CHECK(!(over[0] & 0x8000));

    /* a 32-tall OBJ below the DS's screen (y 210, its last 8 lines drawn):
     * its lines past 256 don't come round to the picture's top (the DS
     * would, its screen not that tall) */
    {
        static u8 tile12[13 * 32];

        memset(tile12, 0, sizeof(tile12));
        memset(tile12 + 12 * 32, 0x11, 32);   /* tile 12: the 32x32's bottom-left */
        GX_LoadOBJ(tile12, 0, sizeof(tile12));
        G2_SetOBJAttr(&oam[1], 200, 210, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_32x32,
                      GX_OAM_COLORMODE_16, 0, 0, 0);
        DC_FlushRange(oam, sizeof(oam));
        GX_LoadOAM(oam, 0, sizeof(oam));
        NitroPort_Render2DSplit(0, under, &split);
        for (i = 0; i < 12; i++) {
            CHECK(!(over[i * TW + OX + 200] & 0x8000));
        }
        GX_LoadOBJ(objTile, 0, sizeof(objTile));
    }

    /* an empty window (the HM cut-in's to begin with: x 0-1, lines
     * 192-192, nothing but BG3 inside) stays empty below the DS's lines:
     * BG2's green goes on there at the DS's x 0 (it was a black block
     * there and on to the picture's left edge) */
    GX_SetVisibleWnd(GX_WNDMASK_W0);
    G2_SetWnd0Position(0, 192, 1, 192);
    G2_SetWnd0InsidePlane(GX_WND_PLANEMASK_BG3, FALSE);
    G2_SetWndOutsidePlane(GX_WND_PLANEMASK_BG0 | GX_WND_PLANEMASK_BG1 | GX_WND_PLANEMASK_BG2, FALSE);
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(TALL_PX(over, OX, TH - 4) == GREEN && (over[(TH - 4) * TW + OX] & 0x8000));
    CHECK(TALL_PX(over, OX + 50, TH - 1) == GREEN);
    GX_SetVisibleWnd(GX_WNDMASK_NONE);

    /* unclipped, BG1's map goes on above: its row 31 at the picture's 16-23 */
    split.clip[1] = 0;
    NitroPort_Render2DSplit(0, under, &split);
    CHECK(TALL_PX(over, OX, TOP - 4) == GREEN && (over[(TOP - 4) * TW + OX] & 0x8000));
#undef TALL_PX
}

static void SolidTile4(u8 *tile, int index)
{
    memset(tile, index | (index << 4), 32);
}

/* The game's framed windows on the wider canvas (NitroPort_WindowFramed):
 * a menu by the DS's right edge goes to the screen's right edge, its
 * sprites with it; one by the left edge to the left edge; one in the
 * middle stays; a text box across the DS's screen has its frame widened
 * to the screen's edges, the inside where the DS has it. And on the UI's
 * screens, a panel reaching the DS's edge has the background's stripes
 * carried on beside it. */
static void test_wide_framed_windows(void)
{
    static u16 wide[320 * 240], over[320 * 240];
    static u8 overAlpha[320 * 240];
    static u8 tiles[8 * 32], objTile[32];
    static u16 map[32 * 32];
    static u16 pltt[16] = { GREY, RED, BLUE, WHITE, GREEN };
    static u16 objPltt[16] = { 0, BLUE };
    static GXOamAttr oam[128];
    static struct { void *config; u8 layer, left, top, width, height; } menu = { NULL, 1, 26, 3, 4, 3 },
        leftMenu = { NULL, 1, 1, 10, 4, 2 }, middle = { NULL, 1, 12, 10, 6, 2 },
        box = { NULL, 1, 2, 19, 27, 4 };
    NitroRender2DSplit split;
    int i, x, y;

    Reset();
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));
    split.anchorWindows = 1;
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_WideForcePictures(0);
    SolidTile4(tiles + 1 * 32, 1);   /* red */
    SolidTile4(tiles + 2 * 32, 2);   /* blue */
    SolidTile4(tiles + 3 * 32, 3);   /* white */
    SolidTile4(tiles + 4 * 32, 4);   /* green */
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                     GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    /* the menu with its frame: tiles 25-30, rows 2-6, red */
    memset(map, 0, sizeof(map));
    for (y = 2; y <= 6; y++) {
        for (x = 25; x <= 30; x++) {
            map[y * 32 + x] = 1;
        }
    }
    GX_LoadBG1Scr(map, 0, sizeof(map));
    /* a sprite over it (DS 208, 24) and one elsewhere (100, 24) */
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    SolidTile4(objTile, 1);
    GX_LoadOBJ(objTile, 0, sizeof(objTile));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));
    G2_SetOBJAttr(&oam[0], 208, 24, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_8x8,
                  GX_OAM_COLORMODE_16, 0, 0, 0);
    G2_SetOBJAttr(&oam[1], 100, 24, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_8x8,
                  GX_OAM_COLORMODE_16, 0, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1 | GX_PLANEMASK_OBJ);
    NitroPort_WindowAdded(&menu, 1, 26, 3, 4, 3);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 240] == RED);           /* no frame told: where the DS has it */
    NitroPort_WindowFramed(&menu, 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 264] == RED);           /* DS x 200-247 at the screen's right: 264-311 */
    CHECK(wide[20 * 320 + 311] == RED);
    CHECK(wide[20 * 320 + 240] == GREY);          /* where it was: the backdrop */
    CHECK(wide[20 * 320 + 315] == GREY);          /* (as far from the edge as from the DS's) */
    CHECK(wide[60 * 320 + 270] == GREY);          /* below it: nothing moved */
    CHECK(wide[26 * 320 + 274] == BLUE);          /* its sprite with it: 208 + 32 + 32 */
    CHECK(wide[26 * 320 + 242] == GREY);          /* (not where it was) */
    CHECK(wide[26 * 320 + 134] == BLUE);          /* the other sprite where it was: 100 + 32 */
    /* The field at the DS's pixel size on the lower screen (the
     * Underground): a taller picture, the DS's 24 lines down, its BGs
     * scrolled up by as much. The sprites go with the menu there too
     * (2026-11-01: the window was taken 488 lines above them, and they
     * stayed where the DS has them). */
    split.top = 24;
    split.height = 240;
    NitroPort_Render2DSplit(0, wide, &split);
    /* (a window in the DS's upper half goes to the picture's top: 24 up) */
    CHECK(wide[20 * 320 + 264] == RED);           /* the menu at the right edge */
    CHECK(wide[20 * 320 + 240] == GREY);
    CHECK(wide[26 * 320 + 274] == BLUE);          /* its sprite with it, both ways */
    CHECK(wide[26 * 320 + 242] == GREY);
    CHECK(wide[(24 + 26) * 320 + 274] == RED);    /* (the menu there, not its sprite) */
    CHECK(wide[(24 + 26) * 320 + 134] == BLUE);   /* the other where it was */
    split.top = 0;
    split.height = 0;
    /* Drawn from the display state taken (the 3DS's drawing threads):
     * the windows as they were then too. The game takes the menu's frame
     * off before its tiles leave the VRAM (at its next V-blank): the menu
     * stays where it was until the state is taken again. */
    NitroPort_Render2DTakeState(0);
    NitroPort_WindowFramed(&menu, 0);
    split.snapshot = 1;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 264] == RED && wide[20 * 320 + 240] == GREY);
    CHECK(wide[26 * 320 + 274] == BLUE);
    NitroPort_Render2DTakeState(0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 240] == RED && wide[20 * 320 + 300] == GREY);
    split.snapshot = 0;
    NitroPort_Render2DSplit(0, wide, &split);     /* the frame taken off: back */
    CHECK(wide[20 * 320 + 240] == RED);
    CHECK(wide[26 * 320 + 242] == BLUE);
    NitroPort_WindowRemoved(&menu);

    /* A menu opened after the state was taken: the game copies its map to
     * the VRAM at once, in its next frame's work. Drawn from the state
     * taken, the maps are the ones taken with it (nothing there yet), not
     * the menu where the DS has it with nothing saying where it goes
     * (2026-11-01: a YES/NO box showed a frame there, its frame black);
     * taken again, there it is, at the screen's edge. */
    memset(map, 0, sizeof(map));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    NitroPort_Render2DTakeState(0);
    split.snapshot = 1;
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 240] == GREY && wide[20 * 320 + 264] == GREY);
    for (y = 2; y <= 6; y++) {
        for (x = 25; x <= 30; x++) {
            map[y * 32 + x] = 1;
        }
    }
    GX_LoadBG1Scr(map, 0, sizeof(map));
    NitroPort_WindowAdded(&menu, 1, 26, 3, 4, 3);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 240] == GREY && wide[20 * 320 + 264] == GREY);
    NitroPort_WindowFramed(&menu, 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 240] == GREY && wide[20 * 320 + 264] == GREY);
    NitroPort_Render2DTakeState(0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 264] == RED && wide[20 * 320 + 240] == GREY);
    /* (a map changed alone is a new picture: drawn again once taken,
     * however it was drawn meanwhile) */
    (void)NitroPort_Render2DSplitIfChanged(0, wide, &split);
    (void)NitroPort_Render2DSplitIfChanged(0, wide, &split);   /* (its VRAM noted) */
    CHECK(!NitroPort_Render2DSplitIfChanged(0, wide, &split));
    map[4 * 32 + 27] = 2;
    GX_LoadBG1Scr(map, 0, sizeof(map));
    (void)NitroPort_Render2DSplitIfChanged(0, wide, &split);
    CHECK(wide[36 * 320 + 284] == RED);   /* (DS x 216: tile 27, row 4) */
    NitroPort_Render2DTakeState(0);
    CHECK(NitroPort_Render2DSplitIfChanged(0, wide, &split));
    CHECK(wide[36 * 320 + 284] == BLUE);
    /* A page drawn whole again in the next frame's work, its tiles and map
     * both (the options page: alike tiles shared, a tile's number another
     * picture each time): here tiles 1 and 2 swapped, and the map with
     * them. Drawn from the state taken, the tiles are the ones taken with
     * it (2026-11-01: the new tiles through the old map, mixed up). */
    SolidTile4(tiles + 1 * 32, 2);
    SolidTile4(tiles + 2 * 32, 1);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 264] == RED && wide[36 * 320 + 284] == BLUE);
    for (i = 0; i < 32 * 32; i++) {
        map[i] = (u16)(map[i] == 1 ? 2 : map[i] == 2 ? 1 : map[i]);
    }
    GX_LoadBG1Scr(map, 0, sizeof(map));
    NitroPort_Render2DTakeState(0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[20 * 320 + 264] == RED && wide[36 * 320 + 284] == BLUE);
    /* (tiles changed alone: a new picture once taken) */
    (void)NitroPort_Render2DSplitIfChanged(0, wide, &split);
    (void)NitroPort_Render2DSplitIfChanged(0, wide, &split);
    CHECK(!NitroPort_Render2DSplitIfChanged(0, wide, &split));
    SolidTile4(tiles + 1 * 32, 3);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    (void)NitroPort_Render2DSplitIfChanged(0, wide, &split);
    CHECK(wide[36 * 320 + 284] == BLUE);
    NitroPort_Render2DTakeState(0);
    CHECK(NitroPort_Render2DSplitIfChanged(0, wide, &split));
    CHECK(wide[36 * 320 + 284] == WHITE && wide[20 * 320 + 264] == RED);
    SolidTile4(tiles + 1 * 32, 1);
    SolidTile4(tiles + 2 * 32, 2);
    GX_LoadBG1Char(tiles, 0, sizeof(tiles));
    split.snapshot = 0;
    NitroPort_WindowRemoved(&menu);
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);

    /* By the left edge (tiles 0-5 with its frame): to the screen's left
     * edge, as far from it as from the DS's. In the middle: stays. */
    memset(map, 0, sizeof(map));
    for (y = 9; y <= 12; y++) {
        for (x = 0; x <= 5; x++) {
            map[y * 32 + x] = 1;
        }
    }
    for (y = 9; y <= 12; y++) {
        for (x = 11; x <= 18; x++) {
            map[y * 32 + x] = 4;
        }
    }
    GX_LoadBG1Scr(map, 0, sizeof(map));
    NitroPort_WindowAdded(&leftMenu, 1, 1, 10, 4, 2);
    NitroPort_WindowFramed(&leftMenu, 1);
    NitroPort_WindowAdded(&middle, 1, 12, 10, 6, 2);
    NitroPort_WindowFramed(&middle, 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[80 * 320 + 0] == RED);             /* DS x 0-47 at 0-47 */
    CHECK(wide[80 * 320 + 47] == RED);
    CHECK(wide[80 * 320 + 60] == GREY);           /* where it was (32-79), past it */
    CHECK(wide[80 * 320 + 32 + 88] == GREEN);     /* the middle one where the DS has it */
    CHECK(wide[80 * 320 + 32 + 151] == GREEN);
    NitroPort_WindowRemoved(&leftMenu);
    NitroPort_WindowRemoved(&middle);

    /* A text box (tiles 2-28, rows 19-22; its frame: 2 tiles left, 3
     * right, a row above and below): the frame's left part (blue, white)
     * at the screen's left, its right part (white, blue, blue) at the
     * right, the inside (white, a red mark at its start) a pixel inside
     * the frame's left part (the room on the text's right, 2026-10-16),
     * and between, the frame's inner columns (white) drawn on. */
    memset(map, 0, sizeof(map));
    for (y = 18; y <= 23; y++) {
        for (x = 0; x < 32; x++) {
            map[y * 32 + x] = (x == 0 || x >= 30) ? 2 : (x == 2 && y == 20) ? 1 : 3;
        }
    }
    GX_LoadBG1Scr(map, 0, sizeof(map));
    NitroPort_WindowAdded(&box, 1, 2, 19, 27, 4);
    NitroPort_WindowFramed(&box, 2);
    NitroPort_Render2DSplit(0, wide, &split);
    y = 164;
    CHECK(wide[y * 320 + 3] == BLUE);             /* the frame's outer tile at the edge */
    CHECK(wide[y * 320 + 12] == WHITE);
    CHECK(wide[y * 320 + 16] == WHITE);           /* drawn on */
    CHECK(wide[y * 320 + 17] == RED);             /* the inside: DS x 16 at 17 */
    CHECK(wide[y * 320 + 24] == RED);
    CHECK(wide[y * 320 + 30] == WHITE);           /* (the inside, white) */
    CHECK(wide[y * 320 + 50] == WHITE);           /* where it was: DS x 16 at 48 (changed: was red, 2026-10-16) */
    CHECK(wide[y * 320 + 280] == WHITE);          /* drawn on */
    CHECK(wide[y * 320 + 299] == WHITE);          /* the right part: DS 232-255 at 296-319 */
    CHECK(wide[y * 320 + 310] == BLUE);
    CHECK(wide[y * 320 + 319] == BLUE);
    CHECK(wide[140 * 320 + 3] == GREY);           /* above the box: nothing */
    /* A frame whose right part starts with its own drawing (red, as the
     * frames with a coloured right end have it): between, the inside's
     * last column drawn on, white, not the red. */
    for (y = 18; y <= 23; y++) {
        map[y * 32 + 29] = 1;
    }
    GX_LoadBG1Scr(map, 0, sizeof(map));
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[164 * 320 + 280] == WHITE);        /* drawn on: the inside's */
    CHECK(wide[164 * 320 + 295] == WHITE);
    CHECK(wide[164 * 320 + 299] == RED);          /* the right part's first tile: DS 232-239 at 296-303 */
    /* A line of text reaching the inside's last column (a letter's red
     * column there, its lines 160-167; and on line 163 the rest of the
     * inside's last 24 columns red too, as a row of letters' shadows):
     * drawn on is the inside's white, as the lines with nothing on them
     * have it, not the letter (Camper Jacob's "before", 2026-11-06). */
    {
        static u8 letter[32], row[32];

        for (i = 0; i < 32; i++) {
            letter[i] = (u8)((i % 4) == 3 ? 0x13 : 0x33);   /* white, column 7 red */
            row[i] = (u8)((i / 4) == 3 ? 0x11 : (i % 4) == 3 ? 0x13 : 0x33);   /* and all of row 3 */
        }
        memcpy(tiles + 7 * 32, letter, 32);
        memcpy(tiles + 6 * 32, row, 32);
        GX_LoadBG1Char(tiles, 0, sizeof(tiles));
        map[20 * 32 + 28] = 7;
        map[20 * 32 + 27] = 6;
        map[20 * 32 + 26] = 6;
        map[20 * 32 + 25] = 6;
        for (y = 18; y <= 23; y++) {
            map[y * 32 + 29] = 3;
        }
        GX_LoadBG1Scr(map, 0, sizeof(map));
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[164 * 320 + 280] == WHITE);    /* drawn on: white, not the letter's red */
        CHECK(wide[163 * 320 + 280] == WHITE);    /* (its line red all along the last 24 too) */
        CHECK(wide[156 * 320 + 280] == WHITE);    /* a line with nothing on it: as before */
        map[20 * 32 + 25] = map[20 * 32 + 26] = map[20 * 32 + 27] = map[20 * 32 + 28] = 3;
        GX_LoadBG1Scr(map, 0, sizeof(map));
    }
    NitroPort_WindowRemoved(&box);

    /* The UI's band beside a panel: a background of stripes (lines red,
     * blue in turn) with a panel reaching the DS's left edge on lines
     * 40-79 (its first 4 pixels green, then white: not plain). Beside the
     * panel's lines the stripes go on. */
    {
        static u8 stripe[32], panel[32];

        for (i = 0; i < 32; i++) {
            stripe[i] = (u8)(((i / 4) & 1) ? 0x22 : 0x11);   /* rows: red, blue, red... */
            panel[i] = (u8)((i % 4) < 2 ? 0x44 : 0x33);      /* each row: green x4, white x4 */
        }
        memcpy(tiles + 5 * 32, stripe, 32);
        memcpy(tiles + 6 * 32, panel, 32);
        GX_LoadBG1Char(tiles, 0, sizeof(tiles));
        for (i = 0; i < 32 * 32; i++) {
            map[i] = ((i / 32) >= 5 && (i / 32) < 10 && (i % 32) < 4) ? 6 : 5;
        }
        GX_LoadBG1Scr(map, 0, sizeof(map));
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[31 * 320 + 10] == BLUE);       /* a plain line (31: odd, blue) goes on */
        CHECK(wide[32 + 50 * 320] == GREEN);      /* the panel where the DS has it */
        CHECK(wide[50 * 320 + 10] == RED);        /* beside it, the stripes: line 50 red */
        CHECK(wide[51 * 320 + 10] == BLUE);       /* line 51 blue */
        CHECK(wide[79 * 320 + 31] == BLUE);
        NitroPort_WideForcePictures(1);           /* (the pictures' screens: not) */
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[50 * 320 + 10] == GREY);
    }
    NitroPort_WideForcePictures(-1);
}

/* The two engines drawn at the same time on two threads (as the 3DS
 * program does on two CPU cores), many times over: the same pixels. */
static u16 sThreadOut[2][256 * 192];

static void *DrawEngineThread(void *arg)
{
    int engine = (int)(intptr_t)arg;
    int i;

    for (i = 0; i < 20; i++) {
        NitroPort_Render2D(engine, sThreadOut[engine]);
    }
    return NULL;
}

/* A screen laid out anew (NitroPort_WideSplitScreen, the trainer card):
 * its parts moved apart, the body's column drawn on between them, the
 * text's not; on an affine BG, through its matrix (the card turning over
 * stays laid out as it turns), its hand-drawn picture as well. */
static void test_wide_splits(void)
{
    static u16 wide[320 * 192], over[320 * 192], art[320 * 192], layerPx[320 * 192];
    static u8 overAlpha[320 * 192];
    static u8 tiles8[4 * 64], tiles4[4 * 32];
    static u8 amap[32 * 32];
    static u16 map[32 * 32];
    static u16 pltt[256];
    /* the body (BG2) split at 152, 31 each way, its column drawn on
     * between, on lines 0-95; the text (BG1) the same, nothing between */
    static const short body[][7] = { { 1 << 2, 0, 96, 152, -31, 31, 1 } };
    static const short text[][7] = { { 1 << 1, 0, 96, 152, -31, 31, 0 }, { 0, 0, 96, 0, 0, 0, 0 } };
    static const short textFill[][7] = { { 1 << 1, 0, 96, 152, -31, 31, 1 } };
    NitroWideSplit got[NITRO_WIDE_MAX_SPLITS];
    char dir[] = "/tmp/widesplitXXXXXX";
    NitroRender2DSplit split;
    MtxFx22 m;
    uint64_t key;
    int hofs, vofs, prio, i, x, y;

    /* what the game says is what the renderer gets: rows without BGs left out */
    NitroPort_WideSplitScreen(0, &text[0][0], 2);
    CHECK(NitroPort_WideSplits(0, got) == 1 && got[0].bgs == 2 && got[0].top == 0 && got[0].bottom == 96 &&
          got[0].x == 152 && got[0].left == -31 && got[0].right == 31 && got[0].fill == 0);
    CHECK(NitroPort_WideSplits(1, got) == 0);   /* the other engine's: as the DS has it */
    NitroPort_WideSplitScreen(0, NULL, 0);
    CHECK(NitroPort_WideSplits(0, got) == 0);

    Reset();
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_2, GX_BG0_AS_2D);
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));
    split.anchorWindows = 1;
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_WideForcePictures(0);
    memset(pltt, 0, sizeof(pltt));
    pltt[0] = GREY;
    pltt[1] = RED;
    pltt[2] = BLUE;
    pltt[3] = WHITE;
    pltt[4] = GREEN;
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    /* BG2, affine 256x256: red columns 0-18 (x 0-151), white 19 (152-159),
     * blue 20-31 (160-255); a green tile at column 1 */
    memset(tiles8, 0, sizeof(tiles8));
    for (i = 0; i < 64; i++) {
        tiles8[1 * 64 + i] = 1;
        tiles8[2 * 64 + i] = 2;
        tiles8[3 * 64 + i] = 3;
    }
    for (i = 0; i < 32 * 32; i++) {
        x = i % 32;
        amap[i] = (u8)(x < 19 ? 1 : x == 19 ? 3 : 2);
    }
    G2_SetBG2ControlAffine(GX_BG_SCRSIZE_AFFINE_256x256, GX_BG_AREAOVER_XLU, GX_BG_SCRBASE_0x0000,
                           GX_BG_CHARBASE_0x04000);
    GX_LoadBG2Char(tiles8, 0, sizeof(tiles8));
    GX_LoadBG2Scr(amap, 0, sizeof(amap));
    MTX_Identity22(&m);
    G2_SetBG2Affine(&m, 128, 96, 0, 0);
    GX_SetVisiblePlane(GX_PLANEMASK_BG2);
    NitroPort_WideSplitScreen(0, &body[0][0], 1);
    NitroPort_Render2DSplit(0, wide, &split);
    y = 40;
    CHECK(wide[y * 320 + 0] == GREY);     /* DS x -1: nothing (from beyond the DS's screen) */
    CHECK(wide[y * 320 + 1] == RED);      /* DS x 0, 31 to the left */
    CHECK(wide[y * 320 + 152] == RED);    /* DS x 151 */
    CHECK(wide[y * 320 + 153] == WHITE);  /* between: column 152 drawn on */
    CHECK(wide[y * 320 + 214] == WHITE);
    CHECK(wide[y * 320 + 222] == WHITE);  /* DS x 159, 31 to the right */
    CHECK(wide[y * 320 + 223] == BLUE);   /* DS x 160 */
    CHECK(wide[y * 320 + 318] == BLUE);   /* DS x 255 */
    CHECK(wide[y * 320 + 319] == GREY);
    y = 120;                               /* (below the split: where the DS has it, nothing beside) */
    CHECK(wide[y * 320 + 31] == GREY && wide[y * 320 + 32] == RED);
    CHECK(wide[y * 320 + 287] == BLUE && wide[y * 320 + 288] == GREY);
    /* Turning over: half as wide about the DS's middle (x 128), the card
     * laid out as it was, narrowed: DS x -31..286 of it on 48.5..207 */
    MTX_Scale22(&m, FX32_ONE * 2, FX32_ONE);
    G2_SetBG2Affine(&m, 128, 96, 0, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    y = 40;
    CHECK(wide[y * 320 + 32 + 48] == GREY);
    CHECK(wide[y * 320 + 32 + 49] == RED);
    CHECK(wide[y * 320 + 32 + 128] == WHITE);   /* its widened middle */
    CHECK(wide[y * 320 + 32 + 207] == BLUE);
    CHECK(wide[y * 320 + 32 + 208] == GREY);
    /* its hand-drawn picture (made at rest, across the canvas), through the
     * matrix as well: green, its left column blue */
    MTX_Identity22(&m);
    G2_SetBG2Affine(&m, 128, 96, 0, 0);
    CHECK(NitroPort_Render2DLayer(0, 2, &split, layerPx, &key, &hofs, &vofs, &prio));
    CHECK(mkdtemp(dir) != NULL);
    for (i = 0; i < 320 * 192; i++) {
        art[i] = (u16)((i % 320 == 0 ? BLUE : GREEN) | 0x8000);
    }
    WriteArt(dir, key, 0, 0, 1, art);
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[40 * 320 + 0] == BLUE && wide[40 * 320 + 200] == GREEN && wide[40 * 320 + 319] == GREEN);
    MTX_Scale22(&m, FX32_ONE * 2, FX32_ONE);
    G2_SetBG2Affine(&m, 128, 96, 0, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[40 * 320 + 32 + 47] == GREY);    /* (the picture's x -2: none) */
    CHECK(wide[40 * 320 + 32 + 48] == BLUE);    /* its left column, where the card's left edge went */
    CHECK(wide[40 * 320 + 32 + 128] == GREEN);
    CHECK(wide[40 * 320 + 32 + 208] == GREY);
    NitroPort_WideArtLoad("/nonexistent");
    MTX_Identity22(&m);
    G2_SetBG2Affine(&m, 128, 96, 0, 0);
    /* as the DS has it again */
    NitroPort_WideSplitScreen(0, NULL, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[40 * 320 + 153] == RED && wide[40 * 320 + 184] == WHITE && wide[40 * 320 + 287] == BLUE);

    /* BG1, a text BG: the same columns (4 bits a pixel); green at column 1 */
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_2D);
    memset(tiles4, 0, sizeof(tiles4));
    SolidTile4(tiles4 + 1 * 32, 1);
    SolidTile4(tiles4 + 2 * 32, 2);
    SolidTile4(tiles4 + 3 * 32, 3);
    for (i = 0; i < 32 * 32; i++) {
        x = i % 32;
        map[i] = (u16)(x < 19 ? 1 : x == 19 ? 3 : 2);
    }
    for (y = 0; y < 32; y++) {
        map[y * 32 + 1] = 0;   /* column 1 (x 8-15): nothing */
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                     GX_BG_CHARBASE_0x08000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles4, 0, sizeof(tiles4));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);
    NitroPort_WideSplitScreen(0, &text[0][0], 2);
    NitroPort_Render2DSplit(0, wide, &split);
    y = 40;
    CHECK(wide[y * 320 + 0] == GREY);     /* not the map's other side (it wraps) */
    CHECK(wide[y * 320 + 1] == RED);
    CHECK(wide[y * 320 + 9] == GREY);     /* its column 1 */
    CHECK(wide[y * 320 + 152] == RED);
    CHECK(wide[y * 320 + 153] == GREY);   /* between: nothing */
    CHECK(wide[y * 320 + 214] == GREY);
    CHECK(wide[y * 320 + 215] == WHITE);
    CHECK(wide[y * 320 + 223] == BLUE);
    CHECK(wide[y * 320 + 318] == BLUE);
    CHECK(wide[y * 320 + 319] == GREY);
    y = 120;
    CHECK(wide[y * 320 + 31] == GREY && wide[y * 320 + 32] == RED && wide[y * 320 + 287] == BLUE &&
          wide[y * 320 + 288] == GREY);
    /* scrolled 8 to the left: its map's columns go with it (the split is
     * of the map: column 152 still) */
    G2_SetBG1Offset(8, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    y = 40;
    CHECK(wide[y * 320 + 1] == GREY);     /* map x 8: column 1, nothing */
    CHECK(wide[y * 320 + 9] == RED);      /* map x 16 */
    CHECK(wide[y * 320 + 144] == RED);    /* map x 151 */
    CHECK(wide[y * 320 + 145] == GREY);
    CHECK(wide[y * 320 + 206] == GREY);
    CHECK(wide[y * 320 + 207] == WHITE);  /* map x 152 */
    CHECK(wide[y * 320 + 310] == BLUE);   /* map x 255 */
    CHECK(wide[y * 320 + 311] == RED);    /* map x 256: round to 0, as on the DS's screen (its x 248) */
    CHECK(wide[y * 320 + 319] == GREY);   /* the DS's x 256: beyond its screen */
    G2_SetBG1Offset(0, 0);
    /* its column drawn on between */
    NitroPort_WideSplitScreen(0, &textFill[0][0], 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[40 * 320 + 153] == WHITE && wide[40 * 320 + 214] == WHITE);
    NitroPort_WideSplitScreen(0, NULL, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[40 * 320 + 152] == RED && wide[40 * 320 + 184] == WHITE && wide[40 * 320 + 223] == BLUE);
    NitroPort_WideForcePictures(-1);
}

/* A screen laid out in parts (NitroPort_WideScreenParts): the DS's picture
 * where it is but for the columns MOVEs take, each part drawn over it in
 * turn (a later one over an earlier), only what the parts put there beside
 * the DS's screen; columns of the BG's picture, or of the DS's screen
 * (NITRO_WIDE_SCREEN_COLUMNS) as it scrolls; the sprites moved (and
 * stretched back to where they were), the 3D moved; a moved BG's
 * hand-drawn picture left out. */
static void test_wide_parts(void)
{
    static u16 wide[320 * 192], over[320 * 192], art[320 * 192], layerPx[320 * 192];
    static u8 overAlpha[320 * 192];
    static u8 tiles4[4 * 32], objTiles[32];
    static u16 map[32 * 32];
    static u16 pltt[16], objPltt[16] = { 0, BLUE, GREEN };
    static GXOamAttr oam[128];
    /* (kind, bgs, top, bottom, x0, x1, dx, col) */
    static const short bad[][8] = {
        { 0, 2, 0, 96, 0, 64, 5, 0 },                                     /* no such kind */
        { NITRO_WIDE_MOVE, 0, 0, 96, 0, 64, 5, 0 },                       /* no BGs */
        { NITRO_WIDE_FILL, 2, 96, 96, 0, 64, 0, 3 },                      /* no lines */
        { NITRO_WIDE_OBJS, 0, 0, 96, 64, 64, 5, 0 },                      /* no columns */
        { NITRO_WIDE_MOVE, 2 | NITRO_WIDE_SCREEN_COLUMNS, 0, 96, 0, 64, -32, 0 },
        { NITRO_WIDE_SHIFT3D, 0, 0, 0, 0, 0, -17, 0 },                    /* (no lines or columns: kept) */
    };
    /* BG1: columns 0-63 to the left edge, 200-255 to the right edge, the
     * white column (152) drawn on across first (under them) */
    static const short apart[][8] = {
        { NITRO_WIDE_FILL, 2, 0, 96, -32, 288, 0, 152 },
        { NITRO_WIDE_MOVE, 2, 0, 96, 0, 64, -32, 0 },
        { NITRO_WIDE_MOVE, 2, 0, 96, 200, 256, 32, 0 },
    };
    static const short apartBare[][8] = {
        { NITRO_WIDE_MOVE, 2, 0, 96, 0, 64, -32, 0 },
        { NITRO_WIDE_MOVE, 2, 0, 96, 200, 256, 32, 0 },
    };
    /* the white column (152-159) over the red moved right of it, and the
     * other way round */
    static const short whiteOver[][8] = {
        { NITRO_WIDE_MOVE, 2, 0, 96, 0, 128, 16, 0 },
        { NITRO_WIDE_MOVE, 2, 0, 96, 152, 160, -40, 0 },
    };
    static const short redOver[][8] = {
        { NITRO_WIDE_MOVE, 2, 0, 96, 152, 160, -40, 0 },
        { NITRO_WIDE_MOVE, 2, 0, 96, 0, 128, 16, 0 },
    };
    /* the DS's screen's columns 144-151, 100 to the right; beside the left
     * edge, the picture's white column */
    static const short onScreen[][8] = {
        { NITRO_WIDE_FILL, 2 | NITRO_WIDE_SCREEN_COLUMNS, 0, 96, -32, 0, 0, 152 },
        { NITRO_WIDE_MOVE, 2 | NITRO_WIDE_SCREEN_COLUMNS, 0, 96, 144, 152, 100, 0 },
    };
    static const short ofPicture[][8] = {
        { NITRO_WIDE_MOVE, 2, 0, 96, 144, 152, 100, 0 },
    };
    static const short objs[][8] = {
        { NITRO_WIDE_OBJS, 0, 0, 96, 64, 128, 50, 0 },
        { NITRO_WIDE_SHIFT3D, 0, 0, 0, 0, 0, -17, 0 },
    };
    static const short objsStretch[][8] = {
        { NITRO_WIDE_OBJS, 0, 0, 96, 64, 128, 50, 1 },
    };
    NitroWidePart got[NITRO_WIDE_MAX_PARTS];
    char dir[] = "/tmp/widepartsXXXXXX";
    NitroRender2DSplit split;
    uint64_t key;
    int hofs, vofs, prio, i, x, y, n;

    /* what the game says is what the renderer gets: rows that say nothing
     * left out */
    NitroPort_WideScreenParts(0, &bad[0][0], (int)(sizeof(bad) / sizeof(bad[0])));
    n = NitroPort_WideParts(0, got);
    CHECK(n == 2);
    CHECK(got[0].kind == NITRO_WIDE_MOVE && got[0].bgs == (2 | NITRO_WIDE_SCREEN_COLUMNS) && got[0].top == 0 &&
          got[0].bottom == 96 && got[0].x0 == 0 && got[0].x1 == 64 && got[0].dx == -32);
    CHECK(got[1].kind == NITRO_WIDE_SHIFT3D && got[1].dx == -17);
    CHECK(NitroPort_WideParts(1, got) == 0);   /* the other engine's: as the DS has it */
    NitroPort_WideScreenParts(0, NULL, 0);
    CHECK(NitroPort_WideParts(0, got) == 0);

    Reset();
    memset(&split, 0, sizeof(split));
    split.width = 320;
    split.origin = 32;
    memset(split.clip, 1, sizeof(split.clip));
    split.anchorWindows = 1;
    split.over = over;
    split.overAlpha = overAlpha;
    NitroPort_WideForcePictures(0);
    memset(pltt, 0, sizeof(pltt));
    pltt[0] = GREY;
    pltt[1] = RED;
    pltt[2] = BLUE;
    pltt[3] = WHITE;
    GX_LoadBGPltt(pltt, 0, sizeof(pltt));
    /* BG1, a text BG: red columns 0-18 (x 0-151), white 19 (152-159), blue
     * 20-31 (160-255); column 1 (x 8-15) empty */
    memset(tiles4, 0, sizeof(tiles4));
    SolidTile4(tiles4 + 1 * 32, 1);
    SolidTile4(tiles4 + 2 * 32, 2);
    SolidTile4(tiles4 + 3 * 32, 3);
    for (i = 0; i < 32 * 32; i++) {
        x = i % 32;
        map[i] = (u16)(x == 1 ? 0 : x < 19 ? 1 : x == 19 ? 3 : 2);
    }
    G2_SetBG1Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0800,
                     GX_BG_CHARBASE_0x08000, GX_BG_EXTPLTT_01);
    GX_LoadBG1Char(tiles4, 0, sizeof(tiles4));
    GX_LoadBG1Scr(map, 0, sizeof(map));
    GX_SetVisiblePlane(GX_PLANEMASK_BG1);

    NitroPort_WideScreenParts(0, &apart[0][0], 3);
    NitroPort_Render2DSplit(0, wide, &split);
    y = 40;
    CHECK(wide[y * 320 + 0] == RED);      /* DS x 0, 32 to the left */
    CHECK(wide[y * 320 + 8] == GREY);     /* DS x 8 (nothing there): nothing (not the fill: a
                                           * part has its columns, what's clear in it clear) */
    CHECK(wide[y * 320 + 63] == RED);     /* DS x 63 */
    CHECK(wide[y * 320 + 64] == WHITE);   /* the fill (over the DS's picture where it was) */
    CHECK(wide[y * 320 + 150] == WHITE);
    CHECK(wide[y * 320 + 263] == WHITE);
    CHECK(wide[y * 320 + 264] == BLUE);   /* DS x 200, 32 to the right */
    CHECK(wide[y * 320 + 319] == BLUE);   /* DS x 255 */
    y = 120;                               /* (no parts: where the DS has it, nothing beside) */
    CHECK(wide[y * 320 + 31] == GREY && wide[y * 320 + 32] == RED && wide[y * 320 + 287] == BLUE &&
          wide[y * 320 + 288] == GREY);
    /* without the fill: the DS's picture where it was, but for what moved */
    NitroPort_WideScreenParts(0, &apartBare[0][0], 2);
    NitroPort_Render2DSplit(0, wide, &split);
    y = 40;
    CHECK(wide[y * 320 + 8] == GREY);     /* DS x 8: nothing */
    CHECK(wide[y * 320 + 63] == RED);
    CHECK(wide[y * 320 + 64] == GREY);    /* DS x 32-63: gone to the left */
    CHECK(wide[y * 320 + 95] == GREY);
    CHECK(wide[y * 320 + 96] == RED);     /* DS x 64, where it is */
    CHECK(wide[y * 320 + 184] == WHITE);
    CHECK(wide[y * 320 + 231] == BLUE);   /* DS x 199 */
    CHECK(wide[y * 320 + 232] == GREY);   /* DS x 200-231: gone to the right */
    CHECK(wide[y * 320 + 263] == GREY);
    CHECK(wide[y * 320 + 264] == BLUE);

    /* a later part over an earlier one */
    NitroPort_WideScreenParts(0, &whiteOver[0][0], 2);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[40 * 320 + 143] == RED);   /* DS x 95, 16 to the right */
    CHECK(wide[40 * 320 + 144] == WHITE); /* DS x 152, 40 to the left: over the red */
    CHECK(wide[40 * 320 + 151] == WHITE);
    CHECK(wide[40 * 320 + 152] == RED);   /* DS x 104 */
    CHECK(wide[40 * 320 + 175] == RED);   /* DS x 127 */
    CHECK(wide[40 * 320 + 176] == RED);   /* DS x 144-151, where they are */
    CHECK(wide[40 * 320 + 184] == GREY);  /* DS x 152-159: moved */
    CHECK(wide[40 * 320 + 192] == BLUE);  /* DS x 160 */
    NitroPort_WideScreenParts(0, &redOver[0][0], 2);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[40 * 320 + 144] == RED && wide[40 * 320 + 151] == RED);

    /* columns of the DS's screen, scrolled 8 to the left: what is at its
     * x 144-151 (the white column) moves; of the picture, its x 144-151
     * (red, at the DS's x 136-143) */
    G2_SetBG1Offset(8, 0);
    NitroPort_WideScreenParts(0, &onScreen[0][0], 2);
    NitroPort_Render2DSplit(0, wide, &split);
    y = 40;
    CHECK(wide[y * 320 + 0] == WHITE && wide[y * 320 + 31] == WHITE);   /* the picture's column 152 */
    CHECK(wide[y * 320 + 175] == RED);    /* the DS's x 143 */
    CHECK(wide[y * 320 + 176] == GREY);   /* x 144-151: moved */
    CHECK(wide[y * 320 + 183] == GREY);
    CHECK(wide[y * 320 + 184] == BLUE);   /* x 152 (the picture's 160) */
    CHECK(wide[y * 320 + 276] == WHITE && wide[y * 320 + 283] == WHITE);
    NitroPort_WideScreenParts(0, &ofPicture[0][0], 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[y * 320 + 31] == GREY);    /* (nothing beside but the part) */
    CHECK(wide[y * 320 + 167] == RED);    /* the DS's x 135 */
    CHECK(wide[y * 320 + 168] == GREY);   /* x 136-143: moved */
    CHECK(wide[y * 320 + 176] == WHITE);  /* x 144: where it is */
    CHECK(wide[y * 320 + 268] == RED && wide[y * 320 + 275] == RED);
    /* the map going on beside the DS's screen on lines 0-95 (SHOW), as it's
     * scrolled (8: the canvas's x 0 is the map's -24, round to 232): blue,
     * then the red of its start; on the right its x 264 on, round to 8: the
     * empty column, then red. Its other lines: nothing beside. */
    {
        static const short show[][8] = {
            { NITRO_WIDE_SHOW, 2, 0, 96, 0, 1, 0, 0 },
        };

        NitroPort_WideScreenParts(0, &show[0][0], 1);
        CHECK(NitroPort_WideParts(0, got) == 1 && got[0].kind == NITRO_WIDE_SHOW);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[y * 320 + 0] == BLUE && wide[y * 320 + 23] == BLUE);
        CHECK(wide[y * 320 + 24] == RED && wide[y * 320 + 31] == RED);
        CHECK(wide[y * 320 + 32] == GREY);    /* the DS's x 0: the map's 8, the empty column */
        CHECK(wide[y * 320 + 40] == RED);
        CHECK(wide[y * 320 + 176] == WHITE);  /* the DS's x 144: the map's 152, white */
        CHECK(wide[y * 320 + 288] == GREY && wide[y * 320 + 295] == GREY);
        CHECK(wide[y * 320 + 296] == RED && wide[y * 320 + 319] == RED);
        CHECK(wide[120 * 320 + 0] == GREY && wide[120 * 320 + 319] == GREY);
    }
    G2_SetBG1Offset(0, 0);

    /* a moved BG shows its own pixels, not a hand-drawn picture of it made
     * elsewhere (8 to the right: the parts' columns are another picture's
     * there) */
    NitroPort_WideScreenParts(0, NULL, 0);
    CHECK(NitroPort_Render2DLayer(0, 1, &split, layerPx, &key, &hofs, &vofs, &prio));
    CHECK(mkdtemp(dir) != NULL);
    for (i = 0; i < 320 * 192; i++) {
        art[i] = (u16)(GREEN | 0x8000);
    }
    WriteArt(dir, key, 8, 0, 1, art);
    CHECK(NitroPort_WideArtLoad(dir) == 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[40 * 320 + 100] == GREEN);
    NitroPort_WideScreenParts(0, &apart[0][0], 3);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[40 * 320 + 0] == RED && wide[40 * 320 + 100] == WHITE && wide[120 * 320 + 100] == RED);
    /* one made right where it is (a capture of the screen as its parts lay
     * it out, drawn on) is the layer, all of it; one of its bands only: the
     * bands, and the parts over the DS's part */
    {
        char made[512];

        WriteArt(dir, key, 0, 0, 1, art);
        CHECK(NitroPort_WideArtLoad(dir) == 2);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[40 * 320 + 0] == GREEN && wide[40 * 320 + 100] == GREEN && wide[120 * 320 + 100] == GREEN);
        /* NO_ART: that BG without its picture, the parts as they are */
        {
            static const short noArt[][8] = {
                { NITRO_WIDE_NO_ART, 2, 0, 1, 0, 1, 0, 0 },
            };
            short withNoArt[4][8];

            memcpy(withNoArt, apart, sizeof(apart));
            memcpy(withNoArt[3], noArt[0], sizeof(noArt[0]));
            NitroPort_WideScreenParts(0, &withNoArt[0][0], 4);
            NitroPort_Render2DSplit(0, wide, &split);
            CHECK(wide[40 * 320 + 0] == RED && wide[40 * 320 + 100] == WHITE && wide[120 * 320 + 100] == RED);
            NitroPort_WideScreenParts(0, &apart[0][0], 3);
        }
        snprintf(made, sizeof(made), "%s/%016llx_0_0_full.png", dir, (unsigned long long)key);
        CHECK(remove(made) == 0);
        WriteArt(dir, key, 0, 0, 0, art);
        CHECK(NitroPort_WideArtLoad(dir) == 2);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[40 * 320 + 0] == GREEN && wide[40 * 320 + 319] == GREEN);   /* (the bands) */
        CHECK(wide[40 * 320 + 32] == RED && wide[40 * 320 + 63] == RED);       /* (the parts: moved, */
        CHECK(wide[40 * 320 + 64] == WHITE && wide[40 * 320 + 263] == WHITE);  /* the fill) */
        CHECK(wide[120 * 320 + 100] == RED);
        CHECK(wide[120 * 320 + 0] == GREEN);
        snprintf(made, sizeof(made), "%s/%016llx_0_0.png", dir, (unsigned long long)key);
        CHECK(remove(made) == 0);
        snprintf(made, sizeof(made), "%s/%016llx_8_0_full.png", dir, (unsigned long long)key);
        CHECK(remove(made) == 0);
        NitroPort_WideArtLoad("/nonexistent");
        CHECK(rmdir(dir) == 0);
    }

    /* colours shown clear (CLEAR: a panel's background drawn into its
     * edges): BG1's red (palette 0, index 1), all over it; the white and
     * the blue as they are; a palette without that bit as it is */
    {
        static const short clear[][8] = {
            { NITRO_WIDE_CLEAR, 2, 0, 0, 0, 0, 0, 1 << 1 },
        };
        static const short clearOther[][8] = {
            { NITRO_WIDE_CLEAR, 2, 0, 0, 0, 0, 1, 1 << 1 },   /* (palette 1: not BG1's) */
        };

        NitroPort_WideScreenParts(0, &clear[0][0], 1);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[40 * 320 + 72] == GREY && wide[120 * 320 + 32] == GREY);   /* (the backdrop) */
        CHECK(wide[40 * 320 + 184] == WHITE && wide[40 * 320 + 232] == BLUE);
        NitroPort_WideScreenParts(0, &clearOther[0][0], 1);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[40 * 320 + 72] == RED);
        NitroPort_WideScreenParts(0, NULL, 0);
    }

    /* a picture drawn for the layout (NITRO_WIDE_PICTURE, a file in the
     * folder): in front of its BG's pixels, where it's put, turned about
     * its middle; nothing while its file isn't there */
    {
        /* 4 x 2: red red blue blue / green green white white */
        static const u8 rgba[8 * 4] = {
            255, 0, 0, 255, 255, 0, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255,
            0, 255, 0, 255, 0, 255, 0, 255, 255, 255, 255, 255, 255, 255, 255, 255,
        };
        static const short picture[][8] = {
            { NITRO_WIDE_PICTURE, 2, 40, 41, 100, 101, 0, NITRO_WIDE_PICTURE_PC_BOXES_BALL },
        };
        static const short turned[][8] = {
            { NITRO_WIDE_PICTURE, 2, 40, 41, 100, 101, 90, NITRO_WIDE_PICTURE_PC_BOXES_BALL },
        };
        char path[512], dir2[] = "/tmp/widepicturesXXXXXX";
        int w, h, dx, dy;

        NitroPort_WideArtLoad("/nonexistent");
        CHECK(mkdtemp(dir2) != NULL);
        NitroPort_WideScreenParts(0, &picture[0][0], 1);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[40 * 320 + 132] == RED);    /* (no file: BG1, the DS's x 100) */
        snprintf(path, sizeof(path), "%s/%s.png", dir2, NitroPort_WidePictureName(NITRO_WIDE_PICTURE_PC_BOXES_BALL));
        CHECK(NitroPort_WideArtWritePng(path, rgba, 4, 2) == 0);
        CHECK(NitroPort_WideArtLoad(dir2) == 0);   /* (no layer's pictures) */
        CHECK(NitroPort_WideArtPicture(NITRO_WIDE_PICTURE_PC_BOXES_BALL, &w, &h, &dx, &dy) != NULL && w == 4 &&
              h == 2 && dx == 0 && dy == 0);
        CHECK(NitroPort_WideArtPicture(NITRO_WIDE_PICTURE_PARTY_PANEL, &w, &h, &dx, &dy) == NULL);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[40 * 320 + 131] == RED);    /* (BG1) */
        CHECK(wide[40 * 320 + 132] == RED && wide[40 * 320 + 134] == BLUE && wide[40 * 320 + 135] == BLUE);
        CHECK(wide[41 * 320 + 132] == GREEN && wide[41 * 320 + 135] == WHITE);
        CHECK(wide[40 * 320 + 136] == RED && wide[42 * 320 + 132] == RED);   /* (BG1 again) */
        /* (what a capture lists of it: which, with which BG, where, how big, how far turned) */
        {
            NitroWidePictureShown shown[4];

            CHECK(NitroPort_Render2DPictures(0, &split, shown, 4) == 1);
            CHECK(shown[0].picture == NITRO_WIDE_PICTURE_PC_BOXES_BALL && shown[0].bg == 1 && shown[0].x == 132 &&
                  shown[0].y == 40 && shown[0].w == 4 && shown[0].h == 2 && shown[0].angle == 0);
        }
        /* turned a quarter clockwise: its left column on top */
        NitroPort_WideScreenParts(0, &turned[0][0], 1);
        NitroPort_Render2DSplit(0, wide, &split);
        CHECK(wide[39 * 320 + 133] == GREEN && wide[39 * 320 + 134] == RED);
        CHECK(wide[40 * 320 + 133] == GREEN && wide[40 * 320 + 134] == RED);
        CHECK(wide[41 * 320 + 133] == WHITE && wide[41 * 320 + 134] == BLUE);
        CHECK(wide[42 * 320 + 133] == WHITE && wide[42 * 320 + 134] == BLUE);
        CHECK(wide[40 * 320 + 132] == RED && wide[40 * 320 + 135] == RED);   /* (BG1 beside it) */
        /* the same layout again: nothing new to draw */
        {
            uint32_t serial = NitroPort_WideWindowsSerial();

            NitroPort_WideScreenParts(0, &turned[0][0], 1);
            CHECK(NitroPort_WideWindowsSerial() == serial);
            NitroPort_WideScreenParts(0, &picture[0][0], 1);
            CHECK(NitroPort_WideWindowsSerial() != serial);
        }
        /* drawn 2 right and 1 down in its file (a clear margin left and
         * above): drawn there, turned about the middle of what's drawn */
        {
            static u8 margin[6 * 3 * 4];

            memset(margin, 0, sizeof(margin));
            for (y = 0; y < 2; y++) {
                memcpy(margin + ((y + 1) * 6 + 2) * 4, rgba + y * 4 * 4, 4 * 4);
            }
            CHECK(NitroPort_WideArtWritePng(path, margin, 6, 3) == 0);
            NitroPort_WideArtLoad(dir2);
            CHECK(NitroPort_WideArtPicture(NITRO_WIDE_PICTURE_PC_BOXES_BALL, &w, &h, &dx, &dy) != NULL && w == 4 &&
                  h == 2 && dx == 2 && dy == 1);
            NitroPort_WideScreenParts(0, &picture[0][0], 1);
            NitroPort_Render2DSplit(0, wide, &split);
            CHECK(wide[41 * 320 + 136] == BLUE && wide[41 * 320 + 137] == BLUE);
            CHECK(wide[42 * 320 + 134] == GREEN && wide[42 * 320 + 137] == WHITE);
            CHECK(wide[40 * 320 + 134] == RED && wide[43 * 320 + 134] == RED);   /* (BG1) */
            NitroPort_WideScreenParts(0, &turned[0][0], 1);
            NitroPort_Render2DSplit(0, wide, &split);
            CHECK(wide[40 * 320 + 135] == GREEN && wide[41 * 320 + 135] == GREEN);
            CHECK(wide[42 * 320 + 135] == WHITE && wide[43 * 320 + 136] == BLUE);
        }
        /* its file's offset (the editor's, for a picture moved there): 3
         * left, 5 down */
        {
            NitroWidePictureShown shown[4];

            CHECK(NitroPort_WideArtWritePng(path, rgba, 4, 2) == 0);
            AddPngOffset(path, -3, 5);
            NitroPort_WideArtLoad(dir2);
            CHECK(NitroPort_WideArtPicture(NITRO_WIDE_PICTURE_PC_BOXES_BALL, &w, &h, &dx, &dy) != NULL && w == 4 &&
                  h == 2 && dx == -3 && dy == 5);
            NitroPort_WideScreenParts(0, &picture[0][0], 1);
            NitroPort_Render2DSplit(0, wide, &split);
            CHECK(wide[45 * 320 + 131] == BLUE && wide[46 * 320 + 129] == GREEN && wide[46 * 320 + 132] == WHITE);
            CHECK(wide[40 * 320 + 134] == RED);   /* (BG1 where it was) */
            CHECK(NitroPort_Render2DPictures(0, &split, shown, 4) == 1);
            CHECK(shown[0].x == 129 && shown[0].y == 45 && shown[0].w == 4 && shown[0].h == 2);
        }
        NitroPort_WideScreenParts(0, NULL, 0);
        remove(path);
        rmdir(dir2);
    }
    NitroPort_WideArtLoad("/nonexistent");

    /* sprites: the one whose middle is in x 64-127, lines 0-95, 50 to the
     * right; the others where they are */
    GX_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    MakeTile4(objTiles, 1);              /* blue, its top-left pixel green */
    GX_LoadOBJ(objTiles, 0, sizeof(objTiles));
    GX_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));
    G2_SetOBJAttr(&oam[0], 100, 40, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_8x8,
                  GX_OAM_COLORMODE_16, 0, 0, 0);
    G2_SetOBJAttr(&oam[1], 20, 40, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_8x8,
                  GX_OAM_COLORMODE_16, 0, 0, 0);
    G2_SetOBJAttr(&oam[2], 100, 120, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE, GX_OAM_SHAPE_8x8,
                  GX_OAM_COLORMODE_16, 0, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GX_LoadOAM(oam, 0, sizeof(oam));
    GX_SetVisiblePlane(GX_PLANEMASK_OBJ);
    NitroPort_WideScreenParts(0, &objs[0][0], 2);
    NitroPort_Render2DSplit(0, wide, &split);
    y = 43;
    CHECK(wide[y * 320 + 135] == GREY);   /* where it was */
    CHECK(wide[y * 320 + 181] == GREY);
    CHECK(wide[y * 320 + 182] == BLUE);   /* 50 to the right */
    CHECK(wide[y * 320 + 189] == BLUE);
    CHECK(wide[y * 320 + 55] == BLUE);    /* (its middle not in the part's columns) */
    CHECK(wide[123 * 320 + 135] == BLUE); /* (nor in its lines) */
    /* stretched back to where it was: its first column drawn on */
    NitroPort_WideScreenParts(0, &objsStretch[0][0], 1);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[43 * 320 + 131] == GREY);
    CHECK(wide[43 * 320 + 132] == BLUE && wide[43 * 320 + 160] == BLUE && wide[43 * 320 + 189] == BLUE);
    CHECK(wide[40 * 320 + 132] == GREEN && wide[40 * 320 + 181] == GREEN && wide[40 * 320 + 182] == GREEN);
    CHECK(wide[40 * 320 + 183] == BLUE);
    CHECK(wide[43 * 320 + 52] == BLUE && wide[43 * 320 + 51] == GREY);   /* (not stretched: not moved) */
    NitroPort_WideScreenParts(0, NULL, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(wide[43 * 320 + 135] == BLUE && wide[43 * 320 + 185] == GREY);
    /* the 3D 17 to the left (the compositor moves it left by scroll3d,
     * with BG0's own scroll) */
    GX_SetGraphicsMode(GX_DISPMODE_GRAPHICS, GX_BGMODE_0, GX_BG0_AS_3D);
    GX_SetVisiblePlane(GX_PLANEMASK_BG0);
    G2_SetBG0Offset(3, 0);
    NitroPort_WideScreenParts(0, &objs[0][0], 2);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.has3d && split.scroll3d == 20);
    NitroPort_WideScreenParts(0, NULL, 0);
    NitroPort_Render2DSplit(0, wide, &split);
    CHECK(split.has3d && split.scroll3d == 3);
    NitroPort_WideForcePictures(-1);
}

/* A tall picture (NitroRender2DSplit.height: the remaster's lower screen
 * as a tall panel): the lines past the DS's 192 go on with the BG's map
 * and the OBJs placed there, as a taller screen would show them; without
 * it, nothing past line 191 is written. */
static void test_tall_picture(void)
{
    static u8 tiles[3 * 32];
    static u16 map[32 * 32];
    static u16 bgPltt[16] = { GREY, RED, GREEN, BLUE };
    static u16 objPltt[16] = { 0, GREEN };
    static u8 objTiles[2 * 32];
    static GXOamAttr oam[128];
    static u16 under[256 * 256];
    NitroRender2DSplit split;
    int i;

    Reset();
    MakeTile4(tiles + 32, 1);           /* tile 1: red (green top-left) */
    MakeTile4(tiles + 64, 3);           /* tile 2: blue (green top-left) */
    for (i = 0; i < 32 * 32; i++) {
        map[i] = i < 24 * 32 ? 1 : 2;   /* the map's rows 0-23 red, 24-31 blue */
    }
    G2S_SetBG0Control(GX_BG_SCRSIZE_TEXT_256x256, GX_BG_COLORMODE_16, GX_BG_SCRBASE_0x0000,
                      GX_BG_CHARBASE_0x04000, GX_BG_EXTPLTT_01);
    GXS_LoadBG0Char(tiles, 0, sizeof(tiles));
    GXS_LoadBG0Scr(map, 0, sizeof(map));
    GXS_LoadBGPltt(bgPltt, 0, sizeof(bgPltt));
    GXS_SetOBJVRamModeChar(GX_OBJVRAMMODE_CHAR_1D_32K);
    MakeTile4(objTiles, 1);
    MakeTile4(objTiles + 32, 1);
    GXS_LoadOBJ(objTiles, 0, sizeof(objTiles));
    GXS_LoadOBJPltt(objPltt, 0, sizeof(objPltt));
    MI_CpuFillFast(oam, 0x0200, sizeof(oam));   /* all hidden */
    /* a 16x8 OBJ at (40, 200): past the DS's screen */
    G2_SetOBJAttr(&oam[0], 40, 200, 0, GX_OAM_MODE_NORMAL, FALSE, GX_OAM_EFFECT_NONE,
                  GX_OAM_SHAPE_16x8, GX_OAM_COLORMODE_16, 0, 0, 0);
    DC_FlushRange(oam, sizeof(oam));
    GXS_LoadOAM(oam, 0, sizeof(oam));
    GXS_SetVisiblePlane(GX_PLANEMASK_BG0 | GX_PLANEMASK_OBJ);

    /* The DS's screen: line 191 the last written. */
    for (i = 0; i < 256 * 256; i++) {
        under[i] = 0x1234;
    }
    memset(&split, 0, sizeof(split));
    NitroPort_Render2DSplit(1, under, &split);
    CHECK_PX(under, 3, 100, RED);
    CHECK_PX(under, 3, 191, RED);
    CHECK_PX(under, 3, 192, 0x1234);

    /* Tall: 248 lines, the map's rows 24-30 and the OBJ below line 191. */
    memset(&split, 0, sizeof(split));
    split.height = 248;
    NitroPort_Render2DSplit(1, under, &split);
    CHECK_PX(under, 3, 100, RED);
    CHECK_PX(under, 3, 191, RED);
    CHECK_PX(under, 3, 195, BLUE);      /* the map's row 24 */
    CHECK_PX(under, 0, 192, GREEN);     /* (its tile's top-left) */
    CHECK_PX(under, 42, 202, GREEN);    /* the OBJ */
    CHECK_PX(under, 60, 202, BLUE);
    CHECK_PX(under, 3, 247, BLUE);
    CHECK_PX(under, 3, 248, 0x1234);    /* nothing past it */

    /* Scrolled down 16: line 180 is the map's row 196, blue. */
    G2S_SetBG0Offset(0, 16);
    NitroPort_Render2DSplit(1, under, &split);
    CHECK_PX(under, 3, 170, RED);
    CHECK_PX(under, 3, 180, BLUE);
    G2S_SetBG0Offset(0, 0);

    /* Too tall, or wider than the DS's: the DS's 192. */
    for (i = 0; i < 256 * 256; i++) {
        under[i] = 0x1234;
    }
    split.height = 300;
    NitroPort_Render2DSplit(1, under, &split);
    CHECK_PX(under, 3, 191, RED);
    CHECK_PX(under, 3, 192, 0x1234);
}

static void test_engines_on_two_threads(void)
{
    static u16 refA[256 * 192], refB[256 * 192];
    int n, differ = 0;

    for (n = 0; n < 20; n++) {
        pthread_t a, b;

        RandomDisplay();
        Put32(0, 0x10011F10u);
        Put32(0x1000, 0x10011F10u);
        Put16(0x304, 0x0203);   /* engine A on the lower screen: B is the top */
        Ref_RenderScreens(refB, refA);
        pthread_create(&a, NULL, DrawEngineThread, (void *)(intptr_t)0);
        pthread_create(&b, NULL, DrawEngineThread, (void *)(intptr_t)1);
        pthread_join(a, NULL);
        pthread_join(b, NULL);
        if (memcmp(sThreadOut[0], refA, sizeof(refA)) != 0 ||
            memcmp(sThreadOut[1], refB, sizeof(refB)) != 0) {
            differ++;
        }
    }
    CHECK(differ == 0);
}

/* test_render --bench: how long a busy frame (both screens, four BGs, many
 * OBJs, blending) takes, with the old renderer and the new one. */
static double Now(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void BenchScene(int busy)
{
    int i, k;

    sSeed = 7;
    RandomDisplay();
    Put16(0x304, 0x8203);
    NitroPort_IoReg[0x244] = 0;            /* no extended palettes */
    for (i = 0; i < 2; i++) {
        u32 io = i * 0x1000;
        u8 *oam = NitroPort_Oam + i * 0x400;

        Put16(io + 8, 0x0000);
        Put16(io + 10, 0x0101);
        Put16(io + 12, 0x0202);
        Put16(io + 14, 0x0303);
        Put16(io + 0x6C, 0);
        if (busy) {
            /* mode 0, BG0-3 of random graphics, OBJ 1D, everything blended */
            Put32(io, 0x10011F10u);
            Put16(io + 0x50, 0x3F41);
            continue;
        }
        /* As the game's screens mostly are: an opaque background (BG3),
         * a half-empty layer over it (BG2), a mostly empty text window (BG1),
         * twenty 32x32 OBJs, no effects. */
        Put32(io, 0x00011E10u);
        Put16(io + 0x50, 0);
        Put16(io + 14, 0x1C03);            /* BG3: map at 0xE000, chars at 0 */
        Put16(io + 12, 0x1A06);            /* BG2: map at 0xD000, chars at 0x4000 */
        Put16(io + 10, 0x1809);            /* BG1: map at 0xC000, chars at 0x8000 */
        {
            u8 *vram = i == 0 ? NitroPort_BgVram : NitroPort_DbBgVram;

            for (k = 0; k < 0x4000; k++) {
                vram[k] |= 0x11;                       /* BG3's chars: no 0s */
                if ((k / 32) % 2) {
                    vram[0x4000 + k] = 0;              /* BG2: every other tile empty */
                }
                vram[0x8000 + k] = (k / 32) % 8 ? 0 : vram[0x8000 + k];  /* BG1: 1 in 8 */
            }
            for (k = 0; k < 0x800; k += 2) {           /* maps: tiles 0-511, no flips */
                u16 t = (u16)((k / 2) & 0x1FF);

                memcpy(vram + 0xE000 + k, &t, 2);
                memcpy(vram + 0xD000 + k, &t, 2);
                memcpy(vram + 0xC000 + k, &t, 2);
            }
        }
        for (k = 0; k < 128; k++) {
            u16 a0 = k < 20 ? (u16)(0x0000 | ((k * 9) % 180)) : 0x0200;  /* square, 4 bpp */
            u16 a1 = (u16)(0x8000 | ((k * 37) % 240));                   /* 32x32 */
            u16 a2 = (u16)(k * 16);

            memcpy(oam + k * 8, &a0, 2);
            memcpy(oam + k * 8 + 2, &a1, 2);
            memcpy(oam + k * 8 + 4, &a2, 2);
        }
    }
}

static void Bench(int only)
{
    static u16 top[256 * 192], bottom[256 * 192];
    int scene, which, i;

    for (scene = 0; scene < 2; scene++) {
        if (only >= 0 && scene != only) {
            continue;
        }
        BenchScene(scene);
        for (which = 0; which < 2; which++) {
            double start = Now();

            for (i = 0; i < 120; i++) {
                if (which == 0) {
                    Ref_RenderScreens(top, bottom);
                } else {
                    NitroPort_RenderScreens(top, bottom);
                }
            }
            printf("%s scene, %s renderer: %.2f ms a frame\n", scene ? "busy" : "typical",
                   which == 0 ? "old" : "new", (Now() - start) * 1000.0 / 120);
        }
    }
}

int main(int argc, char **argv)
{
    OS_Init();
    if (argc > 1 && strcmp(argv[1], "--bench") == 0) {
        Bench(argc > 2 ? atoi(argv[2]) : -1);
        return 0;
    }

    test_backdrop_and_power();
    test_unchanged_screen();
    test_3d_acknowledge_unchanged();
    test_screen_follows_3d();
    test_text_bg();
    test_8bpp_ext_palette();
    test_objs();
    test_smooth_objs();
    test_blend_and_window();
    test_3d_blends_with_layer_behind();
    test_bitmap_bg();
    test_affine_bg();
    test_obj_8bpp_ext();
    test_matches_reference();
    test_split_layers();
    test_wide_canvas();
    test_wide_art();
    test_wide_art_shared();
    test_wide_art_split_bg();
    test_line_regs();
    test_wide_art_objs();
    test_wide_art_places();
    test_wide_art_sliding();
    test_wide_window_edges();
    test_bg_fine_scroll();
    test_window_circle();
    test_window_rows();
    test_bg_rows();
    test_band_objs();
    test_text_box_objs();
    test_wide_map_past_edges();
    test_gpu_bg();
    test_gpu_sign();
    test_obj_vram_check();
    test_obj_vram_check_tiles();
    test_vram_written_while_drawing();
    test_gpu_objs();
    test_tall_field();
    test_stretch_squeeze();
    test_gpu_spans();
    test_stretch_weather_and_flash();
    test_wide_framed_windows();
    test_wide_splits();
    test_wide_parts();
    test_tall_picture();
    test_engines_on_two_threads();

    printf("2D renderer: %d checks, %d failed\n", sChecks, sFailures);
    return sFailures == 0 ? 0 : 1;
}
