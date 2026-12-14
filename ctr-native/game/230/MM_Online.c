// CTR-NX online: pantallas de ONLINE dentro del menú principal, dibujadas por el propio juego.
//
// Se usa lo que el juego ya tiene cargado del disco del usuario: su fuente (DecalFont), sus recuadros de menú
// (RECTMENU_DrawInnerRect y la barra de selección), los retratos de personaje de la selección de personaje
// (MetaDataCharacters[].iconID) y las miniaturas de las pistas (mm_arcadeTracks[].videoThumbnail). Detrás sigue la
// escena 3D del título. No hay applets del sistema (el teclado de la consola colgaba el juego): los nombres y las claves
// se escriben con un teclado de letras propio, al estilo de la tabla de récords.
//
// El menú principal queda con ONLY_DRAW_TITLE | INVISIBLE (sin filas ni entrada) y MM_MenuProc_Main llama a
// MM_Online_Update en cada imagen. La red la lleva platform/switch/nx_online.cpp en otro hilo (nx_online_game.h).

#include "../../platform/switch/nx_online_game.h"

enum
{
	MMO_HOME,
	MMO_SEARCH,
	MMO_ROOMS,
	MMO_FORM, // crear sala o ajustes del anfitrión
	MMO_ROOM,
	MMO_KEYBOARD,
};

enum
{
	MMO_KB_NAME,
	MMO_KB_ROOM_NAME,
	MMO_KB_ROOM_PASS,
	MMO_KB_JOIN_PASS,
};

enum
{
	MMO_NAME_MAX = 12,
	MMO_ROOM_NAME_MAX = 14,
	MMO_PASS_MAX = 12,
	MMO_ROOM_ROWS = 10, // filas visibles en la lista de salas
	MMO_TOAST_FRAMES = 150,
};

static struct NxOnView mmo_view;
static s32 mmo_open;
static s32 mmo_screen;
static s32 mmo_frame;
static s32 mmo_skip;      // imágenes sin leer botones tras abrir (el botón que eligió ONLINE)
static s32 mmo_english;
static u32 mmo_tap;
static s32 mmo_hold[6];   // arriba, abajo, izquierda, derecha, L1, R1: imágenes pulsado (repetición)
static unsigned mmo_errorSerial;
static char mmo_toast[48];
static s32 mmo_toastFrames;

static s32 mmo_homeSel;
static s32 mmo_roomsSel, mmo_roomsTop;
static s32 mmo_formSel, mmo_formCreate;
static s32 mmo_track, mmo_laps, mmo_maxPlayers;
static char mmo_roomName[MMO_ROOM_NAME_MAX + 1];
static char mmo_password[MMO_PASS_MAX + 1];
static char mmo_joinId[40];
static s32 mmo_joining;
static s32 mmo_confirmLeave;
static s32 mmo_raceNotice;

static s32 mmo_kbTarget, mmo_kbReturn, mmo_kbRow, mmo_kbCol, mmo_kbMax;
static char mmo_kbText[24];

static const char *const mmo_kbRows[4] = {"ABCDEFGHIJ", "KLMNOPQRST", "UVWXYZ0123", "456789-._?"};

static const char *MMO_T(const char *es, const char *en) { return mmo_english ? en : es; }

// ------------------------------------------------------------------------------------------------ texto
// La fuente del juego solo tiene A-Z, 0-9 y unos pocos signos: lo demás se cambia (vocales con tilde, eñe) o se quita.
// '@', '[', '^' y '*' son los botones del mando, así que tampoco pasan.
static void MMO_Clean(char *dst, const char *src, s32 maxChars)
{
	static const char latin1[64 + 1] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPSAAAAAAACEEEEIIIIDNOOOOO/OUUUUYPY";
	s32 n = 0;
	const u8 *s = (const u8 *)src;
	while (*s && n < maxChars)
	{
		u8 c = *s++;
		if (c >= 0x80)
		{
			if (c == 0xC3 && *s >= 0x80 && *s < 0xC0)
			{
				c = (u8)latin1[*s - 0x80];
				s++;
			}
			else
			{
				while (*s >= 0x80 && *s < 0xC0)
					s++;
				continue;
			}
		}
		if (c >= 'a' && c <= 'z')
			c = (u8)(c - 'a' + 'A');
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '.' || c == '\'' || c == '!' || c == '?' ||
		    c == ':' || c == '/' || c == '+' || c == '%' || c == ',' || c == '_' || c == '=')
		{
			dst[n++] = (char)c;
		}
	}
	dst[n] = 0;
}

static void MMO_Text(const char *str, s32 x, s32 y, s16 font, s32 flags)
{
	DecalFont_DrawLine((char *)str, (s16)x, (s16)y, font, (s16)flags);
}

static void MMO_TextClean(const char *str, s32 maxChars, s32 x, s32 y, s16 font, s32 flags)
{
	char buf[40];
	MMO_Clean(buf, str, maxChars < 39 ? maxChars : 39);
	MMO_Text(buf, x, y, font, flags);
}

// ------------------------------------------------------------------------------------------------ dibujo
// El orden de dibujo del PS1 va al revés: lo primero que se manda queda encima. Cada pantalla manda primero el texto,
// luego los retratos, luego la barra de selección y por último los recuadros.
static u32 *MMO_OT(void) { return GAME_TRACKER->backBuffer->otMem.uiOT; }

static void MMO_Box(s32 x, s32 y, s32 w, s32 h, s32 type)
{
	RECT r;
	r.x = (s16)x;
	r.y = (s16)y;
	r.w = (s16)w;
	r.h = (s16)h;
	RECTMENU_DrawInnerRect(&r, (s16)type, MMO_OT());
}

static void MMO_Highlight(s32 x, s32 y, s32 w, s32 h)
{
	RECT r;
	r.x = (s16)x;
	r.y = (s16)y;
	r.w = (s16)w;
	r.h = (s16)h;
	CTR_Box_DrawClearBox(&r, &menuRowHighlight_Normal, 1, MMO_OT(), &GAME_TRACKER->backBuffer->primMem);
}

