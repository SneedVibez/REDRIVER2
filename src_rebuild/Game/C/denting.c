#include "driver2.h"
#include "d1level.h"
#include "denting.h"
#include "system.h"
#include "mission.h"
#include "cars.h"
#include "convert.h"
#include "pause.h"
#include "camera.h"
#include "draw.h"
#include "dr2roads.h"
#include "debris.h"
#include "players.h"
#include "main.h"
#include "glaunch.h"

#if USE_PC_FILESYSTEM
extern int gContentOverride;

// [A] loads car model from file
char* LoadCustomCarDentingFromFile(char* dest, int modelNumber)
{
	char* mem;
	char filename[64];

	sprintf(filename, "LEVELS\\%s\\CARMODEL_%d.DEN", LevelNames[GameLevel], modelNumber);
	if (FileExists(filename))
	{
		mem = dest ? dest : ((char*)_other_buffer + modelNumber * 4096);

		// get model from file
		Loadfile(filename, mem);
		return mem;
	}

	return NULL;
}
#endif

char* DentingFiles[] =
{
	"LEVELS\\CHICAGO.DEN",
	"LEVELS\\HAVANA.DEN",
	"LEVELS\\VEGAS.DEN",
	"LEVELS\\RIO.DEN",
};

// DO NOT CHANGE THIS!
#define NUM_DAMAGE_ZONES			6
#define MAX_FILE_DAMAGE_ZONE_VERTS	50
#define MAX_FILE_DAMAGE_ZONE_POLYS	70
#define MAX_FILE_DAMAGE_LEVELS		256

u_char gCarDamageZoneVerts[MAX_CAR_RESIDENT_MODELS][NUM_DAMAGE_ZONES][MAX_DAMAGE_ZONE_VERTS];
u_char gHDCarDamageZonePolys[MAX_CAR_RESIDENT_MODELS][NUM_DAMAGE_ZONES][MAX_DAMAGE_ZONE_POLYS];
u_char gHDCarDamageLevels[MAX_CAR_RESIDENT_MODELS][MAX_DAMAGE_LEVELS];	// the damage level (texture) count for polygons

// [D] [T]
void InitialiseDenting(void)
{
	LoadDenting(GameLevel);
	InitHubcap();
}

#ifndef PSX
//---------------------------------------------------------------------------------------
// [A] Improved visual damage. The game itself only has six damage zones and moves a whole zone at once.
// Here each hit is remembered at its place on the body, so the dents start there and fade out smoothly.
// Only the look is changed: damage values, handling and replays are the same.

// MIN and MAX of the game are for whole numbers only
#define DMIN(a, b)			((a) < (b) ? (a) : (b))
#define DMAX(a, b)			((a) > (b) ? (a) : (b))

#define MAX_CAR_DENTS		12
#define DENT_MAX_AMOUNT		4095
#define DENT_MAX_DEPTH		80.0f

struct CAR_DENT
{
	float x, y, z;		// position in the model space
	float dx, dz;		// where the body is pushed to
	int amount;
};

// Hard hits also push in the whole end or side of the car ("spread") and bend the wheels near them.
// The six parts: front and rear at the left and right side, and both sides. Left is +x of the model.
enum { CR_FL, CR_FR, CR_RL, CR_RR, CR_SL, CR_SR, CR_COUNT };

#define SPREAD_V0			25		// speed of the hit where the spread starts
#define SPREAD_V1			110		// and where it's full
#define SPREAD_CREEP		0.12f	// repeated hits add a bit
#define SPREAD_SHARE		1.0f	// part of the room which is used
#define SPREAD_NOSE_K		0.85f	// metal in front of the tyre is squeezed no more than this
#define SPREAD_CABIN_SPAN	0.35f	// part of the length behind the wheels where the push fades out
#define WHEEL_TOE_MAX		180		// 4096 is a full turn
#define WHEEL_CAMBER_MAX	130
#define WHEEL_WOBBLE		1

// how far the body can be pushed in. Made from the size of the model and the wheels, in the units of the vertices
struct CAR_SPREAD
{
	char valid;
	float cs, hw, hlF, hlR, yMax;
	float hx[4], hy[4], hz[4], ws;		// wheel hubs and wheel size
	float zTyreF, zBackF, zTyreR, zBackR, zMid;
	float leadF, leadR;
	float wheelBackF, wheelBackR, capF, capR, sideArch, sideMid, shearMaxF, shearMaxR;
	float cEff[CR_COUNT], shear[2];
};

struct CAR_DENTS
{
	CAR_DENT dents[MAX_CAR_DENTS];
	int numDents;
	short recorded[NUM_DAMAGE_ZONES];	// part of the zone damage which came from the dents

	float crush[CR_COUNT];		// 0..1
	float shear[2];				// -1..1, the front and the rear end pushed sideways
	float bendAx[4], bendLat[4];	// 0..1 for each wheel
	int creepFrame;

	CAR_SPREAD field;
	CAR_WHEEL_BEND wheel[4];
	char wheelValid;
};

int gImprovedDamage = 1;
int gDentLog = 0;			// for the tests

static int gDentPush[3];
static char gDentPushSet = 0;

static inline float DentSat(float v)
{
	return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
}

static inline float DentSmooth(float v)
{
	v = DentSat(v);
	return v * v * (3.0f - 2.0f * v);
}

static inline float DentClamp(float v, float a, float b)
{
	return v < a ? a : v > b ? b : v;
}

static inline void DentAcc(float& c, float e, bool creep)
{
	float m = DMAX(c, e);

	c = creep ? DMIN(1.0f, m + SPREAD_CREEP * e * (1.0f - m)) : m;
}

// direction of the push for the hit which follows, world axes. Used where it can't be passed as an argument
void SetCarDentPush(const int* pushWorld)
{
	gDentPushSet = pushWorld != NULL;

	if (pushWorld)
	{
		gDentPush[0] = pushWorld[0];
		gDentPush[1] = pushWorld[1];
		gDentPush[2] = pushWorld[2];
	}
}

static CAR_DENTS gCarDents[MAX_CARS];
static SVECTOR gTempCarNormals[MAX_CARS][MAX_DENTING_VERTS + 6];
static char gCarNormalsValid[MAX_CARS];
static char gCarBodyShiftOff[MAX_CARS];	// drawn with the model which has no damage

static float DentRadius(const CAR_DENT& dent)
{
	return 130.0f + dent.amount * 130.0f / DENT_MAX_AMOUNT;
}

static float DentFalloff(const CAR_DENT& dent, float x, float y, float z, float scale = 1.0f)
{
	float radius = DentRadius(dent) * scale;
	float ox = x - dent.x, oy = (y - dent.y) * 0.6f, oz = z - dent.z;
	float w = 1.0f - (ox * ox + oy * oy + oz * oz) / (radius * radius);

	return w > 0.0f ? w * w : 0.0f;
}

