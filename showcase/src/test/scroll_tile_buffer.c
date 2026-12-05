/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "test/scroll_tile_buffer.h"
#include <stdio.h>
#include <ace/macros.h>
#include <ace/managers/blit.h>
#include <ace/managers/bob.h>
#include <ace/managers/copper.h>
#include <ace/managers/key.h>
#include <ace/managers/system.h>
#include <ace/managers/viewport/simplebuffer.h>
#include <ace/managers/viewport/tilebuffer.h>
#include <ace/utils/bitmap.h>
#include <ace/utils/chunky.h>
#include <ace/utils/font.h>
#include "game.h"

#define TILE_SIZE 16
#define TILE_SHIFT 4
#define TILE_COUNT 8
#define MAP_TILES_X 96
#define MAP_TILES_Y 96
#define HUD_HEIGHT 32
#define BOB_COUNT 7
#define VAR_WIDTH_BOB_A 5 // Changes width, drawn into buffer 0
#define VAR_WIDTH_BOB_B 6 // Same for buffer 1, as undraw uses the bob's own size

typedef struct tIntroStep {
	BYTE bDx;
	BYTE bDy;
	UBYTE ubFrames;
} tIntroStep;

// Scroll right while the top row is still being drawn, then scroll up to show
// it. Double buffering draws a frame later, so its steps are longer.
static const tIntroStep s_pIntroSingleBuf[] = {
	{0,  0,  8},
	{2, -2,  2},
	{2,  2,  1},
	{2,  0, 55},
	{2, -2, 67},
	{0,  0,  0},
};

static const tIntroStep s_pIntroDblBuf[] = {
	{0,  0,  8},
	{2, -2,  3},
	{2,  2,  2},
	{2,  0, 60},
	{2, -2, 67},
	{0,  0,  0},
};

typedef struct tAutoMove {
	BYTE bDx;
	BYTE bDy;
	BYTE bPulseDx;
	BYTE bPulseDy;
	BYTE bAimStep;
} tAutoMove;

// Each move lasts two seconds. The pulse is added every other tenth of
// a second. Moves with an aim step follow a player aiming in a circle.
static const tAutoMove s_pAutoMoves[] = {
	// dx, dy, pulse dx, pulse dy, aim step
	{ 1,  0,  0,  0,  0}, // right
	{ 0,  1,  0,  0,  0}, // down
	{-1,  0,  0,  0,  0}, // left
	{ 0, -1,  0,  0,  0}, // up
	{-1,  0,  0, -1,  0}, // left, pulsing up
	{ 0, -1,  1,  0,  0}, // up, pulsing right
	{ 1,  0,  0,  1,  0}, // right, pulsing down
	{ 0,  1, -1,  0,  0}, // down, pulsing left
	{ 0,  0,  0,  0,  1}, // spin in place
	{ 0,  0,  0,  0, -1}, // spin in place the other way
	{ 1,  0,  0,  0,  1}, // spin while moving right
	{ 0,  1,  0,  0,  1}, // spin while moving down
	{-1,  0,  0,  0,  1}, // spin while moving left
	{ 0, -1,  0,  0,  1}, // spin while moving up
	{ 1,  1,  0,  0,  1}, // spin while moving down-right
	{-1,  1,  0,  0,  1}, // spin while moving down-left
	{-1, -1,  0,  0,  1}, // spin while moving up-left
	{ 1, -1,  0,  0,  1}, // spin while moving up-right
};

#define SIM_PLAYER_FAST_SPEED_FP 768
#define SIM_AIM_RADIUS 72

static const WORD s_pSinTable[64] = {
	0, 25, 50, 74, 98, 120, 142, 162,
	180, 197, 212, 225, 236, 244, 250, 254,
	256, 254, 250, 244, 236, 225, 212, 197,
	180, 162, 142, 120, 98, 74, 50, 25,
	0, -25, -50, -74, -98, -120, -142, -162,
	-180, -197, -212, -225, -236, -244, -250, -254,
	-256, -254, -250, -244, -236, -225, -212, -197,
	-180, -162, -142, -120, -98, -74, -50, -25
};

