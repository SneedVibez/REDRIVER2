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

#define MAX_CAR_DENTS		12
#define DENT_MAX_AMOUNT		4095
#define DENT_MAX_DEPTH		80.0f

struct CAR_DENT
{
	float x, y, z;		// position in the model space
	float dx, dz;		// where the body is pushed to
	int amount;
};

struct CAR_DENTS
{
	CAR_DENT dents[MAX_CAR_DENTS];
	int numDents;
	short recorded[NUM_DAMAGE_ZONES];	// part of the zone damage which came from the dents
};

int gImprovedDamage = 1;

static CAR_DENTS gCarDents[MAX_CARS];
static SVECTOR gTempCarNormals[MAX_CARS][MAX_DENTING_VERTS + 6];
static char gCarNormalsValid[MAX_CARS];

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

// remembers a hit. Position is relative to the car: right, up and forward; damageBefore is ap.damage before the hit
void AddCarDent(CAR_DATA* cp, int door, int up, int nose, const short* damageBefore)
{
	CAR_DENTS* list;
	CAR_DENT dent;
	CAR_DENT* best = NULL;
	int i, amount = 0;
	float bestDist = 0.0f;

	if (cp->id < 0 || cp->id >= MAX_CARS || cp->ap.carCos == NULL)
		return;

	list = &gCarDents[cp->id];

	for (i = 0; i < NUM_DAMAGE_ZONES; i++)
	{
		int added = cp->ap.damage[i] - damageBefore[i];

		list->recorded[i] = MIN(list->recorded[i] + added, 4095);
		amount = MAX(amount, added);
	}

	if (amount <= 0)
		return;

	float hw = MAX(cp->ap.carCos->colBox.vx, 1), hl = MAX(cp->ap.carCos->colBox.vz, 1);

	// model looks to the opposite side. Contact point might be a bit outside of the body
	float rx = MAX(-1.0f, MIN(1.0f, -door / hw)), rz = MAX(-1.0f, MIN(1.0f, -nose / hl));

	dent.x = rx * hw;
	dent.y = MAX(-40, MIN(40, -up));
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
	best->amount = MIN(best->amount + dent.amount, DENT_MAX_AMOUNT);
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

static void DentCarImproved(CAR_DATA* cp)
{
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

	for (i = 0; i < clean->num_vertices && i < MAX_DENTING_VERTS; i++)
	{
		float close = 0.0f, px = 0.0f, pz = 0.0f;

		for (j = 0; j < list->numDents; j++)
		{
			CAR_DENT* dent = &list->dents[j];
			float w = DentFalloff(*dent, src[i].vx, src[i].vy, src[i].vz) * dent->amount;

			close = MAX(close, DentFalloff(*dent, src[i].vx, src[i].vy, src[i].vz, 2.2f));
			px += dent->dx * w * DENT_MAX_DEPTH / DENT_MAX_AMOUNT;
			pz += dent->dz * w * DENT_MAX_DEPTH / DENT_MAX_AMOUNT;
		}

		// whole zone crumples a bit and the most of it is close to the hits. 8192 is the damaged model as it was made
		float crumple = zoneDamage[i] + hitDamage[i] * (0.4f + close);
		crumple = MIN(crumple, 8192.0f) / 8192.0f;

		float len = sqrtf(px * px + pz * pz);

		if (len > DENT_MAX_DEPTH)
		{
			px *= DENT_MAX_DEPTH / len;
			pz *= DENT_MAX_DEPTH / len;
		}

		dst[i].vx = src[i].vx + (dam[i].vx - src[i].vx) * crumple + px;
		dst[i].vy = src[i].vy + (dam[i].vy - src[i].vy) * crumple;
		dst[i].vz = src[i].vz + (dam[i].vz - src[i].vz) * crumple + pz;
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
			float close = MIN(1.0f, 0.3f + polyWeight[ids[i]] * 1.5f);
			int level = uvs[ids[i]].u3 + ((int)(residual[zone] + list->recorded[zone] * close) >> 10);

			uvs[ids[i]].u3 = MIN(level, 2);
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