// remembers a hit. Position is relative to the car: right, up and forward; damageBefore is ap.damage before the hit.
// pushWorld is where the metal is pushed to (world axes, any length), speed is how fast the things met; 0 makes a dent only
void AddCarDent(CAR_DATA* cp, int door, int up, int nose, const short* damageBefore, const int* pushWorld, int speed)
{
	CAR_DENTS* list;
	CAR_DENT dent;
	CAR_DENT* best = NULL;
	int i, amount = 0;
	float bestDist = 0.0f;

	if (cp->id < 0 || cp->id >= MAX_CARS || cp->ap.carCos == NULL)
		return;

	list = &gCarDents[cp->id];

	// a car without damage has nothing to keep (the damage of an invincible car is taken away after each hit)
	for (i = 0; i < NUM_DAMAGE_ZONES && damageBefore[i] == 0; i++)
		;

	if (i == NUM_DAMAGE_ZONES)
	{
		list->numDents = 0;
		list->creepFrame = 0;
		memset(list->recorded, 0, sizeof(list->recorded));
		memset(list->crush, 0, sizeof(list->crush));
		memset(list->shear, 0, sizeof(list->shear));
		memset(list->bendAx, 0, sizeof(list->bendAx));
		memset(list->bendLat, 0, sizeof(list->bendLat));
	}

	for (i = 0; i < NUM_DAMAGE_ZONES; i++)
	{
		int added = cp->ap.damage[i] - damageBefore[i];

		list->recorded[i] = DMIN(list->recorded[i] + added, 4095);
		amount = DMAX(amount, added);
	}

	float hw = DMAX(cp->ap.carCos->colBox.vx, 1), hl = DMAX(cp->ap.carCos->colBox.vz, 1);

	// model looks to the opposite side. Contact point might be a bit outside of the body
	float rx = DMAX(-1.0f, DMIN(1.0f, -door / hw)), rz = DMAX(-1.0f, DMIN(1.0f, -nose / hl));

	dent.x = rx * hw;
	dent.y = DMAX(-40, DMIN(40, -up));
	dent.z = rz * hl;
	dent.amount = amount;

	// sides push across, ends push along, and corners are between
	dent.dx = -rx * rx * rx;
	dent.dz = -rz * rz * rz;

	float len = sqrtf(dent.dx * dent.dx + dent.dz * dent.dz);

	if (len < 0.001f)
		return;

	dent.dx /= len;
	dent.dz /= len;

	// and the most of it goes the way of the hit, if that is known
	const int* push = pushWorld ? pushWorld : gDentPushSet ? gDentPush : NULL;

	if (push)
	{
		MATRIX* m = &cp->hd.where;
		float px = -((float)m->m[0][0] * push[0] + (float)m->m[1][0] * push[1] + (float)m->m[2][0] * push[2]);
		float pz = -((float)m->m[0][2] * push[0] + (float)m->m[1][2] * push[1] + (float)m->m[2][2] * push[2]);
		float plen = sqrtf(px * px + pz * pz);

		if (plen > 0.001f && (px * dent.dx + pz * dent.dz) / plen > -0.3f)
		{
			px = px / plen * 0.7f + dent.dx * 0.3f;
			pz = pz / plen * 0.7f + dent.dz * 0.3f;
			plen = sqrtf(px * px + pz * pz);

			dent.dx = px / plen;
			dent.dz = pz / plen;
		}
	}

	if (gDentLog)
		printf("[test] dent car %d at %d %d dir %d %d amount %d speed %d\n", cp->id, (int)(rx * 100), (int)(rz * 100), (int)(dent.dx * 100), (int)(dent.dz * 100), amount, speed);

	if (speed > SPREAD_V0)
	{
		float t = DentSmooth((speed - SPREAD_V0) / (float)(SPREAD_V1 - SPREAD_V0));
		bool creep = list->creepFrame != CameraCnt + 1;		// once per frame: there are many steps and contacts in one
		float frontness = DentSat((-rz - 0.2f) / 0.5f), rearness = DentSat((rz - 0.2f) / 0.5f);
		float eF = t * DMAX(0.0f, dent.dz) * frontness, eR = t * DMAX(0.0f, -dent.dz) * rearness;

		// hits at the corners belong to the ends more than to the sides
		float sideness = 1.0f - 0.75f * DMAX(frontness, rearness);
		float eSL = t * DMAX(0.0f, -dent.dx) * DentSat((rx - 0.5f) / 0.4f) * sideness;
		float eSR = t * DMAX(0.0f, dent.dx) * DentSat((-rx - 0.5f) / 0.4f) * sideness;

		// the other side of that end goes in less. Straight hits are often reported at a corner
		float farK = (fabsf(rx) > 0.9f && fabsf(dent.dx) < 0.2f) ? 0.2f : 0.4f;
		float kL = rx >= 0.0f ? 1.0f : 1.0f + farK * rx, kR = rx <= 0.0f ? 1.0f : 1.0f - farK * rx;

		list->creepFrame = CameraCnt + 1;

		DentAcc(list->crush[CR_FL], eF * kL, creep);
		DentAcc(list->crush[CR_FR], eF * kR, creep);
		DentAcc(list->crush[CR_RL], eR * kL, creep);
		DentAcc(list->crush[CR_RR], eR * kR, creep);
		DentAcc(list->crush[CR_SL], eSL, creep);
		DentAcc(list->crush[CR_SR], eSR, creep);

		if (creep)
		{
			list->shear[0] = DentClamp(list->shear[0] + 0.5f * t * dent.dx * frontness, -1.0f, 1.0f);
			list->shear[1] = DentClamp(list->shear[1] + 0.5f * t * dent.dx * rearness, -1.0f, 1.0f);
		}

		for (i = 0; i < 4; i++)
		{
			SVECTOR* wd = &cp->ap.carCos->wheelDisp[i];
			float wx = -wd->vx, wz = -wd->vz;
			float ox = rx * hw - wx, oz = rz * hl - wz;
			float prox = DentSat(2.0f * (1.0f - (ox * ox + oz * oz) / (0.49f * hl * hl)));
			float end = (wz < 0.0f ? eF : eR) * (wx >= 0.0f ? kL : kR);

			DentAcc(list->bendAx[i], DMAX(t * prox * (0.4f + 0.6f * fabsf(dent.dz)), 0.6f * end), creep);
			DentAcc(list->bendLat[i], t * prox * DMAX(0.0f, wx >= 0.0f ? -dent.dx : dent.dx), creep);
		}
	}

	// nothing more can be added to that zone
	if (amount <= 0)
		return;

	for (i = 0; i < list->numDents; i++)
	{
		CAR_DENT* other = &list->dents[i];
		float ox = other->x - dent.x, oy = other->y - dent.y, oz = other->z - dent.z;
		float dist = ox * ox + oy * oy + oz * oz;

		if (best == NULL || dist < bestDist)
		{
			best = other;
			bestDist = dist;
		}
	}

	if (list->numDents < MAX_CAR_DENTS && (best == NULL || bestDist > 60.0f * 60.0f))
	{
		list->dents[list->numDents++] = dent;
		return;
	}

	// hit at the same place makes that dent deeper
	float k = (float)dent.amount / (dent.amount + best->amount);

	best->x += (dent.x - best->x) * k;
	best->y += (dent.y - best->y) * k;
	best->z += (dent.z - best->z) * k;
	best->dx += (dent.dx - best->dx) * k;
	best->dz += (dent.dz - best->dz) * k;
	best->amount = DMIN(best->amount + dent.amount, DENT_MAX_AMOUNT);
}