// Icono del juego escalado para caber en maxW x maxH (nunca más grande que el original).
static void MMO_Icon(struct Icon *icon, s32 x, s32 y, s32 maxW, s32 maxH, s32 transparency)
{
	s32 w, h, scale, scaleH;
	Color c = COLOR_CODE_PACKED_INIT(0x808080);
	if (icon == NULL)
		return;
	w = (s32)icon->texLayout.u1 - (s32)icon->texLayout.u0;
	h = (s32)icon->texLayout.v2 - (s32)icon->texLayout.v0;
	if (w <= 0 || h <= 0)
		return;
	scale = FP(1.0);
	if (w > maxW)
		scale = (maxW * FP(1.0)) / w;
	scaleH = FP(1.0);
	if (h > maxH)
		scaleH = (maxH * FP(1.0)) / h;
	if (scaleH < scale)
		scale = scaleH;
	x += (maxW - ((w * scale) >> 12)) / 2;
	y += (maxH - ((h * scale) >> 12)) / 2;
	RECTMENU_DrawPolyGT4(icon, x, y, &GAME_TRACKER->backBuffer->primMem, MMO_OT(), c, c, c, c, (u8)transparency, (s16)scale);
}

static struct Icon *MMO_CharacterIcon(s32 character)
{
	if (character < 0 || character >= NXON_NUM_CHARACTERS)
		return NULL;
	return GAME_TRACKER->ptrIcons[MetaDataCharacters[character].iconID];
}

static struct Icon *MMO_TrackIcon(s32 track)
{
	if (track < 0 || track >= NXON_NUM_TRACKS)
		return NULL;
	return GAME_TRACKER->ptrIcons[mm_arcadeTracks[track].videoThumbnail];
}

static char *MMO_TrackName(s32 track)
{
	if (track < 0 || track >= NXON_NUM_TRACKS)
		track = 0;
	return lngStrings[metaDataLEV[mm_arcadeTracks[track].levID].name_LNG];
}

static char *MMO_CharacterName(s32 character)
{
	if (character < 0 || character >= NXON_NUM_CHARACTERS)
		character = 0;
	return lngStrings[MetaDataCharacters[character].name_LNG_long];
}

// Colores de la fuente con el nombre de cada corredor, en el mismo orden que los personajes.
static s32 MMO_CharacterColor(s32 character)
{
	if (character < 0 || character >= NXON_NUM_CHARACTERS)
		return WHITE;
	return CRASH_BLUE + character;
}

static void MMO_Hints(const char *line1, const char *line2)
{
	if (line2)
	{
		MMO_Text(line1, 256, 191, FONT_SMALL, JUSTIFY_CENTER | WHITE);
		MMO_Text(line2, 256, 201, FONT_SMALL, JUSTIFY_CENTER | WHITE);
	}
	else
	{
		MMO_Text(line1, 256, 196, FONT_SMALL, JUSTIFY_CENTER | WHITE);
	}
	MMO_Box(16, 188, 480, 24, 0x04);
}

// Panel grande de las pantallas con mucha información (la escena del título se ve oscurecida detrás).
static void MMO_Panel(void) { MMO_Box(8, 6, 492, 180, 0xC0); }

// ------------------------------------------------------------------------------------------------ avisos
static const char *MMO_ErrorText(const char *code)
{
	static const char *const k[][3] = {
	    {"auth", "IDENTIDAD NO VALIDA (ONLINE.INI)", "INVALID IDENTITY (ONLINE.INI)"},
	    {"room_full", "LA SALA ESTA LLENA", "THE ROOM IS FULL"},
	    {"bad_password", "CLAVE INCORRECTA", "WRONG PASSWORD"},
	    {"not_lobby", "LA SALA YA ESTA EN CARRERA", "THAT ROOM IS ALREADY RACING"},
	    {"not_host", "SOLO EL ANFITRION PUEDE", "ONLY THE HOST CAN DO THAT"},
	    {"taken", "ESE PERSONAJE YA ESTA ELEGIDO", "THAT CHARACTER IS TAKEN"},
	    {"not_ready", "FALTAN JUGADORES POR ESTAR LISTOS", "NOT EVERYONE IS READY"},
	    {"few_players", "HACEN FALTA AL MENOS 2 JUGADORES", "AT LEAST 2 PLAYERS ARE NEEDED"},
	    {"bad_value", "VALOR NO VALIDO", "INVALID VALUE"},
	    {"room_gone", "LA SALA YA NO EXISTE", "THE ROOM NO LONGER EXISTS"},
	    {"not_in_room", "YA NO ESTAS EN LA SALA", "YOU ARE NO LONGER IN THE ROOM"},
	    {"offline", "SIN CONEXION CON EL SERVIDOR", "NO CONNECTION TO THE SERVER"},
	    {"no_schema", "FALTA EL ESQUEMA EN SUPABASE", "SCHEMA MISSING ON SUPABASE"},
	    {"bad_key", "CLAVE DE SUPABASE NO VALIDA", "INVALID SUPABASE KEY"},
	};
	u32 i;
	for (i = 0; i < sizeof(k) / sizeof(k[0]); i++)
	{
		if (strcmp(code, k[i][0]) == 0)
			return MMO_T(k[i][1], k[i][2]);
	}
	return MMO_T("ERROR DEL SERVIDOR ONLINE", "ONLINE SERVER ERROR");
}

static void MMO_Toast(const char *text)
{
	MMO_Clean(mmo_toast, text, 36);
	mmo_toastFrames = MMO_TOAST_FRAMES;
}

static void MMO_DrawToast(void)
{
	s32 w;
	if (mmo_toastFrames <= 0)
		return;
	mmo_toastFrames--;
	w = DecalFont_GetLineWidth(mmo_toast, FONT_SMALL) + 24;
	MMO_Text(mmo_toast, 256, 166, FONT_SMALL, JUSTIFY_CENTER | PAPU_YELLOW);
	MMO_Box(256 - w / 2, 161, w, 18, 0xC1);
}

// ------------------------------------------------------------------------------------------------ mando
enum
{
	MMO_CONFIRM = BTN_CROSS_one | BTN_CIRCLE,
	MMO_BACK = BTN_TRIANGLE,
};

static void MMO_ReadPad(void)
{
	static const u32 bits[6] = {BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_L1, BTN_R1};
	struct GamepadBuffer *pad = &g_gamepadsPtr->gamepad[0];
	u32 held = pad->buttonsHeldCurrFrame;
	s32 i;
	mmo_tap = pad->buttonsTapped;
	for (i = 0; i < 6; i++)
	{
		if (held & bits[i])
		{
			mmo_hold[i]++;
			if (mmo_hold[i] > 24 && ((mmo_hold[i] - 24) % 5) == 0)
				mmo_tap |= bits[i];
		}
		else
		{
			mmo_hold[i] = 0;
		}
	}
	if (mmo_skip > 0)
	{
		mmo_skip--;
		mmo_tap = 0;
	}
}

static s32 MMO_Tap(u32 bits) { return (mmo_tap & bits) != 0; }

static void MMO_Sound(s32 id) { OtherFX_Play((u32)id, 1); } // 0 mover, 1 aceptar, 2 volver, 5 no se puede