typedef struct _tDiagBob {
	tBob sBob;
	tBitMap *pFrame;
	tBitMap *pMask;
	WORD wScreenX;
	WORD wScreenY;
	WORD wDx;
	WORD wDy;
	UWORD uwSize;
} tDiagBob;

static tView *s_pView;
static tVPort *s_pHudVPort;
static tVPort *s_pTileVPort;
static tSimpleBufferManager *s_pHudBuffer;
static tTileBufferManager *s_pTileBuffer;
static tBitMap *s_pTileset;
static tFont *s_pFont;
static tTextBitMap *s_pTextBitMap;
#ifdef ACE_USE_AGA_FEATURES
static UBYTE s_ubBpp = 6;
static UBYTE s_ubFmode = 1;
#else
static UBYTE s_ubBpp = 5;
static UBYTE s_ubFmode = 0;
#endif
static UBYTE s_isBobsEnabled = 1;
static UBYTE s_isDblBuf = 1;
static UBYTE s_isManualMove = 0;
static const tIntroStep *s_pIntroStep;
static UBYTE s_ubIntroStepFrame;
static ULONG s_ulAutoFrame;
static LONG s_lSimPlayerX;
static LONG s_lSimPlayerY;
static UBYTE s_ubSimAimAngle;
static tDiagBob s_pBobs[BOB_COUNT];
static UBYTE s_isVarWidthBobWide;
static UBYTE s_ubVarWidthBobFrames;

static void initAutoMoveState(void) {
	s_lSimPlayerX = (LONG)s_pTileBuffer->pCamera->uPos.uwX << 8;
	s_lSimPlayerY = (LONG)s_pTileBuffer->pCamera->uPos.uwY << 8;
	s_ubSimAimAngle = 0;
}

// Each family has a shadow, a fill colour and a highlight.
static const ULONG s_pTilePalette[3][TILE_COUNT] = {
	{0x133247, 0x501C1A, 0x103F35, 0x4C3313, 0x332455, 0x343B17, 0x4E193B, 0x192947},
	{0x236A91, 0xAD4031, 0x197D61, 0xA56A18, 0x6B46A0, 0x657D2E, 0x9E3D78, 0x37518F},
	{0xA4E8FF, 0xFFD6A0, 0x9FF7C8, 0xFFF0A8, 0xE2C7FF, 0xE4F6A0, 0xFFC5DF, 0xCBD9FF},
};

static UBYTE getTileShadeCount(UWORD uwColorCount, UBYTE ubTile) {
	return (uwColorCount - 2 + TILE_COUNT - 1 - ubTile) / TILE_COUNT;
}

static ULONG mixColor(ULONG ulFrom, ULONG ulTo, UBYTE ubWeight) {
	ULONG ulColor = 0;

	for(UBYTE ubShift = 0; ubShift < 24; ubShift += 8) {
		ULONG ulA = (ulFrom >> ubShift) & 0xFF;
		ULONG ulB = (ulTo >> ubShift) & 0xFF;

		ulColor |= ((ulA * (16 - ubWeight) + ulB * ubWeight) >> 4) << ubShift;
	}
	return ulColor;
}

