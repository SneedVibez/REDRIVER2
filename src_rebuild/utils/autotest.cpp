// Unattended test runs (development builds only). Nothing here is active unless RED_TEST is set.
//
//	RED_TEST=1             take pad 1 from RED_PAD instead of the real device, hide the window
//	RED_PAD=a-b:btns,...   hold buttons on ticks a..b. btns: x sq o tri up down left right l1 l2 r1 r2 start select joined by +
//	RED_SHOT=n,n,...       save shot_<n>.bmp on those ticks
//	RED_OUT=dir            where the shots go (a new folder: existing files are not replaced)
//	RED_LOG=n              log player car every n ticks
//	RED_QUIT=n             quit on tick n
//	RED_TIME=n             time of day 0..3
//	RED_NOSFX=1            music only
//	RED_FELONY=n           set felony on tick 200 (above 658 the police chases)
//	RED_STEAL=n            Tanner on foot enters the closest traffic car on tick n
//	RED_ANGLE=n            camera angle around the car, 2048 is behind
//	RED_DAMAGE=0|1         original or improved visual damage
//	RED_HIT=t:door,nose,n; hits the player car on tick t, position is in 1/100 of the body size
//	RED_CARS=1             log each traffic car
//
// A tick is one ReadControllers call made after the level has been started (or any call if RED_MENU is set).
#ifdef DEBUG_OPTIONS
#include "driver2.h"
#include "C/pad.h"
#include "C/cars.h"
#include "C/players.h"
#include "C/main.h"
#include "C/map.h"
#include "C/dr2roads.h"
#include "C/pedest.h"
#include "C/felony.h"
#include "C/denting.h"
#include "C/bcollide.h"
#include "C/camera.h"
#include "C/cosmetic.h"
#include "C/convert.h"
#include "C/mission.h"
#include "C/glaunch.h"
#include "C/texture.h"
#include "C/sound.h"
#include "C/xmplay.h"

extern u_char gCarDamageZoneVerts[MAX_CAR_RESIDENT_MODELS][6][MAX_DAMAGE_ZONE_VERTS];

#include <stdio.h>
#include <stdlib.h>
#include <process.h>
#include <direct.h>
#include <string.h>
#include <SDL.h>
#include "PsyX/PsyX_public.h"

extern void PsyX_TakeScreenshot();
extern int tpage_amount;
extern TEXINF* tpage_ids[128];
extern SDL_Window* g_window;

static int s_tick = 0;

static int InList(const char* s, int n)
{
	while (s && *s)
	{
		if (atoi(s) == n)
			return 1;
		s = strchr(s, ',');
		if (s) s++;
	}
	return 0;
}

static int Buttons(const char* s)
{
	static const struct { const char* n; int b; } tab[] = {
		{"l2",1},{"r2",2},{"l1",4},{"r1",8},{"tri",0x10},{"o",0x20},{"x",0x40},{"sq",0x80},
		{"select",0x100},{"start",0x800},{"up",0x1000},{"right",0x2000},{"down",0x4000},{"left",0x8000},
	};
	int r = 0;
	for (;;)
	{
		size_t l = strcspn(s, "+,");
		for (int i = 0; i < (int)(sizeof(tab) / sizeof(tab[0])); i++)
			if (strlen(tab[i].n) == l && !strncmp(s, tab[i].n, l))
				r |= tab[i].b;
		if (s[l] != '+')
			return r;
		s += l + 1;
	}
}

// the first mission is set up before the pads are read
static struct TimeOption
{
	TimeOption()
	{
		if (getenv("RED_TEST") && getenv("RED_TIME"))
			wantedTimeOfDay = atoi(getenv("RED_TIME"));
	}
} timeOption;