static s32 MMO_MoveSel(s32 sel, s32 n, u32 prevBit, u32 nextBit)
{
	if (n <= 0)
		return 0;
	if (MMO_Tap(prevBit))
	{
		MMO_Sound(0);
		return (sel + n - 1) % n;
	}
	if (MMO_Tap(nextBit))
	{
		MMO_Sound(0);
		return (sel + 1) % n;
	}
	return sel;
}

// ------------------------------------------------------------------------------------------------ teclado
static void MMO_KeyboardOpen(s32 target, const char *initial, s32 maxChars)
{
	mmo_kbTarget = target;
	mmo_kbReturn = mmo_screen;
	mmo_kbMax = maxChars;
	mmo_kbRow = 0;
	mmo_kbCol = 0;
	MMO_Clean(mmo_kbText, initial, maxChars);
	mmo_screen = MMO_KEYBOARD;
}

static void MMO_KeyboardAccept(void)
{
	s32 n = (s32)strlen(mmo_kbText);
	while (n > 0 && mmo_kbText[n - 1] == ' ')
		mmo_kbText[--n] = 0;
	mmo_screen = mmo_kbReturn;
	switch (mmo_kbTarget)
	{
	case MMO_KB_NAME:
		if (n > 0)
			nxOnline_SetName(mmo_kbText);
		break;
	case MMO_KB_ROOM_NAME:
		if (n > 0)
			strcpy(mmo_roomName, mmo_kbText);
		break;
	case MMO_KB_ROOM_PASS:
		strcpy(mmo_password, mmo_kbText);
		break;
	case MMO_KB_JOIN_PASS:
		if (n == 0)
		{
			MMO_Toast(MMO_ErrorText("bad_password"));
			break;
		}
		nxOnline_Join(mmo_joinId, mmo_kbText);
		mmo_joining = 1;
		mmo_screen = MMO_SEARCH;
		break;
	}
}

static void MMO_KeyboardUpdate(void)
{
	s32 n = (s32)strlen(mmo_kbText);
	if (MMO_Tap(BTN_UP))
	{
		mmo_kbRow = (mmo_kbRow + 4) % 5;
		MMO_Sound(0);
	}
	else if (MMO_Tap(BTN_DOWN))
	{
		mmo_kbRow = (mmo_kbRow + 1) % 5;
		MMO_Sound(0);
	}
	if (mmo_kbRow == 4)
	{
		// Fila de abajo: BORRAR (columnas 0-4) y ACEPTAR (5-9).
		if (MMO_Tap(BTN_LEFT | BTN_RIGHT))
		{
			mmo_kbCol = mmo_kbCol < 5 ? 5 : 0;
			MMO_Sound(0);
		}
	}
	else
	{
		mmo_kbCol = MMO_MoveSel(mmo_kbCol, 10, BTN_LEFT, BTN_RIGHT);
	}
	if (MMO_Tap(MMO_CONFIRM))
	{
		if (mmo_kbRow == 4 && mmo_kbCol >= 5)
		{
			MMO_Sound(1);
			MMO_KeyboardAccept();
			return;
		}
		if (mmo_kbRow == 4)
		{
			if (n > 0)
			{
				mmo_kbText[n - 1] = 0;
				MMO_Sound(2);
			}
		}
		else if (n < mmo_kbMax)
		{
			char c = mmo_kbRows[mmo_kbRow][mmo_kbCol];
			mmo_kbText[n] = c == '_' ? ' ' : c;
			mmo_kbText[n + 1] = 0;
			MMO_Sound(1);
			if (n + 1 == mmo_kbMax)
			{
				mmo_kbRow = 4;
				mmo_kbCol = 5;
			}
		}
		else
		{
			MMO_Sound(5);
		}
	}
	else if (MMO_Tap(BTN_SQUARE_one))
	{
		if (n > 0)
		{
			mmo_kbText[n - 1] = 0;
			MMO_Sound(2);
		}
	}
	else if (MMO_Tap(BTN_START))
	{
		MMO_Sound(1);
		MMO_KeyboardAccept();
	}
	else if (MMO_Tap(MMO_BACK))
	{
		MMO_Sound(2);
		mmo_screen = mmo_kbReturn;
	}
}

static void MMO_KeyboardDraw(void)
{
	static const char *const titles[][2] = {
	    {"TU NOMBRE ONLINE", "YOUR ONLINE NAME"},
	    {"NOMBRE DE LA SALA", "ROOM NAME"},
	    {"CLAVE DE LA SALA", "ROOM PASSWORD"},
	    {"CLAVE DE LA SALA", "ROOM PASSWORD"},
	};
	const s32 gridX = 136, gridY = 76, cellW = 24, cellH = 18;
	char shown[28];
	char one[2] = {0, 0};
	s32 r, c, n;

	MMO_Hints(MMO_T("@ ESCRIBIR  [ BORRAR  ^ VOLVER", "@ TYPE  [ DELETE  ^ BACK"), MMO_T("START ACEPTAR", "START ACCEPT"));
	MMO_Text(MMO_T(titles[mmo_kbTarget][0], titles[mmo_kbTarget][1]), 256, 14, FONT_BIG, JUSTIFY_CENTER | ORANGE);

	n = (s32)strlen(mmo_kbText);
	strcpy(shown, mmo_kbText);
	if (n < mmo_kbMax && ((mmo_frame >> 4) & 1) == 0)
		strcat(shown, "_");
	MMO_Text(shown, 256, 42, FONT_BIG, JUSTIFY_CENTER | WHITE);

	for (r = 0; r < 4; r++)
	{
		for (c = 0; c < 10; c++)
		{
			one[0] = mmo_kbRows[r][c];
			MMO_Text(one, gridX + c * cellW + cellW / 2, gridY + r * cellH + 2, FONT_BIG,
			         JUSTIFY_CENTER | ((r == mmo_kbRow && c == mmo_kbCol) ? WHITE : ORANGE));
		}
	}
	MMO_Text(MMO_T("BORRAR", "DELETE"), gridX + 60, gridY + 4 * cellH + 6, FONT_SMALL, JUSTIFY_CENTER | (mmo_kbRow == 4 && mmo_kbCol < 5 ? WHITE : ORANGE));
	MMO_Text(MMO_T("ACEPTAR", "ACCEPT"), gridX + 180, gridY + 4 * cellH + 6, FONT_SMALL,
	         JUSTIFY_CENTER | (mmo_kbRow == 4 && mmo_kbCol >= 5 ? WHITE : ORANGE));

	if (mmo_kbRow == 4)
		MMO_Highlight(gridX + (mmo_kbCol < 5 ? 0 : 120), gridY + 4 * cellH + 2, 120, 16);
	else
		MMO_Highlight(gridX + mmo_kbCol * cellW, gridY + mmo_kbRow * cellH, cellW, cellH - 1);

	MMO_Box(122, 37, 268, 26, 0xC1);
	MMO_Box(gridX - 12, gridY - 6, 10 * cellW + 24, 5 * cellH + 12, 0xC0);
	MMO_Box(16, 8, 480, 176, 0xC0);
}