static ULONG makePaletteColor(UWORD uwIndex, UWORD uwColorCount) {
	if(uwIndex == 0) {
		return 0;
	}
	if(uwIndex == uwColorCount - 1) {
		return 0xFFFFFF;
	}
	if(uwColorCount == 4) {
		return s_pTilePalette[1][uwIndex == 1 ? 2 : 1];
	}
	if(uwColorCount <= 16) {
		return uwIndex <= TILE_COUNT ? s_pTilePalette[1][uwIndex - 1] : s_pTilePalette[2][uwIndex - 1 - TILE_COUNT];
	}

	UBYTE ubTile = (uwIndex - 1) % TILE_COUNT;
	UBYTE ubShade = (uwIndex - 1) / TILE_COUNT;
	UBYTE ubTone = (ubShade * 32) / (getTileShadeCount(uwColorCount, ubTile) - 1);

	if(ubTone < 16) {
		return mixColor(s_pTilePalette[0][ubTile], s_pTilePalette[1][ubTile], ubTone);
	}
	return mixColor(s_pTilePalette[1][ubTile], s_pTilePalette[2][ubTile], ubTone - 16);
}

static void setupPalette(void) {
	UWORD uwColorCount = 1 << s_ubBpp;

	for(UWORD i = 0; i < uwColorCount; ++i) {
		ULONG ulColor = makePaletteColor(i, uwColorCount);

#ifdef ACE_USE_AGA_FEATURES
		if(s_ubBpp > 5) {
			((ULONG *)s_pHudVPort->pPalette)[i] = ulColor;
			continue;
		}
#endif
		s_pHudVPort->pPalette[i] = ((ulColor >> 12) & 0xF00) | ((ulColor >> 8) & 0x0F0) | ((ulColor >> 4) & 0x00F);
	}
}

static void drawHeaderLine(UWORD uwY, const char *szText, UBYTE ubTextColor) {
	fontDrawStr(
		s_pFont, s_pHudBuffer->pBack, 4, uwY,
		szText, ubTextColor, FONT_LEFT | FONT_TOP, s_pTextBitMap
	);
}

static void drawHeader(void) {
	char szLine[96];
	UBYTE ubTextColor = (1 << s_ubBpp) - 1;

	blitRect(
		s_pHudBuffer->pBack, 0, 0,
		s_pHudBuffer->uBfrBounds.uwX, s_pHudBuffer->uBfrBounds.uwY, 0
	);
	sprintf(
		szLine, "TILEBUFFER %s BPP:%u FMODE:%u BOBS:%s DBLBUF:%s",
		s_isManualMove ? "MANUAL" : "AUTO",
		s_ubBpp, s_ubFmode,
		s_isBobsEnabled ? "ON" : "OFF",
		s_isDblBuf ? "ON" : "OFF"
	);
	drawHeaderLine(4, szLine, ubTextColor);
	drawHeaderLine(14, "SPACE:auto/manual WSAD:move ESC:menu", ubTextColor);
#ifdef ACE_USE_AGA_FEATURES
	if(s_ubBpp > 5) {
		drawHeaderLine(24, "2-8:bpp Z/X/C/V:fmode 0/1/2/3 B:bobs D:dblbuf", ubTextColor);
	}
	else {
		drawHeaderLine(24, "2-8:bpp B:bobs D:dblbuf", ubTextColor);
	}
#else
	drawHeaderLine(24, "2-5:bpp B:bobs D:dblbuf", ubTextColor);
#endif
}

static const UBYTE s_pTileMotifs[TILE_COUNT][8] = {
	{0x18, 0x3C, 0x7E, 0xFF, 0xFF, 0x7E, 0x3C, 0x18},
	{0x18, 0x18, 0x18, 0xFF, 0xFF, 0x18, 0x18, 0x18},
	{0xC0, 0x60, 0x30, 0x18, 0x0C, 0x06, 0x03, 0x01},
	{0x00, 0x66, 0x66, 0x00, 0x00, 0x66, 0x66, 0x00},
	{0x3C, 0x66, 0xC3, 0x81, 0x81, 0xC3, 0x66, 0x3C},
	{0x18, 0x3C, 0x66, 0xC3, 0x18, 0x3C, 0x66, 0xC3},
	{0xCC, 0xCC, 0x33, 0x33, 0xCC, 0xCC, 0x33, 0x33},
	{0x00, 0x7E, 0x7E, 0x00, 0x00, 0x7E, 0x7E, 0x00},
};