void AutoTest_Pad(unsigned char* raw, int inGame)
{
	static int on = -1;
	if (on == -1)
	{
		on = getenv("RED_TEST") != NULL;
		if (on)
		{
			SDL_HideWindow(g_window);
		}
	}
	if (!on)
		return;

	raw[0] = 0;
	raw[1] = 0x41;
	raw[2] = raw[3] = 0xff;

	if (!inGame && !getenv("RED_MENU"))
		return;

	s_tick++;

	if (inGame && getenv("RED_NOSFX"))
		SetMasterVolume(-10000);

	if (getenv("RED_ANGLE"))
		gCameraAngle = atoi(getenv("RED_ANGLE"));

	for (const char* h = getenv("RED_HIT"); inGame && h && *h && player[0].playerCarId >= 0;)
	{
		int t, door, nose, n, speed = 0, ang = 0;
		CAR_DATA* cp = &car_data[player[0].playerCarId];
		int fields = sscanf(h, "%d:%d,%d,%d,%d,%d", &t, &door, &nose, &n, &speed, &ang);

		if (fields >= 4 && t == s_tick)
		{
			short before[6];
			int part = nose > 50 ? 0 : nose < -50 ? 2 : 1;
			int region = door < 1 ? (part == 0 ? 0 : part == 1 ? 5 : 4) : (part == 0 ? 1 : part == 1 ? 2 : 3);

			memcpy(before, cp->ap.damage, sizeof(before));
			ApplyDamage(cp, region, n, 0);
			for (int z = 0; z < 6; z++)
			{
				int k, x = 0, l = 0;
				MODEL* m = gCarCleanModelPtr[cp->ap.model];
				SVECTOR* v = GET_MODEL_DATA(SVECTOR, m, vertices);
				for (k = 0; k < MAX_DAMAGE_ZONE_VERTS && gCarDamageZoneVerts[cp->ap.model][z][k] != 0xff; k++)
				{
					x += v[gCarDamageZoneVerts[cp->ap.model][z][k]].vx;
					l += v[gCarDamageZoneVerts[cp->ap.model][z][k]].vz;
				}
				if (k)
					printf("[test] zone %d center %d %d box %d %d\n", z, x / k, l / k, cp->ap.carCos->colBox.vx, cp->ap.carCos->colBox.vz);
			}
			// speed of the hit and the angle it comes from: 0 front, 90 right, 180 rear, 270 left
			if (fields < 5)
				speed = 25 + n * 125 / 1024;

			int push[3];
			float right = -sinf(ang * 3.14159265f / 180.0f), fwd = -cosf(ang * 3.14159265f / 180.0f);

			for (int k = 0; k < 3; k++)
				push[k] = (int)(cp->hd.where.m[k][0] * right + cp->hd.where.m[k][2] * fwd);

			AddCarDent(cp, door * cp->ap.carCos->colBox.vx / 100, 0, nose * cp->ap.carCos->colBox.vz / 100, before, fields >= 6 ? push : NULL, speed);
			cp->ap.needsDenting = 1;
		}

		h = strchr(h, ';');
		h = h ? h + 1 : NULL;
	}

	gDentLog = getenv("RED_DENTLOG") != NULL;

	// RED_CHEAT=mini|inv: mini cars, invincible car
	if (getenv("RED_CHEAT"))
	{
		if (strstr(getenv("RED_CHEAT"), "mini"))
			ActiveCheats.cheat13 = 1;

		if (strstr(getenv("RED_CHEAT"), "inv"))
			gInvincibleCar = 1;
	}

	if (getenv("RED_DAMAGE"))
		gImprovedDamage = atoi(getenv("RED_DAMAGE"));

	if (inGame && getenv("RED_FELONY") && s_tick == 200)
		*GetPlayerFelony(&player[0]) = atoi(getenv("RED_FELONY"));

	// stops the closest traffic car next to Tanner and enters it
	static CAR_DATA* steal = NULL;
	const char* stealTick = getenv("RED_STEAL");
	if (inGame && stealTick && s_tick >= atoi(stealTick) && s_tick < atoi(stealTick) + 12 && player[0].pPed)
	{
		if (!steal)
		{
			int best = 0x7fffffff;
			for (int i = 0; i < MAX_CARS; i++)
			{
				CAR_DATA* c = &car_data[i];
				if (c->controlType != CONTROL_TYPE_CIV_AI || (c->controlFlags & CONTROL_FLAG_COP) || c->ap.model == SPECIAL_CAR_SLOT || getenv("RED_STEALM") && c->ap.model != atoi(getenv("RED_STEALM")))
					continue;
				int d = abs(c->hd.where.t[0] - player[0].pos[0]) + abs(c->hd.where.t[2] - player[0].pos[2]);
				if (d < best) { best = d; steal = c; }
			}
			if (steal)
				printf("[test] stealing car %d model %d palette %d control %d\n", (int)(steal - car_data), steal->ap.model, steal->ap.palette, steal->ai.c.ctrlState);
		}
		if (steal)
		{
			int w = steal->ap.carCos->colBox.vx + 90, d = steal->hd.direction;
			steal->st.n.linearVelocity[0] = steal->st.n.linearVelocity[1] = steal->st.n.linearVelocity[2] = 0;
			steal->hd.wheel_speed = 0;
			player[0].pPed->position.vx = player[0].pos[0] = steal->hd.where.t[0] - FIXED(w * RCOS(d));
			player[0].pPed->position.vz = player[0].pos[2] = steal->hd.where.t[2] + FIXED(w * RSIN(d));
			if (s_tick == atoi(stealTick) + 5)
				raw[3] &= ~0x10;
		}
	}

	for (const char* s = getenv("RED_PAD"); s && *s;)
	{
		int a = 0, b = 0;
		const char* c = strchr(s, ':');
		if (!c)
			break;
		if (sscanf(s, "%d-%d", &a, &b) == 1)
			b = a + 3;
		if (s_tick >= a && s_tick <= b)
		{
			int m = Buttons(c + 1);
			raw[2] &= ~(m >> 8);
			raw[3] &= ~m;
		}
		s = strchr(c, ',');
		if (s) s++;
	}

	if (InList(getenv("RED_SHOT"), s_tick))
	{
		char nm[512];
		const char* dir = getenv("RED_OUT");
		sprintf(nm, "%s/shot_%d.bmp", dir ? dir : ".", s_tick);

		// several runs may share the game folder
		char cwd[512];
		_getcwd(cwd, sizeof(cwd));
		_chdir(dir ? dir : ".");
		PsyX_TakeScreenshot();
		rename("SCREENSHOT.BMP", nm);
		_chdir(cwd);

		if (getenv("RED_VRAM"))
		{
			static u_short vram[1024 * 512];
			RECT16 rect = { 0, 0, 1024, 512 };
			StoreImage(&rect, (u_long*)vram);
			DrawSync(0);

			sprintf(nm, "%s/vram_%d.bin", dir ? dir : ".", s_tick);
			if (FILE* fp = fopen(nm, "wb"))
			{
				fwrite(vram, 1, sizeof(vram), fp);
				fclose(fp);
			}

			sprintf(nm, "%s/tpages_%d.txt", dir ? dir : ".", s_tick);
			if (FILE* fp = fopen(nm, "w"))
			{
				for (int i = 0; i < tpage_amount; i++)
				{
					for (int j = 0; j < tpage_texamts[i]; j++)
					{
						TEXINF* t = tpage_ids[i] + j;
						fprintf(fp, "%d %d %s tpage %04x clut %04x %d %d %d %d\n", i, j, texturename_buffer + t->nameoffset,
							texture_pages[i], texture_cluts[i][j], t->x, t->y, t->width, t->height);
					}
				}
				fclose(fp);
			}
		}
	}

	const char* lg = getenv("RED_LOG");
	if (lg && atoi(lg) > 0 && s_tick % atoi(lg) == 0 && inGame)
	{
		CAR_DATA* cp = &car_data[player[0].playerCarId >= 0 ? player[0].playerCarId : 0];
		int n = 0;
		for (int i = 0; i < MAX_CARS; i++)
			n += car_data[i].controlType != CONTROL_TYPE_NONE;
		printf("[test] t=%d pos=%d %d %d dir=%d speed=%d map=%d region=%d cars=%d dmg=%d\n", s_tick,
			cp->hd.where.t[0], cp->hd.where.t[1], cp->hd.where.t[2], cp->hd.direction, cp->hd.speed,
			MapHeight((VECTOR*)cp->hd.where.t), current_region, n, cp->totalDamage);

		// traffic: count, moving, parked, confused, away from the road, wrong way
		int civ = 0, moving = 0, parked = 0, confused = 0, offroad = 0, wrong = 0, cops = 0, chasing = 0, peds = 0, waiting = 0;
		for (int i = 0; i < MAX_CARS; i++)
		{
			CAR_DATA* c = &car_data[i];
			if (c->controlType == CONTROL_TYPE_PURSUER_AI)
				chasing++;
			if (c->controlFlags & CONTROL_FLAG_COP)
				cops++;
			if (c->controlType != CONTROL_TYPE_CIV_AI)
				continue;
			civ++;
			if (c->hd.wheel_speed > 40000) moving++;
			if (c->ai.c.ctrlState == 5) parked++;
			if (c->ai.c.thrustState == 3 && c->ai.c.ctrlState == 7) confused++;
			if (c->ai.c.ctrlState == 1 || c->ai.c.ctrlState == 4 || c->ai.c.ctrlState == 6) waiting++;

			VECTOR p = { c->hd.where.t[0], 0, c->hd.where.t[2] };
			int id = RoadInCell(&p);
			if (id == -1) offroad++;
			else if (IS_STRAIGHT_SURFACE(id) && c->hd.wheel_speed > 40000)
			{
				DRIVER2_STRAIGHT* s = GET_STRAIGHT(id);
				int lat = s->angle ? -(p.vz - s->Midz) : p.vx - s->Midx;
				int lane = (s->NumLanes & 15) - (lat + 512 >> 9);
				int dir = s->angle + (s->LaneDirs >> (lane / 2) & 1) * 2048;
				if (abs(DIFF_ANGLES(dir, c->hd.direction)) > 1024) wrong++;
			}
			if (getenv("RED_CARS"))
				printf("[car] t=%d i=%d m=%d pal=%d pos=%d %d %d road=%x spd=%d thr=%d ctl=%d dmg=%d\n", s_tick, i, c->ap.model, c->ap.palette,
					c->hd.where.t[0], c->hd.where.t[1], c->hd.where.t[2], id, c->hd.wheel_speed, c->ai.c.thrustState, c->ai.c.ctrlState, c->totalDamage);
		}
		for (PEDESTRIAN* pd = pUsedPeds; pd; pd = pd->pNext)
			peds++;
		printf("[test]   view=%d\n", cameraview);
		printf("[test]   civ=%d moving=%d parked=%d confused=%d offroad=%d wrongway=%d waiting=%d cops=%d chasing=%d peds=%d felony=%d ptype=%d\n",
			civ, moving, parked, confused, offroad, wrong, waiting, cops, chasing, peds, pedestrianFelony > cp->felonyRating ? pedestrianFelony : cp->felonyRating, player[0].playerType);
		fflush(stdout);
	}

	const char* q = getenv("RED_QUIT");
	if (q && s_tick >= atoi(q))
	{
		printf("[test] done\n");
		fflush(stdout);
		_exit(0);
	}
}
#endif