// ------------------------------------------------------------------------------------------------ inicio
static s32 MMO_HomeRows(void) { return (mmo_view.phase == NXON_UNCONFIGURED && !mmo_view.demo) ? 4 : 3; }

static void MMO_HomeUpdate(void)
{
	const s32 n = MMO_HomeRows();
	const s32 unconf = mmo_view.phase == NXON_UNCONFIGURED && !mmo_view.demo;
	mmo_homeSel = MMO_MoveSel(mmo_homeSel, n, BTN_UP, BTN_DOWN);
	if (mmo_homeSel >= n)
		mmo_homeSel = 0;
	if (MMO_Tap(MMO_CONFIRM))
	{
		MMO_Sound(1);
		if (mmo_homeSel == 2)
		{
			MMO_KeyboardOpen(MMO_KB_NAME, nxOnline_Name(), MMO_NAME_MAX);
		}
		else if (mmo_homeSel == 3)
		{
			nxOnline_Begin(1);
			mmo_homeSel = 0;
			MMO_Toast(MMO_T("DEMOSTRACION SIN RED", "OFFLINE DEMO"));
		}
		else if (unconf)
		{
			MMO_Toast(MMO_T("FALTA CONFIGURAR ONLINE.INI", "SET UP ONLINE.INI FIRST"));
		}
		else if (mmo_homeSel == 0)
		{
			nxOnline_Quick();
			mmo_joining = 0;
			mmo_screen = MMO_SEARCH;
		}
		else
		{
			mmo_roomsSel = 0;
			mmo_roomsTop = 0;
			nxOnline_Refresh();
			mmo_screen = MMO_ROOMS;
		}
	}
}

static void MMO_HomeDraw(void)
{
	const char *rows[4];
	const s32 n = MMO_HomeRows();
	const s32 rowH = 18;
	s32 i, w = 0, y0, h, cx;
	char name[24];
	const char *status;
	s32 statusColor;

	rows[0] = MMO_T("PARTIDA RAPIDA", "QUICK MATCH");
	rows[1] = MMO_T("SALAS", "LOBBIES");
	rows[2] = MMO_T("CAMBIAR NOMBRE", "CHANGE NAME");
	rows[3] = MMO_T("DEMO SIN RED", "OFFLINE DEMO");
	for (i = 0; i < n; i++)
	{
		s32 lw = DecalFont_GetLineWidth((char *)rows[i], FONT_BIG);
		if (lw > w)
			w = lw;
	}
	w += 28;
	// Del lado derecho, como el menú principal del juego (Crash y el logo siguen a la izquierda).
	cx = 0x180;
	if (cx + w / 2 > 504)
		cx = 504 - w / 2;
	h = n * rowH + 10;
	y0 = 0x6c - h / 2;

	if (mmo_view.demo)
	{
		status = MMO_T("DEMOSTRACION SIN RED", "OFFLINE DEMO");
		statusColor = PAPU_YELLOW;
	}
	else if (mmo_view.phase == NXON_UNCONFIGURED)
	{
		status = MMO_T("SIN SERVIDOR CONFIGURADO", "NO SERVER CONFIGURED");
		statusColor = RED;
	}
	else if (mmo_view.connecting)
	{
		status = MMO_T("CONECTANDO...", "CONNECTING...");
		statusColor = GRAY;
	}
	else if (mmo_view.online)
	{
		status = MMO_T("CONECTADO", "CONNECTED");
		statusColor = LIGHT_GREEN;
	}
	else
	{
		status = MMO_T("SIN CONEXION", "OFFLINE");
		statusColor = RED;
	}

	MMO_Hints(MMO_T("@ ACEPTAR   ^ VOLVER", "@ ACCEPT   ^ BACK"), NULL);
	MMO_Text("ONLINE", cx, y0 - 24, FONT_BIG, JUSTIFY_CENTER | ORANGE);
	for (i = 0; i < n; i++)
		MMO_Text(rows[i], cx, y0 + 6 + i * rowH, FONT_BIG, JUSTIFY_CENTER | (i == mmo_homeSel ? WHITE : ORANGE));
	MMO_Clean(name, nxOnline_Name(), MMO_NAME_MAX);
	MMO_Text(name, cx, y0 + h + 10, FONT_SMALL, JUSTIFY_CENTER | WHITE);
	MMO_Text(status, cx, y0 + h + 20, FONT_SMALL, JUSTIFY_CENTER | statusColor);
	MMO_Highlight(cx - w / 2 + 3, y0 + 5 + mmo_homeSel * rowH, w - 6, rowH - 1);
	MMO_Box(cx - w / 2, y0, w, h, 0);
	MMO_Box(cx - 110, y0 + h + 6, 220, 26, 0xC1);
}

// ------------------------------------------------------------------------------------------------ buscando
static void MMO_SearchUpdate(void)
{
	if (mmo_view.phase == NXON_INROOM)
	{
		mmo_screen = MMO_ROOM;
		mmo_confirmLeave = 0;
		mmo_raceNotice = 0;
		MMO_Sound(1);
		return;
	}
	if (mmo_view.phase != NXON_BUSY)
	{
		mmo_screen = mmo_joining ? MMO_ROOMS : MMO_HOME;
		return;
	}
	if (MMO_Tap(MMO_BACK))
	{
		MMO_Sound(2);
		nxOnline_Leave();
		mmo_screen = mmo_joining ? MMO_ROOMS : MMO_HOME;
		if (mmo_joining)
			nxOnline_Refresh();
	}
}

static void MMO_SearchDraw(void)
{
	static const char *const dots[4] = {"", ".", "..", "..."};
	char line[40];
	strcpy(line, mmo_joining ? MMO_T("ENTRANDO EN LA SALA", "JOINING ROOM") : MMO_T("BUSCANDO SALA", "SEARCHING"));
	strcat(line, dots[(mmo_frame >> 4) & 3]);
	s32 w = DecalFont_GetLineWidth(mmo_joining ? (char *)MMO_T("ENTRANDO EN LA SALA", "JOINING ROOM") : (char *)MMO_T("BUSCANDO SALA", "SEARCHING"),
	                               FONT_BIG);
	MMO_Hints(MMO_T("^ CANCELAR", "^ CANCEL"), NULL);
	MMO_Text(line, 256 - w / 2, 0x64, FONT_BIG, ORANGE);
	MMO_Box(256 - w / 2 - 24, 0x5a, w + 48 + 3 * 17, 30, 0);
}