static UBYTE getTileColor(UBYTE ubTile, UBYTE ubTone, UWORD uwColorCount) {
	if(uwColorCount < 32) {
		if(ubTone < 4) {
			return 0;
		}
		if(ubTone >= 24) {
			return uwColorCount == 16 && ubTile < 6 ? TILE_COUNT + ubTile + 1 : uwColorCount - 1;
		}
		return ubTile % MIN(TILE_COUNT, uwColorCount - 2) + 1;
	}

	UBYTE ubLastShade = getTileShadeCount(uwColorCount, ubTile) - 1;
	UBYTE ubShade = (ubTone * ubLastShade + 16) >> 5;

	return 1 + ubTile + ubShade * TILE_COUNT;
}

static void drawTile(UBYTE ubTile) {
	UWORD uwColorCount = 1 << s_ubBpp;
	UBYTE pColors[33];
	UBYTE pRow[TILE_SIZE];

	for(UBYTE ubTone = 0; ubTone < sizeof(pColors); ++ubTone) {
		pColors[ubTone] = getTileColor(ubTile, ubTone, uwColorCount);
	}
	for(UBYTE y = 0; y < TILE_SIZE; ++y) {
		UBYTE ubMotif = y >= 4 && y < 12 ? s_pTileMotifs[ubTile][y - 4] : 0;

		for(UBYTE x = 0; x < TILE_SIZE; ++x) {
			UBYTE ubTone;

			if(x == 0 || y == 0 || x == TILE_SIZE - 1 || y == TILE_SIZE - 1) {
				ubTone = x == 0 || y == 0 ? 3 : 0;
			}
			else if(x >= 4 && x < 12 && (ubMotif & (0x80 >> (x - 4)))) {
				ubTone = 24 + y - 4;
			}
			else {
				ubTone = 4 + ((28 - x - y) * 19) / 26;
			}
			pRow[x] = pColors[ubTone];
		}
		chunkyToPlanar16(pRow, 0, ubTile * TILE_SIZE + y, s_pTileset);
	}
}

static void createTileset(void) {
	s_pTileset = bitmapCreate(
		TILE_SIZE, TILE_SIZE * TILE_COUNT, s_ubBpp,
		BMF_CLEAR | BMF_INTERLEAVED
	);

	for(UBYTE i = 0; i < TILE_COUNT; ++i) {
		drawTile(i);
	}
}

static void fillTileMap(void) {
	for(UWORD x = 0; x < MAP_TILES_X; ++x) {
		for(UWORD y = 0; y < MAP_TILES_Y; ++y) {
			s_pTileBuffer->pTileData[x][y] = (x + y * 3 + ((x ^ y) & 3)) % TILE_COUNT;
		}
	}
}

static UBYTE getBobColor(UBYTE ubSeed) {
	UBYTE ubMaxColor = (1 << s_ubBpp) - 1;
	UBYTE ubFirstBobColor = ubMaxColor / 2 + 1;
	UBYTE ubBobColorCount = ubMaxColor - ubFirstBobColor;

	if(s_ubBpp == 2) {
		return ubSeed % 2 ? 3 : 2;
	}

	return ubFirstBobColor + (ubSeed % ubBobColorCount);
}