//----------------------------------------------------------------------------------
// Unattended runs must not wait on the crash message box: write the call stack and quit

#if defined(DEBUG_OPTIONS) && defined(_WIN32)
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

static void AutoTest_PrintStack(HANDLE process, HANDLE thread, CONTEXT ctx)
{
#ifdef _M_IX86
	STACKFRAME64 frame = { 0 };
	frame.AddrPC.Offset = ctx.Eip;
	frame.AddrFrame.Offset = ctx.Ebp;
	frame.AddrStack.Offset = ctx.Esp;
	frame.AddrPC.Mode = frame.AddrFrame.Mode = frame.AddrStack.Mode = AddrModeFlat;

	for (int i = 0; i < 16; i++)
	{
		if (!StackWalk64(IMAGE_FILE_MACHINE_I386, process, thread, &frame, &ctx, NULL, SymFunctionTableAccess64, SymGetModuleBase64, NULL) ||
			!frame.AddrPC.Offset)
			break;

		char buffer[sizeof(SYMBOL_INFO) + 256] = { 0 };
		SYMBOL_INFO* symbol = (SYMBOL_INFO*)buffer;
		IMAGEHLP_LINE64 line = { sizeof(line) };
		DWORD64 disp = 0;
		DWORD lineDisp = 0;

		symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
		symbol->MaxNameLen = 255;

		DWORD64 pc = frame.AddrPC.Offset - (i ? 1 : 0);
		bool named = SymFromAddr(process, pc, &disp, symbol) != 0;
		bool lined = SymGetLineFromAddr64(process, pc, &lineDisp, &line) != 0;

		fprintf(stderr, "[test]  EXCEPT %s %s:%lu\n", named ? symbol->Name : "?", lined ? line.FileName : "?", lined ? line.LineNumber : 0);
	}
#endif
}