// ------------------------------------------------------------------------------------------------ lista de salas
static void MMO_FormOpen(s32 create)
{
	mmo_formCreate = create;
	mmo_formSel = 0;
	if (create)
	{
		char name[24];
		MMO_Clean(name, nxOnline_Name(), MMO_ROOM_NAME_MAX);
		strcpy(mmo_roomName, name);
		mmo_password[0] = 0;
		mmo_track = 0;
		mmo_laps = 3;
		mmo_maxPlayers = NXON_MAX_PLAYERS;
	}
	else
	{
		mmo_track = mmo_view.room.track;
		mmo_laps = mmo_view.room.laps;
		mmo_maxPlayers = mmo_view.room.maxPlayers;
	}
	mmo_screen = MMO_FORM;
}

static void MMO_RoomsUpdate(void)
{
	const s32 n = mmo_view.numRooms + 1; // fila 0: crear sala
	mmo_roomsSel = MMO_MoveSel(mmo_roomsSel, n, BTN_UP, BTN_DOWN);
	if (mmo_roomsSel >= n)
		mmo_roomsSel = n - 1;
	if (mmo_roomsSel < mmo_roomsTop)
		mmo_roomsTop = mmo_roomsSel;
	if (mmo_roomsSel >= mmo_roomsTop + MMO_ROOM_ROWS)
		mmo_roomsTop = mmo_roomsSel - MMO_ROOM_ROWS + 1;
	if (MMO_Tap(BTN_SQUARE_one))
	{
		MMO_Sound(0);
		nxOnline_Refresh();
	}
	if (MMO_Tap(MMO_CONFIRM))
	{
		if (mmo_roomsSel == 0)
		{
			MMO_Sound(1);
			MMO_FormOpen(1);
			return;
		}
		{
			const struct NxOnRoom *r = &mmo_view.rooms[mmo_roomsSel - 1];
			if (strcmp(r->state, "lobby") != 0)
			{
				MMO_Sound(5);
				MMO_Toast(MMO_ErrorText("not_lobby"));
			}
			else if (r->count >= r->maxPlayers)
			{
				MMO_Sound(5);
				MMO_Toast(MMO_ErrorText("room_full"));
			}
			else
			{
				MMO_Sound(1);
				strcpy(mmo_joinId, r->id);
				if (r->locked && !mmo_view.demo)
				{
					MMO_KeyboardOpen(MMO_KB_JOIN_PASS, "", MMO_PASS_MAX);
				}
				else
				{
					nxOnline_Join(mmo_joinId, "");
					mmo_joining = 1;
					mmo_screen = MMO_SEARCH;
				}
			}
		}
	}
	else if (MMO_Tap(MMO_BACK))
	{
		MMO_Sound(2);
		mmo_screen = MMO_HOME;
	}
}

static void MMO_RoomsDraw(void)
{
	const s32 x0 = 20, y0 = 44, rowH = 13;
	char count[8];
	s32 i;

	MMO_Hints(MMO_T("@ ENTRAR  [ ACTUALIZAR  ^ VOLVER", "@ JOIN  [ REFRESH  ^ BACK"), NULL);
	MMO_Text(MMO_T("SALAS", "LOBBIES"), 256, 12, FONT_BIG, JUSTIFY_CENTER | ORANGE);
	MMO_Text(MMO_T("SALA", "ROOM"), x0 + 4, 32, FONT_SMALL, GRAY);
	MMO_Text(MMO_T("PISTA", "TRACK"), 170, 32, FONT_SMALL, GRAY);
	MMO_Text(MMO_T("JUG", "PL"), 400, 32, FONT_SMALL, JUSTIFY_RIGHT | GRAY);

	for (i = 0; i < MMO_ROOM_ROWS; i++)
	{
		const s32 row = mmo_roomsTop + i;
		const s32 y = y0 + i * rowH;
		if (row > mmo_view.numRooms)
			break;
		if (row == 0)
		{
			MMO_Text(MMO_T("+ CREAR SALA CON CLAVE", "+ CREATE A PASSWORD ROOM"), x0 + 4, y + 2, FONT_SMALL, row == mmo_roomsSel ? WHITE : PAPU_YELLOW);
			continue;
		}
		{
			const struct NxOnRoom *r = &mmo_view.rooms[row - 1];
			const s32 racing = strcmp(r->state, "lobby") != 0;
			const s32 full = r->count >= r->maxPlayers;
			sprintf(count, "%d/%d", r->count, r->maxPlayers);
			MMO_TextClean(r->name, 11, x0 + 4, y + 2, FONT_SMALL, row == mmo_roomsSel ? WHITE : ORANGE);
			MMO_TextClean(MMO_TrackName(r->track), 14, 170, y + 2, FONT_SMALL, racing ? GRAY : WHITE);
			MMO_Text(count, 400, y + 2, FONT_SMALL, JUSTIFY_RIGHT | (racing ? RED : full ? GRAY : LIGHT_GREEN));
			if (r->locked)
				MMO_Text(MMO_T("CLAVE", "LOCKED"), 408, y + 2, FONT_SMALL, PAPU_YELLOW);
		}
	}
	if (mmo_view.numRooms == 0)
	{
		MMO_Text(mmo_view.roomsLoaded ? MMO_T("NO HAY SALAS TODAVIA", "NO ROOMS YET")
		                              : MMO_T("CARGANDO...", "LOADING..."),
		         256, y0 + 3 * rowH, FONT_SMALL, JUSTIFY_CENTER | GRAY);
	}
	if (mmo_roomsTop > 0)
		MMO_Text("-", 490, y0, FONT_SMALL, JUSTIFY_RIGHT | ORANGE);
	if (mmo_roomsTop + MMO_ROOM_ROWS <= mmo_view.numRooms)
		MMO_Text("+", 490, y0 + (MMO_ROOM_ROWS - 1) * rowH, FONT_SMALL, JUSTIFY_RIGHT | ORANGE);
	MMO_DrawToast();
	MMO_Highlight(x0, y0 + (mmo_roomsSel - mmo_roomsTop) * rowH, 472, rowH);
	MMO_Box(x0 - 4, y0 - 4, 480, MMO_ROOM_ROWS * rowH + 8, 0x0C); // marco sin relleno ni sombra
	MMO_Panel();
}