void ClearCarDents(int carId)
{
	memset(&gCarDents[carId], 0, sizeof(CAR_DENTS));
	gCarNormalsValid[carId] = 0;
}

void SwapCarDents(int carA, int carB)
{
	CAR_DENTS tmp = gCarDents[carA];
	gCarDents[carA] = gCarDents[carB];
	gCarDents[carB] = tmp;
}

// normals of the dented body or NULL if it's not changed
SVECTOR* GetDentedCarNormals(CAR_DATA* cp)
{
	return gImprovedDamage && gCarNormalsValid[cp->id] ? gTempCarNormals[cp->id] : NULL;
}

static void DentFaceNormal(const SVECTOR* verts, u_int indices, float* n)
{
	const SVECTOR* a = &verts[indices & 0xff];
	const SVECTOR* b = &verts[indices >> 8 & 0xff];
	const SVECTOR* c = &verts[indices >> 16 & 0xff];

	float ux = b->vx - a->vx, uy = b->vy - a->vy, uz = b->vz - a->vz;
	float vx = c->vx - a->vx, vy = c->vy - a->vy, vz = c->vz - a->vz;

	n[0] = uy * vz - uz * vy;
	n[1] = uz * vx - ux * vz;
	n[2] = ux * vy - uy * vx;

	float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);

	if (len > 0.0f)
	{
		n[0] /= len;
		n[1] /= len;
		n[2] /= len;
	}
}

// turns the normals as much as the faces around them have turned so the light shows the dents
static void DentCarNormals(CAR_DATA* cp, MODEL* clean, const SVECTOR* cleanVerts, const SVECTOR* verts)
{
	static float turn[256][4];
	CAR_MODEL* car = &NewCarModel[cp->ap.model];
	SVECTOR* src = GET_MODEL_DATA(SVECTOR, clean, point_normals);
	SVECTOR* dst = gTempCarNormals[cp->id];
	int i, j, count = (clean->num_point_normals / 3 + 1) * 3;

	gCarNormalsValid[cp->id] = 0;

	if (count > MAX_DENTING_VERTS + 6)
		return;

	memset(turn, 0, sizeof(turn));

	for (i = 0; i < car->numGT3; i++)
	{
		float before[3], after[3];
		CAR_POLY* poly = &car->pGT3[i];

		DentFaceNormal(cleanVerts, poly->vindices, before);
		DentFaceNormal(verts, poly->vindices, after);

		for (j = 0; j < 3; j++)
		{
			int idx = poly->nindices >> (j * 8) & 0xff;

			if (idx >= clean->num_point_normals)
				continue;

			// order of the vertices might look inside
			float side = before[0] * src[idx].vx + before[1] * src[idx].vy + before[2] * src[idx].vz < 0.0f ? -1.0f : 1.0f;

			turn[idx][0] += (after[0] - before[0]) * side;
			turn[idx][1] += (after[1] - before[1]) * side;
			turn[idx][2] += (after[2] - before[2]) * side;
			turn[idx][3] += 1.0f;
		}
	}

	for (i = 0; i < count; i++)
	{
		dst[i] = src[i];

		if (i >= clean->num_point_normals || turn[i][3] == 0.0f)
			continue;

		float len = sqrtf((float)src[i].vx * src[i].vx + (float)src[i].vy * src[i].vy + (float)src[i].vz * src[i].vz);
		float x = src[i].vx + turn[i][0] / turn[i][3] * len;
		float y = src[i].vy + turn[i][1] / turn[i][3] * len;
		float z = src[i].vz + turn[i][2] / turn[i][3] * len;
		float newLen = sqrtf(x * x + y * y + z * z);

		if (newLen < 1.0f)
			continue;

		dst[i].vx = x * len / newLen;
		dst[i].vy = y * len / newLen;
		dst[i].vz = z * len / newLen;
	}

	gCarNormalsValid[cp->id] = 1;
}

static float SpreadRoomF(const CAR_SPREAD* f, float z)
{
	float room = z <= f->zBackF ? f->wheelBackF + SPREAD_NOSE_K * DMAX(0.0f, f->zTyreF - z) :
		f->wheelBackF * (1.0f - DentSmooth((z - f->zBackF) / (SPREAD_CABIN_SPAN * f->hlF)));

	return DMIN(room, f->capF);
}

static float SpreadRoomR(const CAR_SPREAD* f, float z)
{
	float room = z >= f->zBackR ? f->wheelBackR + SPREAD_NOSE_K * DMAX(0.0f, z - f->zTyreR) :
		f->wheelBackR * (1.0f - DentSmooth((f->zBackR - z) / (SPREAD_CABIN_SPAN * f->hlR)));

	return DMIN(room, f->capR);
}

static float SpreadRoomS(const CAR_SPREAD* f, float z)
{
	return f->sideArch + (f->sideMid - f->sideArch) * DentSmooth((z - f->zBackF) / f->ws) * DentSmooth((f->zBackR - z) / f->ws);
}

// where the point of the clean body goes because of the spread
static void SpreadAt(const CAR_SPREAD* f, float x, float y, float z, float* o)
{
	float u = DentSat(x / (2.0f * f->hw) + 0.5f);		// 0 right, 1 left
	float cF = f->cEff[CR_FR] + (f->cEff[CR_FL] - f->cEff[CR_FR]) * u;
	float cR = f->cEff[CR_RR] + (f->cEff[CR_RL] - f->cEff[CR_RR]) * u;
	float roomS = SpreadRoomS(f, z), xn = x / f->hw;
	float sF = DentSat((f->zTyreF - z) / DMAX(f->leadF, 1.0f)), sR = DentSat((z - f->zTyreR) / DMAX(f->leadR, 1.0f));

	o[2] = SPREAD_SHARE * (cF * SpreadRoomF(f, z) - cR * SpreadRoomR(f, z));

	o[0] = -SPREAD_SHARE * f->cEff[CR_SL] * roomS * DentSmooth((xn - 0.3f) / 0.7f)
		+ SPREAD_SHARE * f->cEff[CR_SR] * roomS * DentSmooth((-xn - 0.3f) / 0.7f)
		+ f->shear[0] * f->shearMaxF * sF * sF + f->shear[1] * f->shearMaxR * sR * sR;

	// bonnet and boot rise in the middle, nothing at the sills
	float wy = DentSat((f->yMax - 25.0f - y) / 50.0f);
	float ttF = DentSat((z + f->hlF) / (f->zBackF + SPREAD_CABIN_SPAN * f->hlF + f->hlF));
	float ttR = DentSat((f->hlR - z) / (f->hlR - (f->zBackR - SPREAD_CABIN_SPAN * f->hlR)));
	float aF = DMIN(28.0f, 0.25f * SPREAD_SHARE * cF * f->capF);
	float aR = DMIN(20.0f, 0.20f * SPREAD_SHARE * cR * f->capR);

	o[1] = -(aF * 4.0f * ttF * (1.0f - ttF) + aR * 4.0f * ttR * (1.0f - ttR)) * wy * (1.0f - 0.5f * xn * xn);
}