static void drawBobFrame(tDiagBob *pBob, UBYTE ubSeed) {
	UWORD uwSize = pBob->uwSize;
	UWORD uwSourceHeight = uwSize + 1;
	UBYTE ubColorA = getBobColor(ubSeed);
	UBYTE ubColorB = getBobColor(ubSeed + 3);
	UBYTE ubColorC = getBobColor(ubSeed + 7);
	UBYTE ubMaskColor = (1 << s_ubBpp) - 1;

	blitRect(pBob->pFrame, 0, 0, uwSize, uwSourceHeight, 0);
	blitRect(pBob->pMask, 0, 0, uwSize, uwSourceHeight, ubMaskColor);
	blitRect(pBob->pFrame, 0, 0, uwSize, uwSize, ubColorA);
	blitRect(pBob->pFrame, 0, 0, uwSize, 1, ubColorC);
	blitRect(pBob->pFrame, 0, uwSize - 1, uwSize, 1, ubColorC);
	blitRect(pBob->pFrame, 0, 0, 1, uwSize, ubColorC);
	blitRect(pBob->pFrame, uwSize - 1, 0, 1, uwSize, ubColorC);

	if(uwSize == 16) {
		blitLine(pBob->pFrame, 3, 3, 12, 12, ubColorB, 0xFFFF, 0);
		blitLine(pBob->pFrame, 12, 3, 3, 12, ubColorB, 0xFFFF, 0);
	}
	else {
		blitRect(pBob->pFrame, 8, 8, 16, 16, ubColorB);
		blitLine(pBob->pFrame, 4, 4, 27, 27, ubColorC, 0xFFFF, 0);
		blitLine(pBob->pFrame, 27, 4, 4, 27, ubColorC, 0xFFFF, 0);
	}
}

static void initDiagBob(
	UBYTE ubIndex, UWORD uwSize, WORD wX, WORD wY, WORD wDx, WORD wDy
) {
	tDiagBob *pBob = &s_pBobs[ubIndex];

	pBob->uwSize = uwSize;
	pBob->wScreenX = wX;
	pBob->wScreenY = wY;
	pBob->wDx = wDx;
	pBob->wDy = wDy;
	pBob->pFrame = bitmapCreate(uwSize, uwSize + 1, s_ubBpp, BMF_CLEAR | BMF_INTERLEAVED);
	pBob->pMask = bitmapCreate(uwSize, uwSize + 1, s_ubBpp, BMF_CLEAR | BMF_INTERLEAVED);
	drawBobFrame(pBob, ubIndex * 5 + 1);

	bobInit(
		&pBob->sBob, uwSize, uwSize, 1,
		bobCalcFrameAddress(pBob->pFrame, 0),
		bobCalcFrameAddress(pBob->pMask, 0),
		wX, wY
	);
}

static void createBobs(void) {
	s_isVarWidthBobWide = 0;
	s_ubVarWidthBobFrames = 0;

	bobManagerCreate(
		s_pTileBuffer->pScroll->pFront,
		s_pTileBuffer->pScroll->pBack,
		s_pTileBuffer->pScroll->uwBmAvailHeight
	);

	initDiagBob(0, 16, 24, 24, 1, 0);
	initDiagBob(1, 16, 96, 48, 0, 1);
	initDiagBob(2, 16, 168, 72, 1, 1);
	initDiagBob(3, 16, 248, 104, -1, 1);
	initDiagBob(4, 32, 128, 132, 1, -1);
	initDiagBob(VAR_WIDTH_BOB_A, 32, 64, 32, -1, 1); // wide frame to fit background buffer
	initDiagBob(VAR_WIDTH_BOB_B, 32, 64, 32, -1, 1);
	
	bobReallocateBuffers();
	bobDiscardUndraw();
}

static void destroyBobs(void) {
	bobManagerDestroy();
	for(UBYTE i = 0; i < BOB_COUNT; ++i) {
		bitmapDestroy(s_pBobs[i].pFrame);
		bitmapDestroy(s_pBobs[i].pMask);
		s_pBobs[i].pFrame = 0;
		s_pBobs[i].pMask = 0;
	}
}