// ------------------------------------------------------------------------------------------------ crear sala / ajustes
static s32 MMO_LapsIndex(s32 laps) { return laps <= 1 ? 0 : laps <= 3 ? 1 : laps <= 5 ? 2 : 3; }

static s32 MMO_FormRows(void) { return mmo_formCreate ? 6 : 4; }

static void MMO_FormUpdate(void)
{
	const s32 n = MMO_FormRows();
	const s32 base = mmo_formCreate ? 2 : 0; // fila de PISTA
	s32 minPlayers = 2, d = 0;
	if (!mmo_formCreate && mmo_view.numPlayers > minPlayers)
		minPlayers = mmo_view.numPlayers;
	if (!mmo_formCreate && mmo_view.phase != NXON_INROOM)
	{
		mmo_screen = MMO_HOME;
		return;
	}
	mmo_formSel = MMO_MoveSel(mmo_formSel, n, BTN_UP, BTN_DOWN);
	if (MMO_Tap(BTN_LEFT | BTN_L1))
		d = -1;
	else if (MMO_Tap(BTN_RIGHT | BTN_R1))
		d = 1;
	if (d)
	{
		if (mmo_formSel == base)
			mmo_track = (mmo_track + d + NXON_NUM_TRACKS) % NXON_NUM_TRACKS;
		else if (mmo_formSel == base + 1)
		{
			s32 li = MMO_LapsIndex(mmo_laps) + d;
			li = li < 0 ? 0 : li > 3 ? 3 : li;
			mmo_laps = li * 2 + 1;
		}
		else if (mmo_formSel == base + 2)
		{
			mmo_maxPlayers += d;
			if (mmo_maxPlayers < minPlayers)
				mmo_maxPlayers = minPlayers;
			if (mmo_maxPlayers > NXON_MAX_PLAYERS)
				mmo_maxPlayers = NXON_MAX_PLAYERS;
		}
		if (mmo_formSel >= base && mmo_formSel <= base + 2)
			MMO_Sound(0);
	}
	if (MMO_Tap(MMO_CONFIRM))
	{
		MMO_Sound(1);
		if (mmo_formCreate && mmo_formSel == 0)
			MMO_KeyboardOpen(MMO_KB_ROOM_NAME, mmo_roomName, MMO_ROOM_NAME_MAX);
		else if (mmo_formCreate && mmo_formSel == 1)
			MMO_KeyboardOpen(MMO_KB_ROOM_PASS, mmo_password, MMO_PASS_MAX);
		else if (mmo_formSel == base)
			mmo_track = (mmo_track + 1) % NXON_NUM_TRACKS;
		else if (mmo_formSel == base + 1)
			mmo_laps = ((MMO_LapsIndex(mmo_laps) + 1) % 4) * 2 + 1;
		else if (mmo_formSel == base + 2)
			mmo_maxPlayers = mmo_maxPlayers >= NXON_MAX_PLAYERS ? minPlayers : mmo_maxPlayers + 1;
		else if (mmo_formCreate)
		{
			if (mmo_password[0] == 0)
			{
				MMO_Toast(MMO_T("PONLE UNA CLAVE A LA SALA", "SET A ROOM PASSWORD"));
				mmo_formSel = 1;
			}
			else
			{
				nxOnline_Create(mmo_roomName, mmo_password, mmo_track, mmo_laps, mmo_maxPlayers);
				mmo_joining = 1;
				mmo_screen = MMO_SEARCH;
			}
		}
		else
		{
			nxOnline_Host(mmo_track, mmo_laps, mmo_maxPlayers);
			mmo_screen = MMO_ROOM;
		}
	}
	else if (MMO_Tap(MMO_BACK))
	{
		MMO_Sound(2);
		mmo_screen = mmo_formCreate ? MMO_ROOMS : MMO_ROOM;
	}
}

static void MMO_FormDraw(void)
{
	const s32 x0 = 28, xv = 146, y0 = 44, rowH = 18;
	const s32 n = MMO_FormRows();
	const s32 base = mmo_formCreate ? 2 : 0;
	char value[40];
	s32 i;

	MMO_Hints(MMO_T("@ ACEPTAR   <> CAMBIAR   ^ VOLVER", "@ ACCEPT   <> CHANGE   ^ BACK"), NULL);
	MMO_Text(mmo_formCreate ? MMO_T("CREAR SALA", "CREATE ROOM") : MMO_T("AJUSTES DE LA SALA", "ROOM SETTINGS"), 256, 12, FONT_BIG,
	         JUSTIFY_CENTER | ORANGE);
	for (i = 0; i < n; i++)
	{
		const s32 y = y0 + i * rowH;
		const s32 sel = i == mmo_formSel;
		const char *label = "";
		value[0] = 0;
		if (mmo_formCreate && i == 0)
		{
			label = MMO_T("NOMBRE", "NAME");
			strcpy(value, mmo_roomName);
		}
		else if (mmo_formCreate && i == 1)
		{
			label = MMO_T("CLAVE", "PASSWORD");
			strcpy(value, mmo_password[0] ? mmo_password : MMO_T("(ELIGE UNA)", "(CHOOSE ONE)"));
		}
		else if (i == base)
		{
			char track[20];
			label = MMO_T("PISTA", "TRACK");
			MMO_Clean(track, MMO_TrackName(mmo_track), 15);
			sprintf(value, "< %s >", track);
		}
		else if (i == base + 1)
		{
			label = MMO_T("VUELTAS", "LAPS");
			sprintf(value, "< %d >", mmo_laps);
		}
		else if (i == base + 2)
		{
			label = MMO_T("JUGADORES", "PLAYERS");
			sprintf(value, "< %d >", mmo_maxPlayers);
		}
		if (i == n - 1)
		{
			MMO_Text(mmo_formCreate ? MMO_T("CREAR SALA", "CREATE ROOM") : MMO_T("GUARDAR", "SAVE"), 198, y + 4, FONT_BIG,
			         JUSTIFY_CENTER | (sel ? WHITE : PAPU_YELLOW));
			continue;
		}
		MMO_Text(label, x0, y + 5, FONT_SMALL, sel ? WHITE : ORANGE);
		MMO_Text(value, xv, y + 5, FONT_SMALL, WHITE);
	}
	MMO_DrawToast();

	// Miniatura de la pista elegida (la misma imagen que la selección de pista del juego).
	MMO_Icon(MMO_TrackIcon(mmo_track), 394, 52, 92, 80, 0);

	MMO_Highlight(x0 - 6, y0 + mmo_formSel * rowH + 1, 356, rowH - 1);
	MMO_Box(388, 46, 104, 92, 0xC1);
	MMO_Box(x0 - 10, y0 - 4, 364, n * rowH + 8, 0xC0);
	MMO_Panel();
}