static void BuildCarSpread(CAR_DATA* cp, CAR_DENTS* list, MODEL* clean, const SVECTOR* src, const int* residual)
{
	static const char crushZone[CR_COUNT] = { 0, 1, 4, 3, 5, 2 };
	CAR_SPREAD* f = &list->field;
	CAR_COSMETICS* cos = cp->ap.carCos;
	int i;

	f->valid = 0;

	if (cos == NULL || clean->num_vertices > MAX_DENTING_VERTS || clean->num_vertices < 8)
		return;

	float minX = 0, maxX = 0, minZ = 0, maxZ = 0, maxY = -32768.0f;

	for (i = 0; i < clean->num_vertices; i++)
	{
		minX = DMIN(minX, src[i].vx);
		maxX = DMAX(maxX, src[i].vx);
		minZ = DMIN(minZ, src[i].vz);
		maxZ = DMAX(maxZ, src[i].vz);
		maxY = DMAX(maxY, src[i].vy);
	}

	// mini cars have the cosmetics of half the size
	f->cs = ActiveCheats.cheat13 ? 2.0f : 1.0f;
	f->hlF = -minZ;
	f->hlR = maxZ;
	f->hw = DMAX(maxX, -minX);
	f->yMax = maxY;
	f->ws = f->cs * cos->wheelSize;

	for (i = 0; i < 4; i++)
	{
		f->hx[i] = f->cs * (((i & 2) ? -17 : 17) - cos->wheelDisp[i].vx - cos->cog.vx);
		f->hy[i] = f->cs * (-cos->wheelSize - cos->wheelDisp[i].vy - cos->cog.vy);
		f->hz[i] = f->cs * (-cos->wheelDisp[i].vz - cos->cog.vz);
	}

	f->zTyreF = DMIN(f->hz[0], f->hz[2]) - f->ws;
	f->zBackF = DMAX(f->hz[0], f->hz[2]) + f->ws;
	f->zTyreR = DMAX(f->hz[1], f->hz[3]) + f->ws;
	f->zBackR = DMIN(f->hz[1], f->hz[3]) - f->ws;
	f->zMid = (f->zBackF + f->zBackR) * 0.5f;

	// odd vehicles stay as they were
	if (f->hlF < 100.0f || f->hlR < 100.0f || f->hw < 50.0f || f->ws < 4.0f || f->zBackF >= f->zBackR ||
		f->hz[0] >= 0.0f || f->hz[2] >= 0.0f || f->hz[1] <= 0.0f || f->hz[3] <= 0.0f ||
		f->hx[0] >= 0.0f || f->hx[1] >= 0.0f || f->hx[2] <= 0.0f || f->hx[3] <= 0.0f)
		return;

	f->leadF = DMAX(0.0f, f->zTyreF + f->hlF);
	f->leadR = DMAX(0.0f, f->hlR - f->zTyreR);
	f->wheelBackF = DMIN(0.11f * f->hlF, 45.0f);
	f->wheelBackR = DMIN(0.11f * f->hlR, 45.0f);
	f->capF = DMIN(0.32f * f->hlF, 160.0f);
	f->capR = DMIN(0.32f * f->hlR, 160.0f);
	f->sideArch = DMIN(0.15f * f->hw, 24.0f);
	f->sideMid = 0.32f * f->hw;
	f->shearMaxF = DMIN(0.08f * f->hw, 0.2f * f->leadF);
	f->shearMaxR = DMIN(0.08f * f->hw, 0.2f * f->leadR);

	// damage set by missions has no hits, it pushes its part in a bit
	for (i = 0; i < CR_COUNT; i++)
		f->cEff[i] = DMAX(list->crush[i], 0.35f * residual[crushZone[i]] / 4095.0f);

	f->shear[0] = list->shear[0];
	f->shear[1] = list->shear[1];
	f->valid = 1;

	if (gDentLog)
		printf("[test] spread car %d hw %d hlF %d hlR %d lead %d %d back %d cap %d arch %d mid %d crush %d %d %d %d %d %d\n", cp->id, (int)f->hw, (int)f->hlF, (int)f->hlR, (int)f->leadF, (int)f->leadR,
			(int)f->wheelBackF, (int)f->capF, (int)f->sideArch, (int)f->sideMid, (int)(f->cEff[0] * 100), (int)(f->cEff[1] * 100), (int)(f->cEff[2] * 100), (int)(f->cEff[3] * 100), (int)(f->cEff[4] * 100), (int)(f->cEff[5] * 100));
}

// wheels go where their arches went and bend from the hits near them
static void BuildCarWheelBend(CAR_DENTS* list, MODEL* clean, const SVECTOR* src, float (*shift)[3])
{
	const CAR_SPREAD* f = &list->field;
	int i, j;

	for (i = 0; i < 4; i++)
	{
		float side = f->hx[i] >= 0.0f ? 1.0f : -1.0f, e = (i & 1) ? -1.0f : 1.0f;
		float wb = (i & 1) ? f->wheelBackR : f->wheelBackF;
		float ax = 0.0f, az = 0.0f, o[3];
		int n = 0;

		for (j = 0; j < clean->num_vertices; j++)
		{
			if (src[j].vx * side > 0.0f && fabsf(src[j].vx) >= fabsf(f->hx[i]) - 20.0f * f->cs &&
				fabsf(src[j].vz - f->hz[i]) <= f->ws + 10.0f && src[j].vy >= f->hy[i] - f->ws)
			{
				ax += shift[j][0];
				az += shift[j][2];
				n++;
			}
		}

		if (n >= 3)
		{
			ax /= n;
			az /= n;
		}
		else
		{
			SpreadAt(f, f->hx[i], f->hy[i], f->hz[i], o);
			ax = o[0];
			az = o[2];
		}

		// light hits leave the wheels straight
		float axT = DentSat((list->bendAx[i] - 0.15f) / 0.85f), latT = DentSat((list->bendLat[i] - 0.15f) / 0.85f);
		float back = DentClamp(e * az + 10.0f * axT, -4.0f, wb);
		float in = DentClamp(-side * ax + 8.0f * DMAX(latT, 0.5f * axT), 0.0f, f->sideArch);
		CAR_WHEEL_BEND* w = &list->wheel[i];

		w->oz = (short)floorf(e * back / f->cs + 0.5f);
		w->ox = (short)floorf(-side * in / f->cs + 0.5f);
		w->toe = (short)(-side * WHEEL_TOE_MAX * axT);
		w->camber = (short)(-side * WHEEL_CAMBER_MAX * DMAX(latT, 0.4f * axT));
		w->wobble = WHEEL_WOBBLE ? DMIN(40, ABS(w->camber) * 2 / 5) : 0;

		if (w->oz | w->ox | w->toe | w->camber)
			list->wheelValid = 1;
	}
}