static void updateBobPositions(void) {
	UWORD uwMaxX = s_pTileVPort->uwWidth;
	UWORD uwMaxY = s_pTileVPort->uwHeight;
	UWORD uwCameraX = s_pTileBuffer->pCamera->uPos.uwX;
	UWORD uwCameraY = s_pTileBuffer->pCamera->uPos.uwY;

	for(UBYTE i = 0; i < BOB_COUNT; ++i) {
		tDiagBob *pBob = &s_pBobs[i];
		WORD wMaxX = uwMaxX - pBob->uwSize;
		WORD wMaxY = uwMaxY - pBob->uwSize;

		pBob->wScreenX += pBob->wDx;
		pBob->wScreenY += pBob->wDy;
		if(pBob->wScreenX <= 0 || pBob->wScreenX >= wMaxX) {
			pBob->wDx = -pBob->wDx;
			pBob->wScreenX += pBob->wDx;
		}
		if(pBob->wScreenY <= 0 || pBob->wScreenY >= wMaxY) {
			pBob->wDy = -pBob->wDy;
			pBob->wScreenY += pBob->wDy;
		}

		pBob->sBob.sPos.uwX = uwCameraX + pBob->wScreenX;
		pBob->sBob.sPos.uwY = uwCameraY + pBob->wScreenY;
	}
}

static void pushVarWidthBob(void) {
	UBYTE ubBob = bobGetCurrentBufferIndex() == 1 ? VAR_WIDTH_BOB_B : VAR_WIDTH_BOB_A;
	tBob *pBob = &s_pBobs[ubBob].sBob;

	if(++s_ubVarWidthBobFrames == 25) {
		s_ubVarWidthBobFrames = 0;
		s_isVarWidthBobWide = !s_isVarWidthBobWide;
	}

	tDiagBob *pFrameBob = s_isVarWidthBobWide ? &s_pBobs[VAR_WIDTH_BOB_A] : &s_pBobs[0]; // bob 0 is a narrow one

	bobSetWidth(pBob, pFrameBob->uwSize);
	bobSetHeight(pBob, pFrameBob->uwSize);
	bobSetFrame(pBob, bobCalcFrameAddress(pFrameBob->pFrame, 0), bobCalcFrameAddress(pFrameBob->pMask, 0));
	bobPush(pBob);
}

static void processScrollTileBuffer(void) {
	bobSetCurrentBuffer(s_pTileBuffer->pScroll->pBack);
	bobBegin(s_pTileBuffer->pScroll->pBack);
	tileBufferProcess(s_pTileBuffer);
	if(s_isBobsEnabled) {
		updateBobPositions();
		for(UBYTE i = 0; i < VAR_WIDTH_BOB_A; ++i) {
			bobPush(&s_pBobs[i].sBob);
		}
		pushVarWidthBob();
	}
	bobPushingDone();
	bobEnd();
	scrollBufferProcess(s_pTileBuffer->pScroll);
	cameraProcess(s_pTileBuffer->pCamera);
}