// ------------------------------------------------------------------------------------------------ sala
static const struct NxOnPlayer *MMO_PlayerInSlot(s32 slot)
{
	s32 i;
	for (i = 0; i < mmo_view.numPlayers; i++)
	{
		if (mmo_view.players[i].slot == slot)
			return &mmo_view.players[i];
	}
	return NULL;
}

static s32 MMO_NextFreeCharacter(s32 from, s32 d)
{
	s32 c = from, k, i;
	for (k = 0; k < NXON_NUM_CHARACTERS; k++)
	{
		s32 taken = 0;
		c = (c + d + NXON_NUM_CHARACTERS) % NXON_NUM_CHARACTERS;
		for (i = 0; i < mmo_view.numPlayers; i++)
			taken |= !mmo_view.players[i].you && mmo_view.players[i].character == c;
		if (!taken)
			return c;
	}
	return from;
}

static s32 MMO_RoomStarting(void) { return strcmp(mmo_view.room.state, "starting") == 0 || strcmp(mmo_view.room.state, "racing") == 0; }

static void MMO_RoomUpdate(void)
{
	const struct NxOnPlayer *you;
	s32 host, starting;
	if (mmo_view.phase != NXON_INROOM)
	{
		// Fuera sin pedirlo (la sala se cerró o se perdió la conexión mucho rato).
		if (mmo_view.leftReason[0])
			MMO_Toast(MMO_ErrorText(mmo_view.leftReason));
		mmo_screen = MMO_HOME;
		return;
	}
	you = mmo_view.youIndex >= 0 ? &mmo_view.players[mmo_view.youIndex] : NULL;
	host = you && you->host;
	starting = MMO_RoomStarting();
	if (!starting)
		mmo_raceNotice = 0;
	else if (mmo_view.room.startIn <= 0.f && !mmo_raceNotice)
	{
		mmo_raceNotice = 1;
		fprintf(stderr, "[nx:online] salida de la sala %s con %d jugadores (carrera online pendiente)\n", mmo_view.room.code, mmo_view.numPlayers);
	}
	if (you && !starting)
	{
		s32 d = 0;
		if (MMO_Tap(BTN_LEFT | BTN_L1))
			d = -1;
		else if (MMO_Tap(BTN_RIGHT | BTN_R1))
			d = 1;
		if (d)
		{
			if (you->ready)
				MMO_Sound(5);
			else
			{
				MMO_Sound(0);
				nxOnline_SetPlayer(MMO_NextFreeCharacter(you->character, d), 0);
			}
			mmo_confirmLeave = 0;
		}
		if (MMO_Tap(MMO_CONFIRM))
		{
			MMO_Sound(you->ready ? 2 : 1);
			nxOnline_SetPlayer(you->character, !you->ready);
			mmo_confirmLeave = 0;
		}
		if (host && !mmo_view.room.quick)
		{
			if (MMO_Tap(BTN_SQUARE_one))
			{
				MMO_Sound(1);
				MMO_FormOpen(0);
				return;
			}
			if (MMO_Tap(BTN_START))
			{
				s32 ready = 0, i;
				for (i = 0; i < mmo_view.numPlayers; i++)
					ready += mmo_view.players[i].ready ? 1 : 0;
				if (mmo_view.numPlayers < 2)
				{
					MMO_Sound(5);
					MMO_Toast(MMO_ErrorText("few_players"));
				}
				else if (ready < mmo_view.numPlayers)
				{
					MMO_Sound(5);
					MMO_Toast(MMO_ErrorText("not_ready"));
				}
				else
				{
					MMO_Sound(1);
					nxOnline_Start();
				}
			}
		}
	}
	if (MMO_Tap(MMO_BACK))
	{
		MMO_Sound(2);
		if (starting && host)
			nxOnline_Cancel();
		else if (mmo_confirmLeave)
		{
			const s32 quick = mmo_view.room.quick;
			nxOnline_Leave();
			mmo_screen = quick ? MMO_HOME : MMO_ROOMS;
			if (!quick)
				nxOnline_Refresh();
		}
		else
		{
			mmo_confirmLeave = 1;
			MMO_Toast(MMO_T("PULSA ^ OTRA VEZ PARA SALIR", "PRESS ^ AGAIN TO LEAVE"));
		}
	}
}