// keeps the metal out of the moved tyres and the arches around them
static void GuardCarTyres(const CAR_DENTS* list, MODEL* clean, const SVECTOR* src, float (*shift)[3])
{
	const CAR_SPREAD* f = &list->field;
	int i, k;

	for (k = 0; k < 4; k++)
	{
		float side = f->hx[k] >= 0.0f ? 1.0f : -1.0f, e = (k & 1) ? -1.0f : 1.0f;
		float wz = list->wheel[k].oz * f->cs, win = -side * list->wheel[k].ox * f->cs;

		for (i = 0; i < clean->num_vertices; i++)
		{
			if (src[i].vx * side <= 0.0f || fabsf(src[i].vx) < fabsf(f->hx[k]) - 27.0f * f->cs || src[i].vy < f->hy[k] - f->ws - 10.0f)
				continue;

			float lead = e * ((f->hz[k] - e * f->ws) - src[i].vz);
			float tc = e * shift[i][2], wc = e * wz;

			if (lead >= 0.0f)
			{
				tc = DMIN(tc, wc + SPREAD_NOSE_K * lead + 4.0f);
			}
			else if (fabsf(src[i].vz - f->hz[k]) <= f->ws + 10.0f + DMAX(wc, 0.0f))	// as far as the wheel went
			{
				float in = -side * shift[i][0];

				tc = DentClamp(tc, wc - 10.0f, wc + 10.0f);
				shift[i][0] = -side * DMIN(in, win + 5.0f);
			}
			else
				continue;

			shift[i][2] = e * tc;
		}
	}
}

// bend of the four wheels or NULL if they are straight
const CAR_WHEEL_BEND* GetCarWheelBend(CAR_DATA* cp)
{
	if (!gImprovedDamage || cp->id < 0 || cp->id >= MAX_CARS || !gCarDents[cp->id].wheelValid)
		return NULL;

	return gCarDents[cp->id].wheel;
}

// how much the body has moved at the point (model axes, from the middle of the car as the lights are). Lights, smoke and shadow follow it
void GetCarBodyShift(CAR_DATA* cp, int vx, int vy, int vz, SVECTOR* out)
{
	float o[3];

	out->vx = out->vy = out->vz = 0;

	if (!gImprovedDamage || cp->id < 0 || cp->id >= MAX_CARS || !gCarDents[cp->id].field.valid || gCarBodyShiftOff[cp->id] || cp->ap.carCos == NULL)
		return;

	const CAR_SPREAD* f = &gCarDents[cp->id].field;
	SVECTOR* cog = &cp->ap.carCos->cog;

	SpreadAt(f, (vx - cog->vx) * f->cs, (vy - cog->vy) * f->cs, (vz - cog->vz) * f->cs, o);

	out->vx = (short)floorf(o[0] / f->cs + 0.5f);
	out->vy = (short)floorf(o[1] / f->cs + 0.5f);
	out->vz = (short)floorf(o[2] / f->cs + 0.5f);
}

// far cars are drawn with the simple model, which is never dented
void SetCarBodyShiftOff(CAR_DATA* cp, int off)
{
	if (cp->id >= 0 && cp->id < MAX_CARS)
		gCarBodyShiftOff[cp->id] = off;
}

// the car in the other slot is the same car (cutscenes go on with the car of the player)
void CopyCarDents(int from, int to)
{
	if (from != to && from >= 0 && from < MAX_CARS && to >= 0 && to < MAX_CARS)
		gCarDents[to] = gCarDents[from];
}