static void createView(void) {
#ifdef ACE_USE_AGA_FEATURES
	UBYTE isAga = s_ubBpp > 5;
	UBYTE ubFmode = isAga ? s_ubFmode : 0;
#endif
	s_pView = viewCreate(0,
		TAG_VIEW_GLOBAL_PALETTE, 1,
		TAG_VIEW_GLOBAL_BPP, 1,
		TAG_END);
	s_pHudVPort = vPortCreate(0,
		TAG_VPORT_VIEW, s_pView,
		TAG_VPORT_HEIGHT, HUD_HEIGHT,
		TAG_VPORT_BPP, s_ubBpp,
#ifdef ACE_USE_AGA_FEATURES
		TAG_VPORT_USES_AGA, isAga,
		TAG_VPORT_FMODE, ubFmode,
#endif
		TAG_END);
	s_pTileVPort = vPortCreate(0,
		TAG_VPORT_VIEW, s_pView,
		TAG_VPORT_BPP, s_ubBpp,
#ifdef ACE_USE_AGA_FEATURES
		TAG_VPORT_USES_AGA, isAga,
		TAG_VPORT_FMODE, ubFmode,
#endif
		TAG_END);

	s_pHudBuffer = simpleBufferCreate(0,
		TAG_SIMPLEBUFFER_VPORT, s_pHudVPort,
		TAG_SIMPLEBUFFER_BITMAP_FLAGS, BMF_CLEAR | BMF_INTERLEAVED,
	TAG_END);

	createTileset();
	s_pTileBuffer = tileBufferCreate(0,
		TAG_TILEBUFFER_VPORT, s_pTileVPort,
		TAG_TILEBUFFER_BITMAP_FLAGS, BMF_CLEAR | BMF_INTERLEAVED,
		TAG_TILEBUFFER_BOUND_TILE_X, MAP_TILES_X,
		TAG_TILEBUFFER_BOUND_TILE_Y, MAP_TILES_Y,
		TAG_TILEBUFFER_TILE_SHIFT, TILE_SHIFT,
		TAG_TILEBUFFER_TILESET, s_pTileset,
		TAG_TILEBUFFER_IS_DBLBUF, s_isDblBuf,
		TAG_TILEBUFFER_REDRAW_QUEUE_LENGTH, 32,
		TAG_TILEBUFFER_MAX_TILESET_SIZE, TILE_COUNT,
	TAG_END);

	s_pIntroStep = s_isDblBuf ? s_pIntroDblBuf : s_pIntroSingleBuf;
	s_ubIntroStepFrame = 0;
	s_isManualMove = 0;
	s_ulAutoFrame = 0;

	setupPalette();
	drawHeader();
	fillTileMap();
	cameraSetCoord(
		s_pTileBuffer->pCamera,
		s_pTileBuffer->pCamera->uMaxPos.uwX / 2,
		s_pTileBuffer->pCamera->uMaxPos.uwY / 2
	);
	tileBufferRedrawAll(s_pTileBuffer);
	createBobs();

	viewLoad(s_pView);
}

static void destroyView(void) {
	viewLoad(0);
	destroyBobs();
	viewDestroy(s_pView);
	bitmapDestroy(s_pTileset);
	s_pView = 0;
	s_pHudVPort = 0;
	s_pTileVPort = 0;
	s_pHudBuffer = 0;
	s_pTileBuffer = 0;
	s_pTileset = 0;
}

static void recreateView(void) {
	destroyView();
	createView();
}

static UBYTE getMaxBpp(void) {
#ifdef ACE_USE_AGA_FEATURES
	return 8;
#else
	return 5;
#endif
}

static UBYTE isIntro(void) {
	return s_pIntroStep->ubFrames != 0;
}

static void handleConfigKeys(void) {
	UBYTE ubMaxBpp = getMaxBpp();
	for(UBYTE ubBpp = 2; ubBpp <= ubMaxBpp; ++ubBpp) {
		if(keyUse(KEY_2 + ubBpp - 2)) {
			if(s_ubBpp != ubBpp) {
				s_ubBpp = ubBpp;
				recreateView();
			}
			break;
		}
	}

#ifdef ACE_USE_AGA_FEATURES
	for(UBYTE ubFmode = 0; ubFmode < 4; ++ubFmode) {
		if(keyUse(KEY_Z + ubFmode) && s_ubBpp > 5 && s_ubFmode != ubFmode) {
			s_ubFmode = ubFmode;
			recreateView();
		}
	}
#endif
	if(!s_isManualMove && keyUse(KEY_D)) {
		s_isDblBuf = !s_isDblBuf;
		recreateView();
	}
	if(keyUse(KEY_B)) {
		s_isBobsEnabled = !s_isBobsEnabled;
		drawHeader();
	}
	if(keyUse(KEY_SPACE)) {
		s_isManualMove = !s_isManualMove;
		initAutoMoveState();
		drawHeader();
	}
}