static void MMO_RoomDraw(void)
{
	const s32 cardW = 240, cardH = 34, gapY = 3, top = 38;
	const struct NxOnRoom *r = &mmo_view.room;
	const struct NxOnPlayer *you = mmo_view.youIndex >= 0 ? &mmo_view.players[mmo_view.youIndex] : NULL;
	const s32 host = you && you->host;
	const s32 starting = MMO_RoomStarting();
	char line[48], track[20];
	s32 slot;

	// Pie: ayudas según quién eres y en qué momento está la sala.
	if (starting)
		MMO_Hints(host ? MMO_T("^ PARAR LA SALIDA", "^ STOP THE START") : MMO_T("PREPARANDO LA SALIDA", "GETTING READY"), NULL);
	else if (host && !r->quick)
		MMO_Hints(MMO_T("<> PERSONAJE  @ LISTO  ^ SALIR", "<> CHARACTER  @ READY  ^ LEAVE"), MMO_T("[ AJUSTES   START EMPEZAR", "[ SETTINGS   START BEGIN"));
	else
		MMO_Hints(MMO_T("<> PERSONAJE  @ LISTO  ^ SALIR", "<> CHARACTER  @ READY  ^ LEAVE"),
		          r->quick ? MMO_T("EMPIEZA CUANDO TODOS ESTAN LISTOS", "STARTS WHEN EVERYONE IS READY")
		                   : MMO_T("EL ANFITRION EMPIEZA LA CARRERA", "THE HOST STARTS THE RACE"));

	// Cuenta atrás de la salida, encima de todo.
	if (starting)
	{
		s32 secs = (s32)(r->startIn + 0.99f);
		if (secs > 0)
		{
			sprintf(line, "%s %d", MMO_T("SALIDA EN", "STARTING IN"), secs);
			MMO_Text(line, 256, 98, FONT_BIG, JUSTIFY_CENTER | WHITE);
		}
		else
		{
			MMO_Text(MMO_T("CARRERA ONLINE", "ONLINE RACE"), 256, 90, FONT_BIG, JUSTIFY_CENTER | WHITE);
			MMO_Text(MMO_T("PROXIMAMENTE: FASE 2 DEL PORT", "COMING SOON: PORT PHASE 2"), 256, 110, FONT_SMALL, JUSTIFY_CENTER | PAPU_YELLOW);
		}
		MMO_Box(136, 86, 240, 36, 0x1);
	}
	MMO_DrawToast();

	// Cabecera: nombre de la sala, corredores y pista.
	MMO_TextClean(r->name, 16, 256, 8, FONT_BIG, JUSTIFY_CENTER | ORANGE);
	sprintf(line, "%s %d/%d", MMO_T("CORREDORES", "RACERS"), mmo_view.numPlayers, r->maxPlayers);
	MMO_Text(line, 16, 27, FONT_SMALL, WHITE);
	MMO_Clean(track, MMO_TrackName(r->track), 15);
	sprintf(line, "%s  %d %s", track, r->laps, r->laps == 1 ? MMO_T("VUELTA", "LAP") : MMO_T("VUELTAS", "LAPS"));
	MMO_Text(line, 496, 27, FONT_SMALL, JUSTIFY_RIGHT | PAPU_YELLOW);

	// Fichas de las 8 plazas: retrato del juego, nombre, personaje y estado.
	for (slot = 0; slot < NXON_MAX_PLAYERS; slot++)
	{
		const s32 x = 10 + (slot & 1) * (cardW + 8);
		const s32 y = top + (slot >> 1) * (cardH + gapY);
		const struct NxOnPlayer *p = MMO_PlayerInSlot(slot);
		if (p)
		{
			const s32 tx = x + 46;
			MMO_TextClean(p->name, MMO_NAME_MAX, tx, y + 4, FONT_SMALL, p->you ? PAPU_YELLOW : WHITE);
			MMO_TextClean(MMO_CharacterName(p->character), 12, tx, y + 14, FONT_SMALL, MMO_CharacterColor(p->character));
			if (p->host)
				MMO_Text(MMO_T("ANFITRION", "HOST"), tx, y + 24, FONT_SMALL, ORANGE);
			// Sin sitio para "ANFITRION" y "ESPERA" a la vez: el anfitrión que no está listo solo lleva su marca.
			if (p->ready)
				MMO_Text(MMO_T("LISTO", "READY"), x + cardW - 6, y + 24, FONT_SMALL, JUSTIFY_RIGHT | LIGHT_GREEN);
			else if (!p->host)
				MMO_Text(MMO_T("ESPERA", "WAIT"), x + cardW - 6, y + 24, FONT_SMALL, JUSTIFY_RIGHT | GRAY);
			if (p->you && !p->ready && !starting)
			{
				MMO_Text("<", x + 2, y + 13, FONT_SMALL, WHITE);
				MMO_Text(">", x + 40, y + 13, FONT_SMALL, WHITE);
			}
			MMO_Icon(MMO_CharacterIcon(p->character), x + 4, y + 2, 38, 30, TRANS_50_DECAL);
			if (p->you)
				MMO_Highlight(x + 3, y + 2, cardW - 6, cardH - 4);
			MMO_Box(x, y, cardW, cardH, p->ready ? 0xD0 : 0xC0);
		}
		else if (slot < r->maxPlayers)
		{
			MMO_Text(MMO_T("PLAZA LIBRE", "OPEN SLOT"), x + cardW / 2, y + 13, FONT_SMALL, JUSTIFY_CENTER | GRAY);
			MMO_Box(x, y, cardW, cardH, 0xC0);
		}
		else
		{
			MMO_Text(MMO_T("CERRADA", "CLOSED"), x + cardW / 2, y + 13, FONT_SMALL, JUSTIFY_CENTER | BLACK);
			MMO_Box(x, y, cardW, cardH, 0x1C0);
		}
	}
	MMO_Box(4, 4, 504, 32, 0xC0);
}

// ------------------------------------------------------------------------------------------------ entrada y salida
static void MMO_Close(struct RectMenu *mainMenu)
{
	nxOnline_End();
	mmo_open = 0;
	mainMenu->state &= ~(ONLY_DRAW_TITLE | INVISIBLE);
	RECTMENU_ClearInput();
}

void MM_Online_Open(struct RectMenu *mainMenu)
{
	mmo_english = nxOnline_English();
	mmo_open = 1;
	mmo_screen = MMO_HOME;
	mmo_homeSel = 0;
	mmo_skip = 2;
	mmo_toastFrames = 0;
	mmo_confirmLeave = 0;
	mmo_raceNotice = 0;
	nxOnline_Begin(0);
	nxOnline_View(&mmo_view);
	mmo_errorSerial = mmo_view.errorSerial;
	mainMenu->state |= ONLY_DRAW_TITLE | INVISIBLE;
}

s32 MM_Online_IsOpen(void) { return mmo_open; }

// Cada imagen, desde MM_MenuProc_Main (estado UPDATE) mientras ONLINE está abierto.
void MM_Online_Update(struct RectMenu *mainMenu)
{
	if (!mmo_open)
		return;
	mmo_frame++;
	GAME_TRACKER->demoCountdownTimer = TITLE_DEMO_IDLE_FRAMES; // en las salas no arranca la demo del título
	nxOnline_View(&mmo_view);
	if (mmo_view.errorSerial != mmo_errorSerial)
	{
		mmo_errorSerial = mmo_view.errorSerial;
		if (mmo_view.error[0])
		{
			MMO_Toast(MMO_ErrorText(mmo_view.error));
			MMO_Sound(5);
		}
	}
	MMO_ReadPad();

	switch (mmo_screen)
	{
	case MMO_HOME:
		if (MMO_Tap(MMO_BACK))
		{
			MMO_Sound(2);
			MMO_Close(mainMenu);
			return;
		}
		MMO_HomeUpdate();
		break;
	case MMO_SEARCH: MMO_SearchUpdate(); break;
	case MMO_ROOMS: MMO_RoomsUpdate(); break;
	case MMO_FORM: MMO_FormUpdate(); break;
	case MMO_ROOM: MMO_RoomUpdate(); break;
	case MMO_KEYBOARD: MMO_KeyboardUpdate(); break;
	}

	switch (mmo_screen)
	{
	case MMO_HOME:
		MMO_DrawToast();
		MMO_HomeDraw();
		break;
	case MMO_SEARCH: MMO_SearchDraw(); break;
	case MMO_ROOMS: MMO_RoomsDraw(); break;
	case MMO_FORM: MMO_FormDraw(); break;
	case MMO_ROOM: MMO_RoomDraw(); break;
	case MMO_KEYBOARD:
		MMO_DrawToast();
		MMO_KeyboardDraw();
		break;
	}
}