static void DentCarImproved(CAR_DATA* cp)
{
	static float shift[MAX_DENTING_VERTS][3];
	int residual[NUM_DAMAGE_ZONES];
	int zoneDamage[256];	// from missions
	int hitDamage[256];		// from the hits
	float polyWeight[256];
	int model = cp->ap.model;
	int i, j, zone;
	bool anyDamage = false;
	CAR_DENTS* list = &gCarDents[cp->id];
	MODEL* clean = gCarCleanModelPtr[model];
	MODEL* damaged = gCarDamModelPtr[model];
	SVECTOR* dst = gTempCarVertDump[cp->id];
	DENTUVS* uvs = gTempHDCarUVDump[cp->id];

	cp->lowDetail = -1;
	cp->ap.qy = 0;
	cp->ap.qw = 0;
	gCarNormalsValid[cp->id] = 0;
	list->field.valid = 0;
	list->wheelValid = 0;

	if (clean == NULL)
		return;

	for (zone = 0; zone < NUM_DAMAGE_ZONES; zone++)
		anyDamage |= cp->ap.damage[zone] != 0;

	// repaired
	if (!anyDamage)
		ClearCarDents(cp->id);

	// damage set by missions has no hits and works as in the original game
	for (zone = 0; zone < NUM_DAMAGE_ZONES; zone++)
	{
		if (list->recorded[zone] > cp->ap.damage[zone])
			list->recorded[zone] = cp->ap.damage[zone];

		residual[zone] = cp->ap.damage[zone] - list->recorded[zone];
	}

	memset(zoneDamage, 0, sizeof(zoneDamage));
	memset(hitDamage, 0, sizeof(hitDamage));

	for (zone = 0; zone < NUM_DAMAGE_ZONES; zone++)
	{
		u_char* ids = gCarDamageZoneVerts[model][zone];

		for (i = 0; i < MAX_DAMAGE_ZONE_VERTS && ids[i] != 0xFF; i++)
		{
			zoneDamage[ids[i]] += zoneDamage[ids[i]] == 0 ? residual[zone] : residual[zone] / 2;
			hitDamage[ids[i]] += hitDamage[ids[i]] == 0 ? list->recorded[zone] : list->recorded[zone] / 2;
		}
	}

	SVECTOR* src = GET_MODEL_DATA(SVECTOR, clean, vertices);
	SVECTOR* dam = damaged ? GET_MODEL_DATA(SVECTOR, damaged, vertices) : src;

	if (anyDamage)
		BuildCarSpread(cp, list, clean, src, residual);

	const CAR_SPREAD* f = &list->field;

	for (i = 0; i < clean->num_vertices && i < MAX_DENTING_VERTS; i++)
	{
		float close = 0.0f, px = 0.0f, pz = 0.0f;

		for (j = 0; j < list->numDents; j++)
		{
			CAR_DENT* dent = &list->dents[j];
			float w = DentFalloff(*dent, src[i].vx, src[i].vy, src[i].vz) * dent->amount;

			close = DMAX(close, DentFalloff(*dent, src[i].vx, src[i].vy, src[i].vz, 2.2f));
			px += dent->dx * w * DENT_MAX_DEPTH / DENT_MAX_AMOUNT;
			pz += dent->dz * w * DENT_MAX_DEPTH / DENT_MAX_AMOUNT;
		}

		// whole zone crumples a bit and the most of it is close to the hits. 8192 is the damaged model as it was made
		float crumple = zoneDamage[i] + hitDamage[i] * (0.4f + close);
		crumple = DMIN(crumple, 8192.0f) / 8192.0f;

		float len = sqrtf(px * px + pz * pz);

		if (len > DENT_MAX_DEPTH)
		{
			px *= DENT_MAX_DEPTH / len;
			pz *= DENT_MAX_DEPTH / len;
		}

		float* s = shift[i];

		s[0] = (dam[i].vx - src[i].vx) * crumple + px;
		s[1] = (dam[i].vy - src[i].vy) * crumple;
		s[2] = (dam[i].vz - src[i].vz) * crumple + pz;

		if (f->valid)
		{
			float o[3], x = src[i].vx, z = src[i].vz;
			float roomS = SpreadRoomS(f, z), free = 24.0f;

			SpreadAt(f, x, src[i].vy, z, o);

			s[0] += o[0];
			s[1] += o[1];
			s[2] += o[2];

			// everything together stays in the room there is, so nothing folds over or gets into the wheels
			s[2] = DentClamp(s[2], z > f->zMid ? -DMAX(SpreadRoomR(f, z), free) : -free, z < f->zMid ? DMAX(SpreadRoomF(f, z), free) : free);

			if (fabsf(x) < 0.1f * f->hw)
				s[0] = DentClamp(s[0], -roomS, roomS);
			else if (x > 0.0f)
				s[0] = -DentClamp(-s[0], -8.0f, roomS);
			else
				s[0] = DentClamp(s[0], -8.0f, roomS);

			s[1] = DentClamp(s[1], -35.0f, 12.0f);

			// sills and floor never go down
			if (src[i].vy > f->yMax - 20.0f)
				s[1] = DMIN(s[1], 0.0f);
		}
	}

	if (f->valid)
	{
		BuildCarWheelBend(list, clean, src, shift);
		GuardCarTyres(list, clean, src, shift);
	}

	for (i = 0; i < clean->num_vertices && i < MAX_DENTING_VERTS; i++)
	{
		dst[i].vx = src[i].vx + (int)floorf(shift[i][0] + 0.5f);
		dst[i].vy = src[i].vy + (int)floorf(shift[i][1] + 0.5f);
		dst[i].vz = src[i].vz + (int)floorf(shift[i][2] + 0.5f);
	}

	// damaged textures appear around the hits first
	memset(polyWeight, 0, sizeof(polyWeight));

	CAR_MODEL* car = &NewCarModel[model];
	CAR_POLY* lists[3] = { car->pGT3, car->pFT3, car->pB3 };
	int counts[3] = { car->numGT3, car->numFT3, car->numB3 };

	for (j = 0; j < 3; j++)
	{
		for (i = 0; i < counts[j]; i++)
		{
			CAR_POLY* poly = &lists[j][i];
			SVECTOR* a = &src[poly->vindices & 0xff];
			SVECTOR* b = &src[poly->vindices >> 8 & 0xff];
			SVECTOR* c = &src[poly->vindices >> 16 & 0xff];

			if (poly->originalindex < 0 || poly->originalindex >= 256)
				continue;

			for (int k = 0; k < list->numDents; k++)
			{
				float w = DentFalloff(list->dents[k], (a->vx + b->vx + c->vx) / 3.0f, (a->vy + b->vy + c->vy) / 3.0f, (a->vz + b->vz + c->vz) / 3.0f);

				if (polyWeight[poly->originalindex] < w)
					polyWeight[poly->originalindex] = w;
			}
		}
	}

	for (i = 0; i < clean->num_polys && i < MAX_DENTING_UVS; i++)
		uvs[i].u3 = 0;

	for (zone = 0; zone < NUM_DAMAGE_ZONES; zone++)
	{
		u_char* ids = gHDCarDamageZonePolys[model][zone];

		for (i = 0; i < MAX_DAMAGE_ZONE_POLYS && ids[i] != 0xFF; i++)
		{
			float close = DMIN(1.0f, 0.3f + polyWeight[ids[i]] * 1.5f);
			int level = uvs[ids[i]].u3 + ((int)(residual[zone] + list->recorded[zone] * close) >> 10);

			uvs[ids[i]].u3 = DMIN(level, 2);
		}
	}

	for (i = 0; i < clean->num_polys && i < MAX_DENTING_UVS; i++)
	{
		int level = gHDCarDamageLevels[model][i] ^ 1;

		if (uvs[i].u3 > 0)
			uvs[i].u3 = (level ^ (level | uvs[i].u3)) * 64;
	}

	if (anyDamage)
		DentCarNormals(cp, clean, src, dst);
}
#endif