static void getIntroMove(WORD *pDx, WORD *pDy) {
	*pDx = s_pIntroStep->bDx;
	*pDy = s_pIntroStep->bDy;

	if(++s_ubIntroStepFrame == s_pIntroStep->ubFrames) {
		++s_pIntroStep;
		s_ubIntroStepFrame = 0;
	}
}

static void getAutoMove(WORD *pDx, WORD *pDy) {
	ULONG ulFrame = s_ulAutoFrame++;
	UBYTE ubFreq = systemGetVerticalBlankFrequency();
	ULONG ulStep = ulFrame / (2 * ubFreq);
	const tAutoMove *pMove = &s_pAutoMoves[ulStep % ARRAY_SIZE(s_pAutoMoves)];

	if(!pMove->bAimStep) {
		UBYTE isPulseOn = ((ulFrame / (ubFreq / 10)) & 1) == 0;
		*pDx = 2 * (pMove->bDx + isPulseOn * pMove->bPulseDx);
		*pDy = 2 * (pMove->bDy + isPulseOn * pMove->bPulseDy);
		// Keep the "player" under the camera, so spinning starts from here.
		initAutoMoveState();
		return;
	}

	WORD wSpeed = SIM_PLAYER_FAST_SPEED_FP;
	if(pMove->bDx && pMove->bDy) {
		wSpeed = wSpeed * 7 / 10;
	}

	s_ubSimAimAngle = (s_ubSimAimAngle + pMove->bAimStep) & 63;
	s_lSimPlayerX += pMove->bDx * wSpeed;
	s_lSimPlayerY += pMove->bDy * wSpeed;

	WORD wAimX = (s_pSinTable[(s_ubSimAimAngle + 16) & 63] * SIM_AIM_RADIUS) >> 8;
	WORD wAimY = (s_pSinTable[s_ubSimAimAngle] * SIM_AIM_RADIUS) >> 8;
	WORD wDeltaX = (s_lSimPlayerX >> 8) + wAimX / 2 - s_pTileBuffer->pCamera->uPos.uwX;
	WORD wDeltaY = (s_lSimPlayerY >> 8) + wAimY / 2 - s_pTileBuffer->pCamera->uPos.uwY;

	*pDx = CLAMP(wDeltaX, -4, 4);
	*pDy = CLAMP(wDeltaY, -4, 4);
}

static void getManualMove(WORD *pDx, WORD *pDy) {
	*pDx = 0;
	*pDy = 0;

	if(keyCheck(KEY_A)) {
		*pDx = -2;
	}
	else if(keyCheck(KEY_D)) {
		*pDx = 2;
	}
	if(keyCheck(KEY_W)) {
		*pDy = -2;
	}
	else if(keyCheck(KEY_S)) {
		*pDy = 2;
	}
}

void gsTestDiagScrollTileBufferCreate(void) {
	s_pFont = fontCreateFromPath("data/silkscreen.fnt");
	s_pTextBitMap = fontCreateTextBitMap(336, s_pFont->uwHeight);
	createView();
}

void gsTestDiagScrollTileBufferLoop(void) {
	WORD wDx;
	WORD wDy;

	if(keyUse(KEY_ESCAPE)) {
		stateChange(g_pGameStateManager, &g_pTestStates[TEST_STATE_MENU]);
		return;
	}

	handleConfigKeys();
	// Manual movement pauses the intro and the auto moves; both resume where they stopped.
	if(s_isManualMove) {
		getManualMove(&wDx, &wDy);
	}
	else if(isIntro()) {
		getIntroMove(&wDx, &wDy);
	}
	else {
		getAutoMove(&wDx, &wDy);
	}
	cameraMoveBy(s_pTileBuffer->pCamera, wDx, wDy);
	processScrollTileBuffer();
	copProcessBlocks();
	vPortWaitForEnd(s_pTileVPort);
}

void gsTestDiagScrollTileBufferDestroy(void) {
	destroyView();
	fontDestroyTextBitMap(s_pTextBitMap);
	fontDestroy(s_pFont);
}