// prints where the game hangs when there were no new ticks for 20 seconds
static HANDLE s_mainThread;

static DWORD WINAPI AutoTest_Watchdog(LPVOID)
{
	int last = -1;

	for (;;)
	{
		Sleep(20000);

		if (s_tick != last)
		{
			last = s_tick;
			continue;
		}

		CONTEXT ctx = { 0 };
		ctx.ContextFlags = CONTEXT_FULL;
		SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
		SymInitialize(GetCurrentProcess(), getenv("RED_PDB"), TRUE);
		SuspendThread(s_mainThread);
		GetThreadContext(s_mainThread, &ctx);

		// the CRT lock may belong to the suspended thread, stderr is not buffered
		fprintf(stderr, "[test] HANG at tick %d\n", s_tick);
		AutoTest_PrintStack(GetCurrentProcess(), s_mainThread, ctx);
		TerminateProcess(GetCurrentProcess(), 4);
	}
}

static LONG CALLBACK AutoTest_OnException(EXCEPTION_POINTERS* info)
{
	DWORD code = info->ExceptionRecord->ExceptionCode;

	if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
		code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_BREAKPOINT && code != EXCEPTION_ILLEGAL_INSTRUCTION)
		return EXCEPTION_CONTINUE_SEARCH;

	HANDLE process = GetCurrentProcess();
	CONTEXT ctx = *info->ContextRecord;

	SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
	SymInitialize(process, getenv("RED_PDB"), TRUE);

	fprintf(stderr, "[test] EXCEPTION %08lx at %p\n", code, info->ExceptionRecord->ExceptionAddress);
	if (code == EXCEPTION_ACCESS_VIOLATION)
		fprintf(stderr, "[test]  address %p\n", (void*)info->ExceptionRecord->ExceptionInformation[1]);

	AutoTest_PrintStack(process, GetCurrentThread(), ctx);

	fflush(stderr);
	TerminateProcess(process, 3);
	return EXCEPTION_CONTINUE_SEARCH;
}

static struct AutoTestInit
{
	AutoTestInit()
	{
		if (!getenv("RED_TEST"))
			return;

		AddVectoredExceptionHandler(1, AutoTest_OnException);

		DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_mainThread, 0, FALSE, DUPLICATE_SAME_ACCESS);
		CreateThread(NULL, 0, AutoTest_Watchdog, NULL, 0, NULL);
	}
} autoTestInit;
#endif