// [D] [T]
void DentCar(CAR_DATA *cp)
{
	int Zone;
	int Damage;
	int MaxDamage;
	DENTUVS *dentptr;
	SVECTOR *CleanVertPtr;
	int VertNo;
	unsigned char *DamPtr;
	SVECTOR *DamVertPtr;
	MODEL *pCleanModel;
	int model;
	int Poly;

#ifndef PSX
	if (gImprovedDamage)
	{
		DentCarImproved(cp);
		return;
	}
#endif

	short tempDamage[256];
	memset((u_char*)tempDamage, 0, sizeof(tempDamage));

	MaxDamage = 0;
	model = cp->ap.model;
	cp->lowDetail = -1;
	cp->ap.qy = 0;
	cp->ap.qw = 0;

	pCleanModel = gCarCleanModelPtr[model];

	// collect vertices from zones
	if (pCleanModel != NULL) 
	{
		for (VertNo = 0; VertNo < pCleanModel->num_vertices; VertNo++)
			tempDamage[VertNo] = 0;

		for (Zone = 0; Zone < NUM_DAMAGE_ZONES; Zone++)
		{
			Damage = cp->ap.damage[Zone];

			if (Damage > MaxDamage)
				MaxDamage = Damage;

			DamPtr = gCarDamageZoneVerts[cp->ap.model][Zone];

			for (VertNo = 0; VertNo < MAX_DAMAGE_ZONE_VERTS && *DamPtr != 0xFF; VertNo++, DamPtr++)
			{
				if (tempDamage[*DamPtr] == 0)
					tempDamage[*DamPtr] += Damage;
				else 
					tempDamage[*DamPtr] += Damage / 2;
			}
		} 
	}

	// update vertices positon
	if (gCarCleanModelPtr[model] != NULL && gCarDamModelPtr[model] != NULL) 
	{
		DamVertPtr = GET_MODEL_DATA(SVECTOR, gCarDamModelPtr[model], vertices);
		CleanVertPtr = GET_MODEL_DATA(SVECTOR, gCarCleanModelPtr[model], vertices);

		for (VertNo = 0; VertNo < pCleanModel->num_vertices; VertNo++, DamVertPtr++, CleanVertPtr++)
		{
			gTempCarVertDump[cp->id][VertNo].vx = CleanVertPtr->vx + FIXEDH((DamVertPtr->vx - CleanVertPtr->vx) * tempDamage[VertNo] / 2);
			gTempCarVertDump[cp->id][VertNo].vy = CleanVertPtr->vy + FIXEDH((DamVertPtr->vy - CleanVertPtr->vy) * tempDamage[VertNo] / 2);
			gTempCarVertDump[cp->id][VertNo].vz = CleanVertPtr->vz + FIXEDH((DamVertPtr->vz - CleanVertPtr->vz) * tempDamage[VertNo] / 2);
		}
	}

	// update polygon UVs
	if (pCleanModel != NULL) 
	{
		dentptr = gTempHDCarUVDump[cp->id];

		// reset UV coordinates
		
		for (Poly = 0; Poly < pCleanModel->num_polys; Poly++)
		{
			dentptr->u3 = 0;
			dentptr++;
		}

		for(Zone = 0; Zone < NUM_DAMAGE_ZONES; Zone++)
		{
			Damage = cp->ap.damage[Zone];

			for (Poly = 0; Poly < MAX_DAMAGE_ZONE_POLYS; Poly++)
			{
				if (gHDCarDamageZonePolys[cp->ap.model][Zone][Poly] == 0xFF)
					break;

				dentptr = gTempHDCarUVDump[cp->id] + gHDCarDamageZonePolys[cp->ap.model][Zone][Poly];

				// add a damage level
				dentptr->u3 += (Damage >> 0xA);

				// clamp level
				if (dentptr->u3 > 2)
					dentptr->u3 = 2;
			}
		}

		DamPtr = gHDCarDamageLevels[model];
		dentptr = gTempHDCarUVDump[cp->id];

		for (Poly = 0; Poly < pCleanModel->num_polys; Poly++, DamPtr++, dentptr++)
		{
			// calculate the UV offset with strange XORs
			if(dentptr->u3 > 0)
				dentptr->u3 = (*DamPtr ^ 1 ^ (*DamPtr ^ 1 | dentptr->u3)) * 64;
		}
	}
}

// [D] [T]
void CreateDentableCar(CAR_DATA *cp)
{
	MODEL *srcModel;
	SVECTOR *dst;
	int count;
	SVECTOR *src;
	int vcount;
	int model;

	model = cp->ap.model;

	srcModel = gCarCleanModelPtr[model];
	if (srcModel != NULL)
	{
		src = GET_MODEL_DATA(SVECTOR, srcModel, vertices);
		dst = gTempCarVertDump[cp->id];

		vcount = srcModel->num_vertices;

		while (vcount-- != -1) 
			*dst++ = *src++;

		for (count = 0; count < srcModel->num_polys; count++)
		{
			gTempHDCarUVDump[cp->id][count].u3 = 0;
		}
	}
	else
	{
		printError("gCarCleanModelPtr is NULL in CreateDentableCar\n");
	}

	srcModel = gCarLowModelPtr[model];
	if (srcModel != NULL)
	{
		for (count = 0; count < srcModel->num_polys; count++)
		{
			gTempLDCarUVDump[cp->id][count].u3 = 0;
		}
	}
	else
	{
		printError("gCarLowModelPtr is NULL in CreateDentableCar\n");
	}

	if (gDontResetCarDamage == 0) 
	{
		for (count = 0; count < NUM_DAMAGE_ZONES; count++)
		{
			cp->ap.damage[count] = 0;
		}

		cp->totalDamage = 0;

#ifndef PSX
		ClearCarDents(cp->id);
#endif
	}
}

extern HUBCAP gHubcap;
int gHubcapTime = 0;

// [D] [T]
void InitHubcap(void)
{
	gHubcapTime = Random2(1) & 0x7ff;
}


// [D] [T]
void LoseHubcap(int car, int Hubcap, int Velocity)
{
	SVECTOR InitialLocalAngle = { 0, 0, 10 };
	CAR_DATA* cp;

	SVECTOR* wheelDisp;
	
	cp = &car_data[car];

	// check speed and if hubcap lost
	if (cp->hd.wheel_speed < 0 || (cp->ap.flags & 1 << Hubcap))
		return;

	wheelDisp = &cp->ap.carCos->wheelDisp[Hubcap];

	cp->ap.flags |= (1 << Hubcap);		// [A] cars now hold hubcaps

	gHubcap.Position.vx = wheelDisp->vx;
	gHubcap.Position.vy = wheelDisp->vy;
	gHubcap.Position.vz = wheelDisp->vz;

	SetRotMatrix(&cp->hd.where);
	_MatrixRotate(&gHubcap.Position);

	gHubcap.Position.vx += cp->hd.where.t[0];
	gHubcap.Position.vy -= cp->hd.where.t[1];
	gHubcap.Position.vz += cp->hd.where.t[2];

	gHubcap.Orientation = cp->hd.where;
	gHubcap.Rotation = 0;
	
	if (Hubcap > 1)
	{
		gHubcap.Orientation.m[0][0] = -gHubcap.Orientation.m[0][0];
		gHubcap.Orientation.m[1][0] = -gHubcap.Orientation.m[1][0];

		gHubcap.Orientation.m[2][0] = -gHubcap.Orientation.m[2][0];
		gHubcap.Orientation.m[0][2] = -gHubcap.Orientation.m[0][2];

		gHubcap.Orientation.m[1][2] = -gHubcap.Orientation.m[1][2];
		gHubcap.Orientation.m[2][2] = -gHubcap.Orientation.m[2][2];
	}

	gHubcap.Duration = 100;
	
	gHubcap.Direction.vx = FIXEDH(FIXEDH(cp->st.n.angularVelocity[1]) * wheelDisp->vz) + FIXEDH(cp->st.n.linearVelocity[0]);
	gHubcap.Direction.vy = FIXEDH(cp->st.n.linearVelocity[1]);
	gHubcap.Direction.vz = FIXEDH(-FIXEDH(cp->st.n.angularVelocity[1]) * wheelDisp->vx) + FIXEDH(cp->st.n.linearVelocity[2]);
}


// [A]
void HandlePlayerHubcaps(int playerId)
{
	int VelocityMagnitude;
	CAR_DATA* cp;
	int playerCarId;

	playerCarId = player[playerId].playerCarId;

	if (playerCarId < 0)
		return;

	cp = &car_data[playerCarId];

	if (gHubcap.Duration < 1 && gHubcapTime == 0)
	{
		VelocityMagnitude = cp->st.n.angularVelocity[0] + cp->st.n.angularVelocity[1] + cp->st.n.angularVelocity[2];

		if (VelocityMagnitude < -1000000)
		{
			LoseHubcap(playerCarId, Random2(2) & 1, VelocityMagnitude);
			VelocityMagnitude = 3;
		}
		else if (VelocityMagnitude > 1000001)
		{
			LoseHubcap(playerCarId, Random2(4) & 1 | 2, VelocityMagnitude);
			VelocityMagnitude = 5;
		}
		else
			return;

		gHubcapTime = Random2(VelocityMagnitude) & 0x417;
	}
}

// [D] [T]
void MoveHubcap()
{
	int CurrentMapHeight;
	int savecombo;
	int cmb;
	VECTOR ShadowPos;
	VECTOR Position;
	MATRIX Orientation;
	CVECTOR col = {72,72,72};

	InitMatrix(Orientation);

	if (pauseflag == 0)
	{
		if(gHubcapTime > 0)
			gHubcapTime--;
	}

	// draw current hubcap
	if (gHubcap.Duration > 0) 
	{
		if (pauseflag == 0 && CurrentPlayerView == 0)
		{
			gHubcap.Duration--;

			// move hubcap
			gHubcap.Position.vx += gHubcap.Direction.vx;
			gHubcap.Position.vy += gHubcap.Direction.vy;
			gHubcap.Position.vz += gHubcap.Direction.vz;

			gHubcap.Rotation -= 220;

			_RotMatrixX(&Orientation, gHubcap.Rotation);

			gHubcap.Direction.vy += 5;

			CurrentMapHeight = MapHeight(&gHubcap.Position);

			if (gHubcap.Position.vy >= -40 - CurrentMapHeight)
			{
				gHubcap.Direction.vy = -(gHubcap.Direction.vy / 2);
				gHubcap.Position.vy = -40 - CurrentMapHeight;
			}
		}

		MulMatrix0(&gHubcap.Orientation, &Orientation, &Orientation);

		ShadowPos.vx = gHubcap.Position.vx - camera_position.vx;
		ShadowPos.vy = -MapHeight(&gHubcap.Position);
		ShadowPos.vz = gHubcap.Position.vz - camera_position.vz;

		Position.vx = ShadowPos.vx;
		Position.vy = gHubcap.Position.vy - camera_position.vy;
		Position.vz = ShadowPos.vz;

		SetRotMatrix(&inv_camera_matrix);

		_MatrixRotate(&Position);
		savecombo = combointensity;

		if (gTimeOfDay == TIME_NIGHT)
		{
			cmb = (combointensity & 255) / 3;
			combointensity = cmb << 0x10 | cmb << 8 | cmb;
		}

		RenderModel(gHubcapModelPtr, &Orientation, &Position, 0, 0, 0, 0);
		ShadowPos.vy -= camera_position.vy;

		combointensity = savecombo;

		RoundShadow(&ShadowPos, &col, 65);
	}
}

// [D] [T]
void ProcessDentLump(char *lump_ptr, int lump_size)
{
	int model;
	int i;
	int offset;
	u_char* mem;

	for (i = 0; i < MAX_CAR_RESIDENT_MODELS; i++)
	{
		model = residentCarModels[i];

		if (model == 13)
		{
			model = 10 - (residentCarModels[0] + residentCarModels[1] + residentCarModels[2]);

			if (model < 1) 
				model = 1;
			else if(model > 4)
				model = 4;
		}

		if (model != -1) 
		{
			offset = *(int *)(lump_ptr + model * 4);
			mem = (u_char*)lump_ptr;
#if USE_PC_FILESYSTEM
			if (gContentOverride)
			{
				char* newDenting;
				newDenting = LoadCustomCarDentingFromFile(NULL, model);
				if (newDenting)
				{
					mem = (u_char*)newDenting;
					offset = 0;
				}
			}
#endif

			memcpy((u_char*)gCarDamageZoneVerts[i], mem + offset, NUM_DAMAGE_ZONES * MAX_FILE_DAMAGE_ZONE_VERTS);
			offset += NUM_DAMAGE_ZONES * MAX_FILE_DAMAGE_ZONE_VERTS;
			
			memcpy((u_char*)gHDCarDamageZonePolys[i], mem + offset, NUM_DAMAGE_ZONES * MAX_FILE_DAMAGE_ZONE_POLYS);
			offset += NUM_DAMAGE_ZONES * MAX_FILE_DAMAGE_ZONE_POLYS;
			
			memcpy((u_char*)gHDCarDamageLevels[i], mem + offset, MAX_FILE_DAMAGE_LEVELS);
		}
	}
}


// [D] [T]
void SetupSpecDenting(char *loadbuffer)
{
	int offset;

#if USE_PC_FILESYSTEM
	if (gContentOverride)
	{
		char* newDenting;
		int model;
		model = residentCarModels[SPECIAL_CAR_SLOT];

		newDenting = LoadCustomCarDentingFromFile(NULL, model);
		if (newDenting)
			loadbuffer = newDenting;
	}
	
#endif

	// [A] this is better
	memcpy((u_char*)gCarDamageZoneVerts[SPECIAL_CAR_SLOT], (u_char*)loadbuffer, NUM_DAMAGE_ZONES * MAX_FILE_DAMAGE_ZONE_VERTS);
	offset = NUM_DAMAGE_ZONES * MAX_FILE_DAMAGE_ZONE_VERTS;

	memcpy((u_char*)gHDCarDamageZonePolys[SPECIAL_CAR_SLOT], (u_char*)loadbuffer + offset, NUM_DAMAGE_ZONES * MAX_FILE_DAMAGE_ZONE_POLYS);
	offset += NUM_DAMAGE_ZONES * MAX_FILE_DAMAGE_ZONE_POLYS;

	memcpy((u_char*)gHDCarDamageLevels[SPECIAL_CAR_SLOT], (u_char*)loadbuffer + offset, MAX_FILE_DAMAGE_LEVELS);
}

// [D] [T]
void LoadDenting(int level)
{
#ifndef PSX
	if (IS_D1_LEVEL(level))
		D1_LoadDenting(level, (char*)_other_buffer);
	else
#endif
	LoadfileSeg(DentingFiles[level], (char*)_other_buffer, 0, 12727);
	ProcessDentLump((char*)_other_buffer, 0);
}



